#include <sys/stat.h>
#include <errno.h>
#include "esp_netif.h"
#include "http-config.h"
#include "esp_heap_caps.h"
#include "Arduino.h"
#include "HTTPClient.h"
#include "ArduinoJson.h"
#include "esp_log.h"
#include "nvs.h"
#include "async-webserver/async-webserver.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "FS.h"
#include "SPIFFS.h"
#include "eeprom-conf/eeprom-conf.h"
#include <WiFiClientSecure.h>
#include <WiFi.h>
#define DEBUG_HTTP_PUSH 0
#if DEBUG_HTTP_PUSH
#define HTTP_DBG_PRINT(fmt, ...) do { printf(fmt, ##__VA_ARGS__); fflush(stdout); } while(0)
#else
#define HTTP_DBG_PRINT(fmt, ...) do { } while(0)
#endif

#define MAX_QUEUE_RECORDS 100000
#define RAM_BATCH_LIMIT 1000
#define HTTP_BATCH_LIMIT 50

#pragma pack(push, 1)
typedef struct {
    char epc[34];
    uint32_t timestamp;
    uint16_t ms;
    uint8_t flags; // Bit 0: time_valid
    uint32_t sequence;
    uint16_t site_id;
    uint16_t panel_id;
    uint16_t device_id;
} rfid_record_t;

typedef struct {
    uint32_t magic;
    uint8_t version;
    uint32_t write_idx;
    uint32_t read_idx;
    uint32_t queued_count;
    uint32_t next_seq;
    uint32_t dropped_count;
    uint32_t synced_count;
    uint32_t failed_count;
    uint32_t stored_count;
    uint32_t received_count;
    uint16_t checksum;
} queue_metadata_t;
#pragma pack(pop)

#define HTTP_PUSH_BATCH_MAX 500
#define HTTP_PUSH_BATCH_DEFAULT 100

extern bool g_ntp_synced;

#include "http-config/http_ssl.h"
#include "led-config/led-config.h"
#include "led-config/matrix-led.h"

static QueueHandle_t http_tag_queue = NULL;
static TaskHandle_t http_push_task_handle = NULL;
static SemaphoreHandle_t spiffs_mutex = NULL;
static bool http_push_disabled = false;

// Shared SPIFFS I/O guard. Persistent log code must use the same lock as the RFID queue.
bool http_push_spiffs_lock(uint32_t timeout_ms)
{
    if (spiffs_mutex == NULL) return false;
    return xSemaphoreTakeRecursive(spiffs_mutex, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

void http_push_spiffs_unlock(void)
{
    if (spiffs_mutex != NULL) xSemaphoreGiveRecursive(spiffs_mutex);
}

static const char *TAG = "HTTP_PUSH";
static uint32_t total_synced = 0;
static bool push_failure_logged = false;
static bool wait_for_reconnect = false;
static bool in_flush_mode = false;
static uint32_t last_wifi_wait_log_ms = 0;
static uint32_t last_dns_wait_log_ms = 0;
static uint32_t last_ntp_wait_log_ms = 0;
static uint32_t last_queue_state_log_ms = 0;
static uint32_t g_next_sequence = 1001;
static uint32_t g_received_count = 0;

void http_push_notify_reconnect(void)
{
    wait_for_reconnect = false;
    if (http_push_task_handle) {
        xTaskNotifyGive(http_push_task_handle);
    }
}

static rfid_record_t ram_batch[RAM_BATCH_LIMIT];
static size_t ram_batch_count = 0;

// Display-only history of EPCs whose upload and persistent queue commit both succeeded.
#define RECENT_PUSHED_EPC_HISTORY 256
static char recent_pushed_epcs[RECENT_PUSHED_EPC_HISTORY][34] = {};
static size_t recent_pushed_next = 0;
static size_t recent_pushed_count = 0;

static uint32_t g_http_push_batch_size = HTTP_PUSH_BATCH_DEFAULT;

static bool valid_http_push_batch_size(uint32_t value)
{
    return value >= 50 && value <= HTTP_PUSH_BATCH_MAX && (value % 50) == 0;
}

uint32_t http_push_get_batch_size(void)
{
    return g_http_push_batch_size;
}

bool http_push_set_batch_size(uint32_t batch_size)
{
    if (!valid_http_push_batch_size(batch_size)) return false;

    nvs_handle_t handle;
    esp_err_t err = nvs_open("http_push", NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Cannot open batch-size NVS: %s", esp_err_to_name(err));
        return false;
    }

    err = nvs_set_u32(handle, "batch_size", batch_size);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Cannot save batch size: %s", esp_err_to_name(err));
        return false;
    }

    g_http_push_batch_size = batch_size;
    ESP_LOGI(TAG, "HTTP push batch size changed to %u", (unsigned)batch_size);
    return true;
}

static void http_push_load_batch_size(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open("http_push", NVS_READONLY, &handle);

    if (err == ESP_OK) {
        uint32_t saved = HTTP_PUSH_BATCH_DEFAULT;
        err = nvs_get_u32(handle, "batch_size", &saved);
        nvs_close(handle);

        if (err == ESP_OK && valid_http_push_batch_size(saved)) {
            g_http_push_batch_size = saved;
        } else if (err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "Invalid or unreadable saved batch size; using default");
        }
    }

    ESP_LOGI(TAG, "Active HTTP push batch size: %u",
             (unsigned)g_http_push_batch_size);
}



// Cache the last valid metadata so telemetry never reports a false zero merely
// because the SPIFFS mutex is busy. Cache the complete metadata for safe recovery.
static portMUX_TYPE queue_metadata_cache_mux = portMUX_INITIALIZER_UNLOCKED;
static queue_metadata_t cached_queue_metadata = {};
static bool queue_metadata_cache_valid = false;
static volatile bool queue_metadata_recovery_required = false;

// A 2xx batch must not be POSTed again while its local queue commit is pending.
static volatile bool http_push_accepted_commit_pending = false;
static uint32_t http_push_accepted_read_idx = 0;
static uint32_t http_push_accepted_count = 0;
static uint32_t http_push_commit_wait_log_ms = 0;

static void queue_metadata_cache_store(const queue_metadata_t *meta)
{
    if (meta == NULL) return;
    portENTER_CRITICAL(&queue_metadata_cache_mux);
    cached_queue_metadata = *meta;
    queue_metadata_cache_valid = true;
    portEXIT_CRITICAL(&queue_metadata_cache_mux);
}

static bool queue_metadata_cache_load(queue_metadata_t *meta)
{
    bool valid;
    portENTER_CRITICAL(&queue_metadata_cache_mux);
    valid = queue_metadata_cache_valid;
    if (valid && meta != NULL) {
        *meta = cached_queue_metadata;
    }
    portEXIT_CRITICAL(&queue_metadata_cache_mux);
    return valid;
}


static bool write_metadata(const queue_metadata_t *meta)
{
    if (queue_metadata_recovery_required) {
        ESP_LOGE(TAG, "Refusing queue metadata write: recovery required; persistent files preserved.");
        return false;
    }

    queue_metadata_t writable = *meta;
    writable.checksum = 0;
    uint32_t sum = 0;
    const uint8_t *bytes = (const uint8_t *)&writable;
    for (size_t i = 0; i < sizeof(queue_metadata_t) - sizeof(uint16_t); i++) {
        sum += bytes[i];
    }
    writable.checksum = (uint16_t)(sum & 0xFFFF);

    HTTP_DBG_PRINT("HTTP_PUSH: write_metadata opening queue_ptr.tmp for write\n");
    FILE *f_tmp = fopen("/spiffs/queue_ptr.tmp", "wb");
    HTTP_DBG_PRINT("HTTP_PUSH: write_metadata open queue_ptr.tmp result: %s\n", f_tmp != NULL ? "SUCCESS" : "FAILED");
    if (!f_tmp) return false;

    size_t written = fwrite(&writable, sizeof(queue_metadata_t), 1, f_tmp);
    HTTP_DBG_PRINT("HTTP_PUSH: write_metadata written: %d\n", (int)written);

    HTTP_DBG_PRINT("HTTP_PUSH: write_metadata closing f_tmp\n");
    fclose(f_tmp);
    HTTP_DBG_PRINT("HTTP_PUSH: write_metadata closed f_tmp\n");

    if (written != 1) return false;

    HTTP_DBG_PRINT("HTTP_PUSH: write_metadata opening queue_ptr.tmp for read check\n");
    FILE *f_check = fopen("/spiffs/queue_ptr.tmp", "rb");
    HTTP_DBG_PRINT("HTTP_PUSH: write_metadata open check result: %s\n", f_check != NULL ? "SUCCESS" : "FAILED");
    if (!f_check) return false;

    queue_metadata_t check_meta;
    size_t read_bytes = fread(&check_meta, sizeof(queue_metadata_t), 1, f_check);
    HTTP_DBG_PRINT("HTTP_PUSH: write_metadata fread check: read_bytes=%d\n", (int)read_bytes);

    HTTP_DBG_PRINT("HTTP_PUSH: write_metadata closing f_check\n");
    fclose(f_check);
    HTTP_DBG_PRINT("HTTP_PUSH: write_metadata closed f_check\n");

    if (read_bytes != 1) return false;

    uint32_t check_sum = 0;
    const uint8_t *check_ptr = (const uint8_t *)&check_meta;
    for (size_t i = 0; i < sizeof(queue_metadata_t) - sizeof(uint16_t); i++) {
        check_sum += check_ptr[i];
    }
    if ((uint16_t)(check_sum & 0xFFFF) != check_meta.checksum || check_meta.magic != 0x51554555) {
        HTTP_DBG_PRINT("HTTP_PUSH: write_metadata checksum/magic check FAILED\n");
        return false;
    }

    // Keep the previous valid metadata as a recovery copy. Never unlink the
    // primary before a verified temporary file exists and a backup is available.
    const char *primary_path = "/spiffs/queue_ptr.bin";
    const char *backup_path = "/spiffs/queue_ptr.bak";
    struct stat primary_stat;
    const bool primary_exists = (stat(primary_path, &primary_stat) == 0);

    if (unlink(backup_path) != 0 && errno != ENOENT) {
        ESP_LOGE(TAG, "Cannot remove stale queue metadata backup (errno=%d)", errno);
        return false;
    }

    if (primary_exists && rename(primary_path, backup_path) != 0) {
        ESP_LOGE(TAG, "Cannot preserve primary queue metadata (errno=%d)", errno);
        return false;
    }

    const int ren_res = rename("/spiffs/queue_ptr.tmp", primary_path);
    if (ren_res == 0) {
        queue_metadata_cache_store(&writable);
        return true;
    }

    ESP_LOGE(TAG, "Cannot promote queue_ptr.tmp (errno=%d); attempting metadata rollback", errno);
    if (primary_exists && rename(backup_path, primary_path) != 0) {
        ESP_LOGE(TAG, "Metadata rollback failed; queue_ptr.bak retained for recovery (errno=%d)", errno);
    }
    return false;
}

static bool read_metadata(queue_metadata_t *meta)
{
    if (meta == NULL) return false;
    memset(meta, 0, sizeof(queue_metadata_t));
    bool primary_ok = false;
    bool primary_exists = false;
    bool temp_exists = false;
    HTTP_DBG_PRINT("HTTP_PUSH: read_metadata opening queue_ptr.bin\n");
    FILE *f = fopen("/spiffs/queue_ptr.bin", "rb");
    primary_exists = (f != NULL);
    HTTP_DBG_PRINT("HTTP_PUSH: read_metadata open queue_ptr.bin result: %s\n", f != NULL ? "SUCCESS" : "FAILED");
    if (f) {
        if (fread(meta, sizeof(queue_metadata_t), 1, f) == 1) {
            uint32_t sum = 0;
            const uint8_t *bytes = (const uint8_t *)meta;
            for (size_t i = 0; i < sizeof(queue_metadata_t) - sizeof(uint16_t); i++) {
                sum += bytes[i];
            }
            if (meta->magic == 0x51554555 && meta->version == 1 && meta->checksum == (uint16_t)(sum & 0xFFFF)) {
                primary_ok = true;
            }
        }
        HTTP_DBG_PRINT("HTTP_PUSH: read_metadata closing queue_ptr.bin\n");
        fclose(f);
        HTTP_DBG_PRINT("HTTP_PUSH: read_metadata closed queue_ptr.bin\n");
    }

    if (primary_ok) {
        HTTP_DBG_PRINT("HTTP_PUSH: read_metadata primary check PASSED\n");
        queue_metadata_recovery_required = false;
        queue_metadata_cache_store(meta);
        return true;
    }

    HTTP_DBG_PRINT("HTTP_PUSH: read_metadata opening queue_ptr.tmp\n");
    f = fopen("/spiffs/queue_ptr.tmp", "rb");
    temp_exists = (f != NULL);
    HTTP_DBG_PRINT("HTTP_PUSH: read_metadata open queue_ptr.tmp result: %s\n", f != NULL ? "SUCCESS" : "FAILED");
    if (f) {
        if (fread(meta, sizeof(queue_metadata_t), 1, f) == 1) {
            uint32_t sum = 0;
            const uint8_t *bytes = (const uint8_t *)meta;
            for (size_t i = 0; i < sizeof(queue_metadata_t) - sizeof(uint16_t); i++) {
                sum += bytes[i];
            }
            if (meta->magic == 0x51554555 && meta->version == 1 && meta->checksum == (uint16_t)(sum & 0xFFFF)) {
                HTTP_DBG_PRINT("HTTP_PUSH: read_metadata closing legacy queue_ptr.tmp\n");
                fclose(f);
                HTTP_DBG_PRINT("HTTP_PUSH: read_metadata closed legacy queue_ptr.tmp\n");
                queue_metadata_cache_store(meta);
                (void)write_metadata(meta);
                return true;
            }
        }
        HTTP_DBG_PRINT("HTTP_PUSH: read_metadata closing queue_ptr.tmp\n");
        fclose(f);
        HTTP_DBG_PRINT("HTTP_PUSH: read_metadata closed queue_ptr.tmp\n");
    }

    // Last-resort recovery from the previous metadata generation. This file
    // is only written by write_metadata after the temporary file was validated.
    f = fopen("/spiffs/queue_ptr.bak", "rb");
    if (f) {
        bool backup_ok = false;
        if (fread(meta, sizeof(queue_metadata_t), 1, f) == 1) {
            uint32_t sum = 0;
            const uint8_t *bytes = (const uint8_t *)meta;
            for (size_t i = 0; i < sizeof(queue_metadata_t) - sizeof(uint16_t); i++) {
                sum += bytes[i];
            }
            backup_ok = meta->magic == 0x51554555 && meta->version == 1 &&
                        meta->checksum == (uint16_t)(sum & 0xFFFF) &&
                        meta->queued_count <= MAX_QUEUE_RECORDS;
        }
        fclose(f);
        if (backup_ok) {
            queue_metadata_cache_store(meta);
            queue_metadata_recovery_required = false;
            ESP_LOGW(TAG, "Recovered queue metadata from queue_ptr.bak; pending records preserved.");
            return true;
        }
    }

    HTTP_DBG_PRINT("HTTP_PUSH: read_metadata primary and secondary checks FAILED\n");
    FILE *queue_data_check = fopen("/spiffs/queue.bin", "rb");
    bool queue_data_exists = (queue_data_check != NULL);
    if (queue_data_check != NULL) fclose(queue_data_check);

    if (primary_exists || temp_exists || queue_data_exists) {
        queue_metadata_recovery_required = true;
        (void)queue_metadata_cache_load(meta); // preserve last known-good metadata when available
        ESP_LOGE(TAG, "Queue metadata invalid or missing while queue files exist; refusing automatic reset to protect pending EPCs.");
        return false;
    }

    // Truly fresh installation: no metadata and no queue data file exist.
    memset(meta, 0, sizeof(queue_metadata_t));
    meta->magic = 0x51554555;
    meta->version = 1;
    meta->next_seq = 1001;
    return write_metadata(meta);
}

static size_t push_to_spiffs(const rfid_record_t *records, size_t count)
{
    if (count == 0 || spiffs_mutex == NULL) return 0;

    if (xSemaphoreTakeRecursive(spiffs_mutex, pdMS_TO_TICKS(1000)) != pdTRUE) {
        return 0;
    }

    queue_metadata_t meta = {};
    if (!read_metadata(&meta)) {
        ESP_LOGE(TAG, "Persistent queue store paused: metadata invalid/unavailable; RAM batch retained.");
        xSemaphoreGiveRecursive(spiffs_mutex);
        return 0;
    }

    const char *queue_path = "/spiffs/queue.bin";
    FILE *f_data = fopen(queue_path, "r+b");
    if (!f_data) {
        const int queue_open_errno = errno;
        struct stat queue_stat;
        errno = 0;
        const int stat_result = stat(queue_path, &queue_stat);
        const int stat_errno = errno;
        if (stat_result == 0 || stat_errno != ENOENT) {
            // Existing file or uncertain filesystem state: never truncate queue.bin.
            ESP_LOGE(TAG,
                     "QUEUE_FILE_OPEN_FAILED: preserving queue.bin (fopen_errno=%d stat_result=%d stat_errno=%d)",
                     queue_open_errno, stat_result, stat_errno);
            xSemaphoreGiveRecursive(spiffs_mutex);
            return 0;
        }
        // If metadata says EPCs are queued, a missing queue file is a recovery
        // condition, not a fresh queue. Refuse to silently create an empty file.
        if (meta.queued_count > 0) {
            ESP_LOGE(TAG,
                     "QUEUE_FILE_MISSING: metadata says %u EPCs are queued; refusing to create an empty queue.bin",
                     (unsigned int)meta.queued_count);
            xSemaphoreGiveRecursive(spiffs_mutex);
            return 0;
        }
        // Creation is safe only because stat confirmed queue.bin is absent and metadata is empty.
        f_data = fopen(queue_path, "w+b");
    }
    if (!f_data) {
        xSemaphoreGiveRecursive(spiffs_mutex);
        return 0;
    }

    size_t processed = 0;
    for (size_t i = 0; i < count; i++) {
        if (meta.queued_count >= MAX_QUEUE_RECORDS) {
            meta.dropped_count++;
            HTTP_DBG_PRINT("HTTP_PUSH: Persistent queue full\nEPC not stored\nQueue usage: %d/%d\nDropped records: %u\n",
                           (int)meta.queued_count, MAX_QUEUE_RECORDS, (unsigned int)meta.dropped_count);
            processed++;
            continue;
        }

        long offset = (meta.write_idx % MAX_QUEUE_RECORDS) * sizeof(rfid_record_t);
        fseek(f_data, offset, SEEK_SET);
        if (fwrite(&records[i], sizeof(rfid_record_t), 1, f_data) == 1) {
            meta.write_idx++;
            meta.queued_count++;
            meta.stored_count++;
            processed++;
        } else {
            break;
        }
    }
    fclose(f_data);

    meta.received_count = g_received_count;
    meta.next_seq = g_next_sequence;
    if (!write_metadata(&meta)) {
        // The data writes may exist at the current write slots, but without
        // committed metadata they are not durable queue entries. Return zero
        // so the caller retains the entire RAM batch and can retry those slots.
        ESP_LOGE(TAG, "QUEUE_METADATA_COMMIT_FAILED: retaining RAM batch; queue metadata not committed.");
        xSemaphoreGiveRecursive(spiffs_mutex);
        return 0;
    }
    led_update_queue_indicator(meta.queued_count > 0, push_failure_logged);
    HTTP_DBG_PRINT("Batch stored successfully\nRecords stored: %u\nQueue usage: %u/%d\n",
                   (unsigned int)processed, (unsigned int)meta.queued_count, MAX_QUEUE_RECORDS);
    web_log_print("QUEUE:  (%u/%d)\n", (unsigned int)meta.queued_count, MAX_QUEUE_RECORDS);
    xSemaphoreGiveRecursive(spiffs_mutex);
    return processed;
}

static bool is_time_synced(void)
{
    time_t now;
    time(&now);
    struct tm timeinfo;
    gmtime_r(&now, &timeinfo);
    return (timeinfo.tm_year + 1900) >= 2025;
}

static void http_collector_task(void *pvParameters)
{
    rfid_tag_data_t tag_data;
    while (true)
    {
        // Retry any batch left in RAM before dequeuing another tag. This keeps
        // an unsaved batch tracked and prevents writing past RAM_BATCH_LIMIT.
        if (ram_batch_count > 0) {
            size_t written = push_to_spiffs(ram_batch, ram_batch_count);
            if (written > ram_batch_count) written = 0;
            if (written > 0) {
                const size_t unwritten = ram_batch_count - written;
                if (unwritten > 0) {
                    memmove(ram_batch, &ram_batch[written], unwritten * sizeof(rfid_record_t));
                }
                ram_batch_count = unwritten;
                if (http_push_task_handle) xTaskNotifyGive(http_push_task_handle);
            }
            if (ram_batch_count > 0) {
                vTaskDelay(pdMS_TO_TICKS(5000));
                continue; // Leave incoming tags in the FreeRTOS queue until space is available.
            }
        }

        if (xQueueReceive(http_tag_queue, &tag_data, portMAX_DELAY) == pdTRUE)
        {
            HTTP_DBG_PRINT("HTTP_PUSH: http_collector_task received tag from queue: %s\n", tag_data.epc_string);

            rfid_record_t rec;
            strncpy(rec.epc, tag_data.epc_string, sizeof(rec.epc) - 1);
            rec.epc[sizeof(rec.epc) - 1] = '\0';
            rec.site_id = 0;
            rec.panel_id = 0;
            rec.device_id = atoi(MyConf.E_DEVICE_ID);

            g_received_count++;
            rec.sequence = g_next_sequence++;

            if (is_time_synced()) {
                rec.timestamp = (uint32_t)time(NULL);
                rec.ms = (uint16_t)(millis() % 1000);
                rec.flags = 1;
            } else {
                rec.timestamp = (uint32_t)(esp_timer_get_time() / 1000000ULL);
                rec.ms = (uint16_t)((esp_timer_get_time() / 1000ULL) % 1000ULL);
                rec.flags = 0;
            }
            ram_batch[ram_batch_count++] = rec;
            HTTP_DBG_PRINT("HTTP_PUSH: EPC received: %s, Active batch: %d\n", rec.epc, (int)ram_batch_count);

            while (true)
            {
                if (xQueueReceive(http_tag_queue, &tag_data, pdMS_TO_TICKS(5000)) == pdTRUE)
                {
                    rfid_record_t next_rec;
                    strncpy(next_rec.epc, tag_data.epc_string, sizeof(next_rec.epc) - 1);
                    next_rec.epc[sizeof(next_rec.epc) - 1] = '\0';
                    next_rec.site_id = 0;
                    next_rec.panel_id = 0;
                    next_rec.device_id = atoi(MyConf.E_DEVICE_ID);

                    g_received_count++;
                    next_rec.sequence = g_next_sequence++;

                    if (is_time_synced()) {
                        next_rec.timestamp = (uint32_t)time(NULL);
                        next_rec.ms = (uint16_t)(millis() % 1000);
                        next_rec.flags = 1;
                    } else {
                        next_rec.timestamp = (uint32_t)(esp_timer_get_time() / 1000000ULL);
                        next_rec.ms = (uint16_t)((esp_timer_get_time() / 1000ULL) % 1000ULL);
                        next_rec.flags = 0;
                    }
                    ram_batch[ram_batch_count++] = next_rec;
                    HTTP_DBG_PRINT("EPC received\nEPC: %s\nActive batch: %d\nInactivity timer reset: 5 seconds\n", next_rec.epc, (int)ram_batch_count);

                    if (ram_batch_count >= RAM_BATCH_LIMIT) {
                        size_t written = push_to_spiffs(ram_batch, ram_batch_count);
                        if (written < ram_batch_count) {
                            size_t unwritten = ram_batch_count - written;
                            memmove(ram_batch, &ram_batch[written], unwritten * sizeof(rfid_record_t));
                            ram_batch_count = unwritten;
                            vTaskDelay(pdMS_TO_TICKS(5000));
                        } else {
                            ram_batch_count = 0;
                        }
                        if (http_push_task_handle) xTaskNotifyGive(http_push_task_handle);
                        if (ram_batch_count >= RAM_BATCH_LIMIT) break;
                    }
                }
                else
                {
                    ESP_LOGI(TAG, "HTTP_PUSH: 5-second inactivity timeout; flushing %u EPCs and notifying uploader", (unsigned int)ram_batch_count);
                    HTTP_DBG_PRINT("RFID inactivity detected\nBatch completed: %d tags\n", (int)ram_batch_count);
                    size_t written = push_to_spiffs(ram_batch, ram_batch_count);
                    if (written < ram_batch_count) {
                        size_t unwritten = ram_batch_count - written;
                        memmove(ram_batch, &ram_batch[written], unwritten * sizeof(rfid_record_t));
                        ram_batch_count = unwritten;
                        vTaskDelay(pdMS_TO_TICKS(5000));
                    } else {
                        ram_batch_count = 0;
                    }
                    if (http_push_task_handle) xTaskNotifyGive(http_push_task_handle);
                    break;
                }
            }
        }
    }
}

static String get_host_from_url(const char* url) {
    String url_str = String(url);
    int index_start = url_str.indexOf("://");
    if (index_start == -1) {
        index_start = 0;
    } else {
        index_start += 3;
    }
    int index_end = url_str.indexOf("/", index_start);
    if (index_end == -1) {
        index_end = url_str.length();
    }
    int colon_index = url_str.indexOf(":", index_start);
    if (colon_index != -1 && colon_index < index_end) {
        index_end = colon_index;
    }
    return url_str.substring(index_start, index_end);
}

static void http_push_task(void *pvParameters)
{
    uint32_t retry_backoff_sec = 5;
    bool public_dns_fallback_configured = false;
    IPAddress dns_fallback_station_ip(0, 0, 0, 0);
    while (true)
    {
        // If the backend already returned 2xx, retry only the local queue commit.
        // Never POST that same batch again while this flag is set.
        if (http_push_accepted_commit_pending) {
            bool committed = false;
            if (spiffs_mutex != NULL &&
                xSemaphoreTakeRecursive(spiffs_mutex, pdMS_TO_TICKS(3000)) == pdTRUE) {
                queue_metadata_t accepted_meta = {};
                if (read_metadata(&accepted_meta) &&
                    accepted_meta.read_idx == http_push_accepted_read_idx &&
                    accepted_meta.queued_count >= http_push_accepted_count) {
                    accepted_meta.read_idx += http_push_accepted_count;
                    accepted_meta.queued_count -= http_push_accepted_count;
                    accepted_meta.synced_count += http_push_accepted_count;
                    if (write_metadata(&accepted_meta)) {
                        total_synced += http_push_accepted_count;
                        http_push_accepted_commit_pending = false;
                        push_failure_logged = false;
                        led_update_queue_indicator(accepted_meta.queued_count > 0, false);
                        web_log_print("HTTP_PUSH: Reconciled previously accepted batch (%u records).\n",
                                      (unsigned)http_push_accepted_count);
                        web_log_print("QUEUE: Remaining (%u/%d)\n",
                                      (unsigned)accepted_meta.queued_count, MAX_QUEUE_RECORDS);
                        committed = true;
                    }
                }
                xSemaphoreGiveRecursive(spiffs_mutex);
            }
            if (!committed) {
                uint32_t now_ms = millis();
                if (http_push_commit_wait_log_ms == 0 ||
                    (uint32_t)(now_ms - http_push_commit_wait_log_ms) >= 5000U) {
                    http_push_commit_wait_log_ms = now_ms;
                    ESP_LOGE(TAG, "SERVER_ACCEPTED_COMMIT_PENDING: uploader paused; retrying local metadata only to avoid duplicate POST.");
                }
                vTaskDelay(pdMS_TO_TICKS(1000));
                continue;
            }
            // Commit completed; start a fresh loop before reading/posting another batch.
            continue;
        }
        // 1. If we are set to lock/wait for reconnection, block
        if (wait_for_reconnect)
        {
            printf("HTTP_PUSH: Retrying in %u seconds\n", (unsigned int)retry_backoff_sec);
            fflush(stdout);

            // Preserve pending notifications so reconnect/new-data events
            // can wake this task immediately.

            uint32_t wait_ticks = pdMS_TO_TICKS(retry_backoff_sec * 1000);
            if (ulTaskNotifyTake(pdTRUE, wait_ticks) > 0) {
                printf("HTTP_PUSH: Network reconnect event received, retrying immediately\n");
                fflush(stdout);
                retry_backoff_sec = 5; // Reset backoff
            } else {
                printf("HTTP_PUSH: Retrying queued upload\n");
                fflush(stdout);
                // Double retry backoff timer
                retry_backoff_sec = (retry_backoff_sec * 2 > 15) ? 15 : retry_backoff_sec * 2;
            }
            wait_for_reconnect = false;
            in_flush_mode = true;
        }

        // 1. Check Wi-Fi Network & IP status
        if (WiFi.status() != WL_CONNECTED || WiFi.localIP() == IPAddress(0, 0, 0, 0))
        {
            if (in_flush_mode) in_flush_mode = false;
            uint32_t now_ms = millis();
            if (last_wifi_wait_log_ms == 0 || (uint32_t)(now_ms - last_wifi_wait_log_ms) >= 15000U) {
                ESP_LOGD(TAG, "PUSH_WAIT: Wi-Fi disconnected or station IP unavailable (status=%d)", (int)WiFi.status());
                last_wifi_wait_log_ms = now_ms;
            }
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        // Keep cloud uploads running while Web Config clients use the hotspot.
        // Yield briefly to give the web server and Wi-Fi tasks CPU time.
        if (WiFi.softAPgetStationNum() > 0)
        {
            if (in_flush_mode) in_flush_mode = false;
            static uint32_t last_hotspot_pause_log = 0;
            uint32_t now_ms = millis();
            if (now_ms - last_hotspot_pause_log >= 15000 || last_hotspot_pause_log == 0) {
                last_hotspot_pause_log = now_ms;
                ESP_LOGI(TAG, "PUSH_ACTIVE: Hotspot client connected; cloud sync continues.");
            }
            vTaskDelay(pdMS_TO_TICKS(250));
        }

        // Reset the fallback when the station moves to another IP/network.
        IPAddress current_station_ip = WiFi.localIP();
        if (current_station_ip != dns_fallback_station_ip) {
            public_dns_fallback_configured = false;
            dns_fallback_station_ip = current_station_ip;
        }
        // 2. Check Hostname DNS resolution
        String host = get_host_from_url(MyConf.E_HTTP_URL);
        IPAddress temp_resolved_ip;
        bool dns_ok = false;
        if (host.length() > 0) {
            dns_ok = WiFi.hostByName(host.c_str(), temp_resolved_ip);
        }
        if (!dns_ok) {
            // Keep DHCP DNS as the default. Only use public resolvers after
            // an actual hostname-resolution failure.
            if (!public_dns_fallback_configured) {
                esp_netif_t *sta_netif =
                    esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");

                if (sta_netif != nullptr) {
                    esp_netif_dns_info_t main_dns = {};
                    main_dns.ip.type = ESP_IPADDR_TYPE_V4;
                    main_dns.ip.u_addr.ip4.addr =
                        (uint32_t)IPAddress(8, 8, 8, 8);

                    esp_netif_dns_info_t backup_dns = {};
                    backup_dns.ip.type = ESP_IPADDR_TYPE_V4;
                    backup_dns.ip.u_addr.ip4.addr =
                        (uint32_t)IPAddress(1, 1, 1, 1);

                    esp_err_t main_result = esp_netif_set_dns_info(
                        sta_netif, ESP_NETIF_DNS_MAIN, &main_dns);
                    esp_err_t backup_result = esp_netif_set_dns_info(
                        sta_netif, ESP_NETIF_DNS_BACKUP, &backup_dns);

                    public_dns_fallback_configured =
                        (main_result == ESP_OK);

                    ESP_LOGW(TAG,
                        "PUSH_DNS: DHCP lookup failed; public DNS setup "
                        "main=%d backup=%d",
                        (int)main_result, (int)backup_result);

                    if (public_dns_fallback_configured) {
                        vTaskDelay(pdMS_TO_TICKS(250));
                        dns_ok = WiFi.hostByName(
                            host.c_str(), temp_resolved_ip);
                    }
                }
            }

            if (!dns_ok) {
                uint32_t now_ms = millis();
                if (last_dns_wait_log_ms == 0 ||
                    (uint32_t)(now_ms - last_dns_wait_log_ms) >= 15000U) {
                    ESP_LOGD(TAG,
                        "PUSH_WAIT: DNS resolution still failing for '%s'; "
                        "queue preserved",
                        host.c_str());
                    last_dns_wait_log_ms = now_ms;
                }
                vTaskDelay(pdMS_TO_TICKS(2000));
                continue;
            }

            ESP_LOGI(TAG,
                "PUSH_DNS: hostname resolved after DNS fallback");
        }
        // 3. Check NTP status
        if (!g_ntp_synced) {
            uint32_t now_ms = millis();
            if (last_ntp_wait_log_ms == 0 || (uint32_t)(now_ms - last_ntp_wait_log_ms) >= 15000U) {
                ESP_LOGD(TAG, "PUSH_WAIT: waiting for NTP synchronization; upload paused to protect timestamps");
                last_ntp_wait_log_ms = now_ms;
            }
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        uint32_t read_idx = 0;
        uint32_t queued_count = 0;
        bool queue_state_valid = false;

        if (spiffs_mutex != NULL &&
            xSemaphoreTakeRecursive(spiffs_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
            queue_metadata_t meta = {};
            queue_state_valid = read_metadata(&meta);
            if (queue_state_valid) {
                read_idx = meta.read_idx;
                queued_count = meta.queued_count;
            }
            xSemaphoreGiveRecursive(spiffs_mutex);
        }

        if (!queue_state_valid) {
            uint32_t now_ms = millis();
            if (last_queue_state_log_ms == 0 || (uint32_t)(now_ms - last_queue_state_log_ms) >= 10000U) {
                ESP_LOGD(TAG, "PUSH_WAIT: persistent queue metadata unavailable (lock/read failure); queue preserved, retrying");
                last_queue_state_log_ms = now_ms;
            }
            vTaskDelay(pdMS_TO_TICKS(250));
            continue;
        }

        led_update_queue_indicator(queued_count > 0, push_failure_logged);
        HTTP_DBG_PRINT("HTTP_PUSH: http_push_task check - queued_count: %u\n", (unsigned int)queued_count);

        if (queued_count == 0)
        {
            if (in_flush_mode) {
                in_flush_mode = false;
            }
            HTTP_DBG_PRINT("HTTP_PUSH: http_push_task blocking on notification (empty queue)\n");
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            HTTP_DBG_PRINT("HTTP_PUSH: http_push_task notified of new data\n");
            continue;
        }

        if (!in_flush_mode) {
            in_flush_mode = true;
        }

        const size_t configured_batch_size = http_push_get_batch_size();
        size_t chunk_size = queued_count > configured_batch_size
                                ? configured_batch_size : queued_count;
        static rfid_record_t send_batch[HTTP_PUSH_BATCH_MAX];
        size_t loaded = 0;

        if (xSemaphoreTakeRecursive(spiffs_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
            FILE *f_data = fopen("/spiffs/queue.bin", "rb");
            if (f_data) {
                for (size_t i = 0; i < chunk_size; i++) {
                    long offset = ((read_idx + i) % MAX_QUEUE_RECORDS) * sizeof(rfid_record_t);
                    fseek(f_data, offset, SEEK_SET);
                    if (fread(&send_batch[i], sizeof(rfid_record_t), 1, f_data) == 1) {
                        loaded++;
                    }
                }
                fclose(f_data);
            }
            xSemaphoreGiveRecursive(spiffs_mutex);
        }

        HTTP_DBG_PRINT("HTTP_PUSH: http_push_task loaded records: %u\n", (unsigned int)loaded);

        if (loaded == 0) {
            HTTP_DBG_PRINT("HTTP_PUSH: http_push_task loaded 0 records, waiting 2s\n");
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }

        if (MyConf.E_HTTP_URL[0] == '\0' || strcmp(MyConf.E_HTTP_URL, " ") == 0 || strcmp(MyConf.E_HTTP_URL, "") == 0) {
            HTTP_DBG_PRINT("HTTP_PUSH: http_push_task - HTTP URL is empty, waiting 5s\n");
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }

        struct HttpPayloadBufferGuard {
            char *buffer = nullptr;

            ~HttpPayloadBufferGuard() {
                if (buffer != nullptr) {
                    heap_caps_free(buffer);
                }
            }
        } payload_guard;

        char *payload_data = nullptr;
        size_t payload_length = 0U;

        {
            const size_t originally_loaded = loaded;
            const size_t minimum_batch = (loaded >= 50U) ? 50U : 1U;

            auto reduce_batch = [&loaded, originally_loaded, minimum_batch]() -> bool {
                if (loaded <= minimum_batch) {
                    return false;
                }

                if (originally_loaded >= 50U) {
                    loaded = (loaded > minimum_batch + 50U)
                           ? loaded - 50U : minimum_batch;
                } else {
                    loaded = (loaded + 1U) / 2U;
                    if (loaded < minimum_batch) {
                        loaded = minimum_batch;
                    }
                }

                return true;
            };

            while (loaded >= minimum_batch) {
                DynamicJsonDocument jsonDoc(loaded * 384U + 2048U);
                JsonArray dataArr = jsonDoc.createNestedArray("data");

                uint32_t current_uptime_sec =
                    (uint32_t)(esp_timer_get_time() / 1000000ULL);
                uint32_t current_epoch = (uint32_t)time(NULL);
                bool time_is_currently_synced = is_time_synced();

                for (size_t i = 0; i < loaded; i++) {
                    JsonObject item = dataArr.createNestedObject();
                    item["epc"] = send_batch[i].epc;

                    uint32_t final_epoch = send_batch[i].timestamp;
                    uint16_t final_ms = send_batch[i].ms;

                    if (send_batch[i].flags == 0 && time_is_currently_synced) {
                        uint32_t elapsed_seconds =
                            current_uptime_sec - send_batch[i].timestamp;
                        final_epoch = current_epoch - elapsed_seconds;
                        final_ms = send_batch[i].ms;
                    }

                    char iso_time[64];
                    time_t raw_time = (time_t)final_epoch;
                    struct tm ti;

                    setenv("TZ", "IST-5:30", 1);
                    tzset();
                    localtime_r(&raw_time, &ti);

                    snprintf(iso_time, sizeof(iso_time),
                             "%04d-%02d-%02dT%02d:%02d:%02d.%03d",
                             ti.tm_year + 1900, ti.tm_mon + 1,
                             ti.tm_mday, ti.tm_hour, ti.tm_min,
                             ti.tm_sec, final_ms);

                    item["created_time"] = iso_time;
                    item["updated_time"] = iso_time;
                    item["txn_time"] = iso_time;
                    item["device_id"] = send_batch[i].device_id;
                    item["device_code"] =
                        MyConf.E_SERIAL_NUMBER[0] != '\0'
                        ? MyConf.E_SERIAL_NUMBER
                        : "TRIAL-CAVITY-01";
                }

                if (jsonDoc.overflowed()) {
                    ESP_LOGW(TAG,
                             "JSON document allocation failed at batch=%u",
                             (unsigned)loaded);

                    if (!reduce_batch()) {
                        break;
                    }
                    continue;
                }

                const size_t measured_bytes = measureJson(jsonDoc);

                char *candidate = (char *)heap_caps_malloc(
                    measured_bytes + 1U,
                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

                if (candidate == nullptr) {
                    ESP_LOGW(TAG,
                             "PSRAM payload allocation failed at batch=%u "
                             "(bytes=%u)",
                             (unsigned)loaded,
                             (unsigned)(measured_bytes + 1U));

                    if (!reduce_batch()) {
                        break;
                    }
                    continue;
                }

                const size_t written = serializeJson(
                    jsonDoc, candidate, measured_bytes + 1U);

                if (written != measured_bytes) {
                    heap_caps_free(candidate);

                    ESP_LOGW(TAG,
                             "JSON serialization incomplete at batch=%u",
                             (unsigned)loaded);

                    if (!reduce_batch()) {
                        break;
                    }
                    continue;
                }

                candidate[written] = '\0';

                payload_guard.buffer = candidate;
                payload_data = candidate;
                payload_length = written;
                break;
            }

            if (payload_data == nullptr) {
                ESP_LOGE(TAG,
                         "Cannot create JSON payload; queue preserved");

                ESP_LOGE(TAG,
                         "Heap internal free=%u largest=%u PSRAM free=%u",
                         (unsigned)heap_caps_get_free_size(
                             MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                         (unsigned)heap_caps_get_largest_free_block(
                             MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                         (unsigned)heap_caps_get_free_size(
                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));

                vTaskDelay(pdMS_TO_TICKS(1000));
                continue;
            }

            if (loaded < originally_loaded) {
                ESP_LOGW(TAG,
                         "Reducing upload batch from %u to %u "
                         "due to memory availability",
                         (unsigned)originally_loaded,
                         (unsigned)loaded);
            }


        }

        String host_str = get_host_from_url(MyConf.E_HTTP_URL);
        IPAddress resolved_ip;
        if (!WiFi.hostByName(host_str.c_str(), resolved_ip)) {
            web_log_print("HTTP_PUSH: Push failed (%d/%d)\n", (int)loaded, MAX_QUEUE_RECORDS);
            web_log_print("QUEUE: Preserved (%d/%d)\n", (int)queued_count, MAX_QUEUE_RECORDS);
            push_failure_logged = true;
            led_update_queue_indicator(queued_count > 0, true);

            in_flush_mode = false;
            wait_for_reconnect = true;
            continue;
        }

        // Only transmit EPC data over HTTPS.
        ESP_LOGI(TAG, "PUSH_ATTEMPT: preparing %u records; persistent queue=%u",
                 (unsigned)loaded, (unsigned)queued_count);
        bool is_https = String(MyConf.E_HTTP_URL).startsWith("https://");

        int code = -1;
        String response = "";
        int last_err = 0;

        if (!is_https) {
            web_log_print(
                "HTTP_PUSH: Refusing non-HTTPS URL. Configure an https:// endpoint; "
                "plain HTTP is disabled.\n"
            );
        } else {
WiFiClientSecure ssl_client;

            // Verify the server certificate against the configured CA bundle.
            ssl_client.useBuiltinCACertBundle();

            HTTPClient http;
            bool http_started = http.begin(ssl_client, MyConf.E_HTTP_URL);

            if (http_started) {
                http.setConnectTimeout(15000);
                http.setTimeout(10000);
                http.addHeader("Accept", "application/json");
                http.addHeader("Content-Type", "application/json");

                                const uint32_t push_post_started_ms = millis();
                code = http.POST(reinterpret_cast<uint8_t *>(payload_data), payload_length);
                ESP_LOGI(TAG,
                         "PUSH_HTTP: POST returned status=%d elapsed_ms=%u",
                         code, (unsigned)(millis() - push_post_started_ms));

                if (code > 0) {
                    // Upload success/failure is determined by the HTTP status code below.
                    // The response body is not parsed; avoid waiting for an unused body
                    // before releasing the HTTPS client and advancing the queue.
                    response = "";

                } else {
                    char err_buf[128] = {0};
                    last_err = ssl_client.lastError(
                        err_buf, sizeof(err_buf)
                    );

                    web_log_print(
                        "HTTP_PUSH: HTTPS request failed (code=%d, "
                        "ssl_err=%d, detail=%s). No HTTP fallback; "
                        "queued EPCs will be retained.\n",
                        code, last_err, err_buf
                    );
                }

                http.end();
            } else {
                web_log_print(
                    "HTTP_PUSH: Could not initialize HTTPS client. "
                    "No HTTP fallback; queued EPCs will be retained.\n"
                );
            }
        }

        HTTP_DBG_PRINT("HTTP_PUSH: http_push_task server response code: %d, body: %s\n", code, response.length() > 0 ? response.substring(0, 128).c_str() : "");

        if (code >= 200 && code < 300) {
            http_push_accepted_read_idx = read_idx;
            http_push_accepted_count = (uint32_t)loaded;
            http_push_accepted_commit_pending = true;
            bool queue_commit_ok = false;

            if (xSemaphoreTakeRecursive(spiffs_mutex, pdMS_TO_TICKS(3000)) == pdTRUE) {
                queue_metadata_t meta = {};

                if (read_metadata(&meta) &&
                    meta.read_idx == read_idx &&
                    meta.queued_count >= loaded) {

                    meta.read_idx += loaded;
                    meta.queued_count -= loaded;
                    meta.synced_count += loaded;

                    if (write_metadata(&meta)) {
                        for (size_t history_i = 0; history_i < loaded; ++history_i) {
                            strncpy(recent_pushed_epcs[recent_pushed_next], send_batch[history_i].epc,
                                    sizeof(recent_pushed_epcs[recent_pushed_next]) - 1U);
                            recent_pushed_epcs[recent_pushed_next][sizeof(recent_pushed_epcs[recent_pushed_next]) - 1U] = '\0';
                            recent_pushed_next = (recent_pushed_next + 1U) % RECENT_PUSHED_EPC_HISTORY;
                            if (recent_pushed_count < RECENT_PUSHED_EPC_HISTORY) ++recent_pushed_count;
                        }
                        http_push_accepted_commit_pending = false;
                        total_synced += loaded;

                        web_log_print(
                            "HTTP_PUSH: Push successful (%d/%d)\n",
                            (int)loaded, MAX_QUEUE_RECORDS);
                        web_log_print(
                            "QUEUE: Remaining (%d/%d)\n",
                            (int)meta.queued_count, MAX_QUEUE_RECORDS);

                        push_failure_logged = false;
                        led_update_queue_indicator(meta.queued_count > 0, false);
                        retry_backoff_sec = 30;
                        queue_commit_ok = true;
                    } else {
                        ESP_LOGE(TAG,
                            "HTTP returned success, but queue metadata commit failed. "
                            "Keeping queue state unconfirmed; retry may duplicate this batch.");
                    }
                } else {
                    ESP_LOGE(TAG,
                        "HTTP returned success, but queue metadata could not be validated "
                        "or the batch exceeds the queued count. Queue advancement refused.");
                }

                xSemaphoreGiveRecursive(spiffs_mutex);
            } else {
                ESP_LOGE(TAG,
                    "HTTP returned success, but SPIFFS mutex unavailable. "
                    "Queue advancement refused.");
            }

            if (queue_commit_ok) {
                led_flash_sync_success();
                matrix_led_notify_batch_pushed((uint32_t)loaded);
            } else {
                push_failure_logged = true;
                led_update_queue_indicator(true, true);
            }

            // Pace successful upload cycles to reduce API HTTP 429 rate limits.
            vTaskDelay(pdMS_TO_TICKS(9000));
        } else {
            uint32_t current_queued = 0;
            if (xSemaphoreTakeRecursive(spiffs_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {
                queue_metadata_t meta;
                read_metadata(&meta);
                meta.failed_count++;
                write_metadata(&meta);
                current_queued = meta.queued_count;
                xSemaphoreGiveRecursive(spiffs_mutex);
            }
            HTTP_DBG_PRINT("HTTP_PUSH: http_push_task sync failed. Backoff sleeping...\n");
            web_log_print("HTTP_PUSH: Push failed (%d/%d)\n", (int)loaded, MAX_QUEUE_RECORDS);
            web_log_print("QUEUE: Preserved (%u/%d)\n", (unsigned int)current_queued, MAX_QUEUE_RECORDS);
            
            in_flush_mode = false;
            wait_for_reconnect = true;
            push_failure_logged = true;
            led_update_queue_indicator(queued_count > 0, true);
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

void http_push_init(void)
{
    HTTP_DBG_PRINT("HTTP_PUSH: HTTP Push initialization started\n");

    if (http_push_disabled) return;

    http_push_load_batch_size();

    // NVS-protected, one-time initialization for a fresh SPIFFS partition.
    // State 0 = never initialized; 1 = format attempted; 2 = initialized.
    nvs_handle_t fs_init_handle;
    esp_err_t fs_nvs_err =
        nvs_open("fs_init", NVS_READWRITE, &fs_init_handle);

    if (fs_nvs_err != ESP_OK) {
        ESP_LOGE(TAG, "Cannot verify SPIFFS initialization state: %s",
                 esp_err_to_name(fs_nvs_err));
        http_push_disabled = true;
        return;
    }

    uint8_t spiffs_state = 0;
    fs_nvs_err = nvs_get_u8(fs_init_handle, "spiffs_state", &spiffs_state);

    if (fs_nvs_err != ESP_OK && fs_nvs_err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGE(TAG, "Cannot read SPIFFS initialization state: %s",
                 esp_err_to_name(fs_nvs_err));
        nvs_close(fs_init_handle);
        http_push_disabled = true;
        return;
    }

    bool spiffs_mounted = false;

    for (int retries = 0; retries < 3; ++retries) {
        if (SPIFFS.begin(false)) {
            spiffs_mounted = true;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }

    if (!spiffs_mounted) {
        if (spiffs_state != 0) {
            ESP_LOGE(TAG,
                     "SPIFFS mount failed; previous initialization exists. "
                     "Refusing automatic format to protect stored EPCs.");
            nvs_close(fs_init_handle);
            http_push_disabled = true;
            return;
        }

        // Persist the attempt BEFORE formatting so a reboot cannot
        // accidentally trigger repeated formatting.
        fs_nvs_err = nvs_set_u8(fs_init_handle, "spiffs_state", 1);
        if (fs_nvs_err == ESP_OK) {
            fs_nvs_err = nvs_commit(fs_init_handle);
        }

        if (fs_nvs_err != ESP_OK) {
            ESP_LOGE(TAG, "Cannot record SPIFFS format state: %s",
                     esp_err_to_name(fs_nvs_err));
            nvs_close(fs_init_handle);
            http_push_disabled = true;
            return;
        }

        ESP_LOGW(TAG,
                 "Fresh-board SPIFFS not mounted. Formatting SPIFFS partition once.");

        if (!SPIFFS.format()) {
            ESP_LOGE(TAG, "Initial SPIFFS format failed.");
            nvs_close(fs_init_handle);
            http_push_disabled = true;
            return;
        }

        if (!SPIFFS.begin(false)) {
            ESP_LOGE(TAG, "SPIFFS mount failed after initial format.");
            nvs_close(fs_init_handle);
            http_push_disabled = true;
            return;
        }

        ESP_LOGI(TAG, "Fresh-board SPIFFS formatted and mounted successfully.");
    }

    // Persist initialized state. Never auto-format this partition again.
    fs_nvs_err = nvs_set_u8(fs_init_handle, "spiffs_state", 2);
    if (fs_nvs_err == ESP_OK) {
        fs_nvs_err = nvs_commit(fs_init_handle);
    }

    nvs_close(fs_init_handle);

    if (fs_nvs_err != ESP_OK) {
        ESP_LOGE(TAG, "Cannot persist SPIFFS initialized state: %s",
                 esp_err_to_name(fs_nvs_err));
        http_push_disabled = true;
        return;
    }

    ESP_LOGI(TAG, "SPIFFS initialization state verified.");

    ESP_LOGI(TAG, "SPIFFS capacity: used=%u total=%u free=%u bytes",
             (unsigned)SPIFFS.usedBytes(), (unsigned)SPIFFS.totalBytes(),
             (unsigned)(SPIFFS.totalBytes() - SPIFFS.usedBytes()));
    spiffs_mutex = xSemaphoreCreateRecursiveMutex();
    if (spiffs_mutex == NULL) {
        ESP_LOGE(TAG, "Failed to create SPIFFS mutex. Disabling http push.");
        http_push_disabled = true;
        return;
    }

    if (http_tag_queue == NULL) {
    http_tag_queue = xQueueCreate(128, sizeof(rfid_tag_data_t));
    HTTP_DBG_PRINT("HTTP_PUSH: HTTP input queue created: %s\n",
                   http_tag_queue != NULL ? "YES" : "NO");
    if (http_tag_queue == NULL) {
        ESP_LOGE(TAG, "Failed to create input queue. Disabling http push.");
        http_push_disabled = true;
        return;
    }
}

    xSemaphoreTakeRecursive(spiffs_mutex, portMAX_DELAY);
    queue_metadata_t meta;
    read_metadata(&meta);
    total_synced = meta.synced_count;
    g_received_count = meta.received_count;
    g_next_sequence = meta.next_seq > 0 ? meta.next_seq : 1001;
    ESP_LOGI(TAG, "Status indicators loaded: Recv=%u Stored=%u Synced=%u Failed=%u Dropped=%u Queue=%u NextSeq=%u",
             (unsigned int)meta.received_count, (unsigned int)meta.stored_count, (unsigned int)meta.synced_count,
             (unsigned int)meta.failed_count, (unsigned int)meta.dropped_count, (unsigned int)meta.queued_count,
             (unsigned int)g_next_sequence);
    xSemaphoreGiveRecursive(spiffs_mutex);

    BaseType_t col_task = xTaskCreatePinnedToCore(
        http_collector_task,
        "http_coll_task",
        4096,
        NULL,
        5,
        NULL,
        1
    );

    BaseType_t push_task = xTaskCreatePinnedToCore(
        http_push_task,
        "http_push_task",
        8192,
        NULL,
        4,
        &http_push_task_handle,
        1
    );



    HTTP_DBG_PRINT("HTTP_PUSH: Collector task creation result: %s\n",
                   col_task == pdPASS ? "SUCCESS" : "FAILED");
    HTTP_DBG_PRINT("HTTP_PUSH: HTTP push task creation result: %s\n",
                   push_task == pdPASS ? "SUCCESS" : "FAILED");

    if (col_task != pdPASS || push_task != pdPASS) {
        ESP_LOGE(TAG, "Failed to build FreeRTOS background tasks!");
        http_push_disabled = true;
    }
}

bool http_push_enqueue(const rfid_tag_data_t *tag_data)
{
    HTTP_DBG_PRINT("HTTP_PUSH: http_push_enqueue entered\n");
    if (http_push_disabled) return false;
    if (http_tag_queue == NULL) {
        HTTP_DBG_PRINT("HTTP_PUSH: Enqueue failed: HTTP input queue is NULL\n");
        return false;
    }
    BaseType_t res = xQueueSend(http_tag_queue, tag_data, 0);
    HTTP_DBG_PRINT("HTTP_PUSH: xQueueSend result: %s\n", res == pdTRUE ? "SUCCESS" : "FAILED");
    return (res == pdTRUE);
}


// Resolve recent EPCs to their position in the pending persistent FIFO queue.
// Search backwards from the tail because the dashboard displays recently scanned tags;
// this returns the newest pending occurrence when an EPC appears more than once.
// The scan uses small contiguous blocks and stops as soon as every EPC is found.

void http_push_get_epc_queue_positions(
    const char *const epcs[], size_t count, uint32_t *positions)
{
    if (positions == nullptr) return;

    for (size_t i = 0; i < count; ++i)
        positions[i] = 0;

    if (epcs == nullptr || count == 0 || spiffs_mutex == nullptr)
        return;

    queue_metadata_t snapshot = {};
    FILE *f_data = nullptr;

    // Obtain a consistent starting snapshot.
    if (xSemaphoreTakeRecursive(spiffs_mutex, pdMS_TO_TICKS(100)) != pdTRUE)
        return;

    bool valid = read_metadata(&snapshot) &&
                 snapshot.queued_count > 0;

    if (valid)
        f_data = fopen("/spiffs/queue.bin", "rb");

    xSemaphoreGiveRecursive(spiffs_mutex);

    if (!valid || f_data == nullptr)
        return;

    uint32_t queued = snapshot.queued_count;

    if (queued > MAX_QUEUE_RECORDS)
        queued = MAX_QUEUE_RECORDS;

    // Small bounded blocks prevent dashboard requests from monopolising
    // the SPIFFS mutex needed by the HTTP uploader.
    constexpr size_t LOOKUP_BLOCK_RECORDS = 32;

    rfid_record_t block[LOOKUP_BLOCK_RECORDS];

    uint32_t scanned = 0;
    size_t unresolved = 0;

    for (size_t i = 0; i < count; ++i) {
        if (epcs[i] != nullptr && epcs[i][0] != '\0')
            ++unresolved;
    }

    while (scanned < queued && unresolved > 0) {

        const uint32_t tail_distance = queued - 1U - scanned;

        const uint32_t end_slot =
            ((snapshot.read_idx % MAX_QUEUE_RECORDS) +
             tail_distance) % MAX_QUEUE_RECORDS;

        uint32_t remaining = queued - scanned;

        size_t n = remaining < LOOKUP_BLOCK_RECORDS
                       ? (size_t)remaining
                       : LOOKUP_BLOCK_RECORDS;

        if (n > (size_t)end_slot + 1U)
            n = (size_t)end_slot + 1U;

        const uint32_t start_slot =
            end_slot - (uint32_t)n + 1U;

        const long byte_offset =
            (long)start_slot * (long)sizeof(rfid_record_t);

        // Lock only for this small read operation.
        if (xSemaphoreTakeRecursive(
                spiffs_mutex, pdMS_TO_TICKS(50)) != pdTRUE) {
            break;
        }

        bool seek_ok = (fseek(f_data, byte_offset, SEEK_SET) == 0);

        size_t got = seek_ok
                         ? fread(block, sizeof(rfid_record_t), n, f_data)
                         : 0;

        xSemaphoreGiveRecursive(spiffs_mutex);

        if (got == 0)
            break;

        // Search newest records first.
        for (size_t rev = got; rev > 0 && unresolved > 0; --rev) {

            const size_t j = rev - 1;

            const uint32_t queue_position =
                queued - scanned - (uint32_t)got +
                (uint32_t)j + 1U;

            for (size_t k = 0; k < count; ++k) {

                if (positions[k] != 0 ||
                    epcs[k] == nullptr ||
                    epcs[k][0] == '\0')
                    continue;

                if (strncmp(block[j].epc, epcs[k],
                            sizeof(block[j].epc)) == 0) {

                    positions[k] = queue_position;
                    --unresolved;
                }
            }
        }

        scanned += (uint32_t)got;

        if (got < n)
            break;

        taskYIELD();
    }

    // Close and verify that the queue did not change during the scan.
    if (xSemaphoreTakeRecursive(spiffs_mutex, portMAX_DELAY) == pdTRUE) {

        queue_metadata_t final_meta = {};

        bool stable =
            read_metadata(&final_meta) &&
            final_meta.read_idx == snapshot.read_idx &&
            final_meta.write_idx == snapshot.write_idx &&
            final_meta.queued_count == snapshot.queued_count;

        fclose(f_data);

        xSemaphoreGiveRecursive(spiffs_mutex);

        // Never return stale queue positions.
        if (!stable) {
            for (size_t i = 0; i < count; ++i)
                positions[i] = 0;
        }

    } else {
        fclose(f_data);
    }
}


void http_push_get_epc_pushed_statuses(const char *const epcs[], size_t count, uint8_t *pushed)
{
    if (pushed == nullptr) return;
    for (size_t i = 0; i < count; ++i) pushed[i] = 0;
    if (epcs == nullptr || count == 0 || spiffs_mutex == nullptr) return;
    if (xSemaphoreTakeRecursive(spiffs_mutex, pdMS_TO_TICKS(50)) != pdTRUE) return;
    for (size_t i = 0; i < count; ++i) {
        if (epcs[i] == nullptr || epcs[i][0] == '\0') continue;
        for (size_t j = 0; j < recent_pushed_count; ++j) {
            if (strncmp(recent_pushed_epcs[j], epcs[i], sizeof(recent_pushed_epcs[j])) == 0) {
                pushed[i] = 1;
                break;
            }
        }
    }
    xSemaphoreGiveRecursive(spiffs_mutex);
}

bool http_push_clear_queue(void)
{
    if (spiffs_mutex != NULL) {
        if (xSemaphoreTakeRecursive(spiffs_mutex, pdMS_TO_TICKS(2000)) != pdTRUE) {
            return false;
        }
    }

    if (queue_metadata_recovery_required) {
        ESP_LOGE(TAG, "Queue clear refused: metadata recovery is required; preserving queue files.");
        if (spiffs_mutex != NULL) xSemaphoreGiveRecursive(spiffs_mutex);
        return false;
    }

    ram_batch_count = 0;

    if (http_tag_queue != NULL) {
        xQueueReset(http_tag_queue);
    }

    queue_metadata_t meta;
    memset(&meta, 0, sizeof(queue_metadata_t));
    meta.magic = 0x51554555;
    meta.version = 1;
    meta.next_seq = 1001;
    write_metadata(&meta);

    g_next_sequence = 1001;
    g_received_count = 0;

    unlink("/spiffs/queue.bin");

    wait_for_reconnect = false;
    in_flush_mode = false;

    if (spiffs_mutex != NULL) {
        xSemaphoreGiveRecursive(spiffs_mutex);
    }

    web_log_print("QUEUE: Cleared by user request (0/%d)\n", MAX_QUEUE_RECORDS);
    ESP_LOGI(TAG, "Queue cleared: 0 EPCs remaining in buffer");
    return true;
}

uint32_t http_push_get_queue_count(void)
{
    uint32_t count = (uint32_t)ram_batch_count;
    if (http_tag_queue != NULL) {
        count += (uint32_t)uxQueueMessagesWaiting(http_tag_queue);
    }

    queue_metadata_t meta = {};
    if (!queue_metadata_cache_load(&meta) && !queue_metadata_recovery_required) {
        // Startup fallback only. Once cached, telemetry never contends for SPIFFS.
        if (spiffs_mutex != NULL &&
            xSemaphoreTakeRecursive(spiffs_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            (void)read_metadata(&meta);
            xSemaphoreGiveRecursive(spiffs_mutex);
        }
        (void)queue_metadata_cache_load(&meta);
    }
    if (queue_metadata_cache_load(&meta)) {
        count += meta.queued_count;
    }
    return count;
}
