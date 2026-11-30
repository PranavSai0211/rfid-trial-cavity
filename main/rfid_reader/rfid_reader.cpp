#include "rfid_reader/rfid_reader.h"
#include "http-config/http-config.h"
#include "eeprom-conf/eeprom-conf.h"
#include "timer-config/timer-config.h"
#include "led-config/led-config.h"
#include "led-config/matrix-led.h"
#include "eeprom-conf/eeprom-conf.h"

#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <memory>

#include "Arduino.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "usb/cdc_acm_host.h"
#include "usb/vcp.hpp"
#include "usb/vcp_cp210x.hpp"
#include "usb/usb_host.h"

using namespace esp_usb;

static const char *TAG = "RFID_USB";

#define STR02_BAUDRATE               115200
#define STR02_STOP_BITS              0
#define STR02_PARITY                 0
#define STR02_DATA_BITS              8
#define STR02_RX_BUFFER_SIZE         2048
#define STR02_MAX_TAGS               256
#define STR02_INVENTORY_TIMEOUT_MS   1000
#define STR02_INTER_SCAN_DELAY_MS    50
#define DR90X_INVENTORY_INTERVAL_MS 60000
static volatile uint32_t g_last_dr90x_accepted_tag_sec = 0;
#define STR02_DEFAULT_POWER_DBM     15

// Confirmed working on the user's STR-02 USB/CP2102N path.
static const uint8_t STR02_INVENTORY_CMD[] = {
    0x06, 0xFF, 0x01, 0x04, 0x00, 0x7E, 0xF3
};

// Confirmed working DR90X USB CDC inventory command (native USB CDC).
#define DR90X_VID                  0x2E3C
#define DR90X_PID                  0x5750
#define DR90X_USB_INTERFACE        0
#define DR90X_BAUDRATE             115200
#define DR90X_STOP_BITS            0
#define DR90X_PARITY               0
#define DR90X_DATA_BITS            8

static const uint8_t DR90X_INVENTORY_CMD[] = {
    0xA3, 0xA0, 0x00, 0x01, 0x00, 0x16, 0x00, 0xA3,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x01, 0xFD
};

static const uint8_t DR90X_STOP_INVENTORY_CMD[] = {
    0xA3, 0xA0, 0x00, 0x01, 0x00, 0x0A, 0x00, 0x02, 0x01, 0x50
};


#define STR02_CMD_SET_POWER     0x2F
#define STR02_CMD_SET_ANTENNA   0x3F
#define STR02_CMD_SET_READ_MODE 0x76
#define STR02_CMD_BUZZER        0x33
#define STR02_CMD_SET_BEEP_NOTIF 0x40
#define STR02_BROADCAST_ADDRESS 0xFF

#define MAX_UNIQUE_SESSION_TAGS 256

struct session_unique_t {
    bool active;
    uint8_t epc[RFID_MAX_EPC_BYTES];
    size_t len;
};

static session_unique_t g_unique_session_tags[MAX_UNIQUE_SESSION_TAGS];
static uint32_t g_unique_count = 0;

static rfid_recent_tag_t g_recent_tags[RFID_RECENT_TAGS_MAX];
static size_t g_recent_tags_count = 0;
static SemaphoreHandle_t g_recent_tags_mutex = nullptr;

struct cooldown_entry_t {
    bool occupied;
    uint8_t epc[RFID_MAX_EPC_BYTES];
    size_t len;
    int64_t last_print_ms;
};

struct rfid_state_t {
    bool initialized = false;
    volatile bool running = false;
    volatile bool disconnected = false;
    volatile bool connected = false;
    uint8_t pending_beeps = 0;
    rfid_reader_config_t config{};
    rfid_reader_model_t reader_type = RFID_READER_TYPE_STR02;
    QueueHandle_t tag_queue = nullptr;
    SemaphoreHandle_t tx_mutex = nullptr;
    SemaphoreHandle_t disconnected_sem = nullptr;
    SemaphoreHandle_t inventory_complete_sem = nullptr;
    TaskHandle_t reader_task = nullptr;
    TaskHandle_t usb_lib_task_handle = nullptr;
    CdcAcmDevice *vcp = nullptr;
    uint8_t rx_buffer[STR02_RX_BUFFER_SIZE]{};
    size_t rx_buffer_len = 0;
    uint8_t work_mode = 0;
    cooldown_entry_t cooldown[STR02_MAX_TAGS]{};
};

static rfid_state_t g_state;
static rfid_telemetry_t g_telemetry = {0, 0, "None", "None"};


static void get_formatted_time(char *buf, size_t max_len)
{
    if (!buf || max_len == 0) {
        return;
    }

    struct tm ti = {};
    if (getLocalTime(&ti, 5) && ti.tm_year >= 70) {
        snprintf(buf, max_len,
                 "%04d-%02d-%02d %02d:%02d:%02d",
                 ti.tm_year + 1900,
                 ti.tm_mon + 1,
                 ti.tm_mday,
                 ti.tm_hour,
                 ti.tm_min,
                 ti.tm_sec);
    } else {
        snprintf(buf, max_len, "Time unavailable");
    }
}

static uint16_t crc16_lsb(const uint8_t *data, size_t length)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1U) ? static_cast<uint16_t>((crc >> 1) ^ 0x8408) : static_cast<uint16_t>(crc >> 1);
        }
    }
    return crc;
}

static esp_err_t build_str02_command(uint8_t command, const uint8_t *parameters,
                                     size_t parameter_length, uint8_t *frame,
                                     size_t frame_capacity, size_t *frame_length)
{
    if (!frame || !frame_length || (parameter_length > 0 && !parameters)) {
        return ESP_ERR_INVALID_ARG;
    }

    const size_t total_length = parameter_length + 5U;
    if (total_length > frame_capacity || total_length > 256U) {
        return ESP_ERR_INVALID_SIZE;
    }

    frame[0] = static_cast<uint8_t>(total_length - 1U);
    frame[1] = STR02_BROADCAST_ADDRESS;
    frame[2] = command;
    if (parameter_length) {
        memcpy(&frame[3], parameters, parameter_length);
    }

    uint16_t crc = crc16_lsb(frame, total_length - 2U);
    frame[total_length - 2U] = static_cast<uint8_t>(crc & 0xFFU);
    frame[total_length - 1U] = static_cast<uint8_t>((crc >> 8U) & 0xFFU);
    *frame_length = total_length;
    return ESP_OK;
}

static void bytes_to_hex(const uint8_t *data, size_t len, char *out, size_t cap)
{
    static const char hex[] = "0123456789ABCDEF";
    if (!out || cap == 0) return;
    size_t max_bytes = (cap - 1U) / 2U;
    if (len > max_bytes) len = max_bytes;
    for (size_t i = 0; i < len; ++i) {
        out[2 * i] = hex[(data[i] >> 4) & 0x0F];
        out[2 * i + 1] = hex[data[i] & 0x0F];
    }
    out[2 * len] = '\0';
}

static bool header_filter_active()
{
    return MyConf.E_HEADER_CFG[0] != '\0';
}

static bool header_matches(const char *epc_string)
{
    if (!epc_string) return false;

    char temp[130];
    strncpy(temp, MyConf.E_HEADER_CFG, sizeof(temp) - 1);
    temp[sizeof(temp) - 1] = '\0';

    char *token = strtok(temp, ", \t\r\n");
    while (token) {
        const size_t token_len = strlen(token);

        if (token_len > 0 && strlen(epc_string) >= token_len) {
            bool match = true;

            for (size_t i = 0; i < token_len; ++i) {
                if (toupper(static_cast<unsigned char>(epc_string[i])) !=
                    toupper(static_cast<unsigned char>(token[i]))) {
                    match = false;
                    break;
                }
            }

            if (match) {
                return true;
            }
        }

        token = strtok(nullptr, ", \t\r\n");
    }

    return false;
}

// Duplicate interval is stored independently in NVS to avoid changing the existing EEPROM/MyConf layout.
static constexpr uint32_t DUPLICATE_INTERVAL_DEFAULT_SECONDS = 60U;
static constexpr uint32_t DUPLICATE_INTERVAL_MAX_SECONDS = 86400U;
static constexpr const char *DUPLICATE_NVS_NAMESPACE = "rfid_cfg";
static constexpr const char *DUPLICATE_NVS_KEY = "duplicate_sec";
static portMUX_TYPE s_duplicate_interval_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_duplicate_interval_seconds = DUPLICATE_INTERVAL_DEFAULT_SECONDS;
static bool s_duplicate_nvs_ready = false;

static esp_err_t duplicate_interval_nvs_init()
{
    if (s_duplicate_nvs_ready) return ESP_OK;
    // Never erase NVS automatically; a storage error must not risk unrelated settings.
    esp_err_t err = nvs_flash_init();
    if (err == ESP_OK) {
        s_duplicate_nvs_ready = true;
    } else {
        ESP_LOGW(TAG, "Duplicate interval NVS unavailable: %s", esp_err_to_name(err));
    }
    return err;
}

static uint32_t duplicate_interval_get_seconds_internal()
{
    uint32_t seconds;
    portENTER_CRITICAL(&s_duplicate_interval_mux);
    seconds = s_duplicate_interval_seconds;
    portEXIT_CRITICAL(&s_duplicate_interval_mux);
    return seconds;
}

static uint32_t duplicate_interval_get_ms_internal()
{
    return duplicate_interval_get_seconds_internal() * 1000U;
}

static uint32_t duplicate_interval_load_seconds(uint32_t default_seconds)
{
    if (duplicate_interval_nvs_init() != ESP_OK) return default_seconds;

    nvs_handle_t handle;
    esp_err_t err = nvs_open(DUPLICATE_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) return default_seconds;
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Could not open duplicate interval setting: %s", esp_err_to_name(err));
        return default_seconds;
    }

    uint32_t stored_seconds = default_seconds;
    err = nvs_get_u32(handle, DUPLICATE_NVS_KEY, &stored_seconds);
    nvs_close(handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) return default_seconds;
    if (err != ESP_OK || stored_seconds > DUPLICATE_INTERVAL_MAX_SECONDS) {
        ESP_LOGW(TAG, "Stored duplicate interval invalid; using %u seconds", (unsigned)default_seconds);
        return default_seconds;
    }
    return stored_seconds;
}

static bool cooldown_allows(const uint8_t *epc, size_t len, int64_t now_ms)
{
    const uint32_t timeout_ms = duplicate_interval_get_ms_internal();
    if (timeout_ms == 0U) return true; // Explicitly allow every repeated EPC when interval is zero.

    // 1. Check if tag exists in cooldown table
    for (size_t i = 0; i < STR02_MAX_TAGS; ++i) {
        if (!g_state.cooldown[i].occupied) continue;
        if (g_state.cooldown[i].len == len && memcmp(g_state.cooldown[i].epc, epc, len) == 0) {
            if ((now_ms - g_state.cooldown[i].last_print_ms) >= static_cast<int64_t>(timeout_ms)) {
                // Configured interval elapsed since last accepted read: allow it again and restart cooldown
                g_state.cooldown[i].last_print_ms = now_ms;
                return true;
            }
            // Configured interval has not elapsed: suppress duplicate
            return false;
        }
    }

    // 2. New tag: find unoccupied slot or expired slot
    for (size_t i = 0; i < STR02_MAX_TAGS; ++i) {
        if (!g_state.cooldown[i].occupied || (now_ms - g_state.cooldown[i].last_print_ms) >= static_cast<int64_t>(timeout_ms)) {
            g_state.cooldown[i].occupied = true;
            g_state.cooldown[i].len = len;
            memcpy(g_state.cooldown[i].epc, epc, len);
            g_state.cooldown[i].last_print_ms = now_ms;
            return true;
        }
    }

    // 3. Fallback: Evict oldest entry when table is full
    size_t oldest = 0;
    for (size_t i = 1; i < STR02_MAX_TAGS; ++i) {
        if (g_state.cooldown[i].last_print_ms < g_state.cooldown[oldest].last_print_ms) oldest = i;
    }
    g_state.cooldown[oldest].occupied = true;
    g_state.cooldown[oldest].len = len;
    memcpy(g_state.cooldown[oldest].epc, epc, len);
    g_state.cooldown[oldest].last_print_ms = now_ms;
    return true;
}

static bool register_session_unique(const uint8_t *epc, size_t len)
{
    for (size_t i = 0; i < MAX_UNIQUE_SESSION_TAGS; i++) {
        if (g_unique_session_tags[i].active && g_unique_session_tags[i].len == len) {
            if (memcmp(g_unique_session_tags[i].epc, epc, len) == 0) {
                return false;
            }
        }
    }
    for (size_t i = 0; i < MAX_UNIQUE_SESSION_TAGS; i++) {
        if (!g_unique_session_tags[i].active) {
            g_unique_session_tags[i].active = true;
            g_unique_session_tags[i].len = len;
            memcpy(g_unique_session_tags[i].epc, epc, len);
            g_unique_count++;
            return true;
        }
    }
    return false;
}

static void record_recent_tag(const char *epc_str, const char *time_str, bool matched)
{
    if (!epc_str || !time_str) return;
    if (g_recent_tags_mutex && xSemaphoreTake(g_recent_tags_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        for (size_t i = RFID_RECENT_TAGS_MAX - 1; i > 0; --i) {
            g_recent_tags[i] = g_recent_tags[i - 1];
        }
        strncpy(g_recent_tags[0].epc, epc_str, sizeof(g_recent_tags[0].epc) - 1);
        g_recent_tags[0].epc[sizeof(g_recent_tags[0].epc) - 1] = '\0';
        strncpy(g_recent_tags[0].time, time_str, sizeof(g_recent_tags[0].time) - 1);
        g_recent_tags[0].time[sizeof(g_recent_tags[0].time) - 1] = '\0';
        g_recent_tags[0].matched = matched;
        if (g_recent_tags_count < RFID_RECENT_TAGS_MAX) g_recent_tags_count++;
        xSemaphoreGive(g_recent_tags_mutex);
    }
}

size_t rfid_reader_get_recent_tags(rfid_recent_tag_t *out_tags, size_t max_count)
{
    if (!out_tags || max_count == 0) return 0;
    size_t count = 0;
    if (g_recent_tags_mutex && xSemaphoreTake(g_recent_tags_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        count = (g_recent_tags_count < max_count) ? g_recent_tags_count : max_count;
        for (size_t i = 0; i < count; ++i) {
            out_tags[i] = g_recent_tags[i];
        }
        xSemaphoreGive(g_recent_tags_mutex);
    }
    return count;
}

static void process_decoded_tag(rfid_tag_data_t &tag)
{
    // RSSI filtering intentionally disabled for now; retain RSSI only for display/telemetry.

    const int64_t now_ms = esp_timer_get_time() / 1000LL;

    matrix_led_notify_tag_seen();

    // Presence heartbeat: call BEFORE duplicate suppression.

    // 60-Second Debounce/Cooldown Filter:
    if (!cooldown_allows(tag.epc, tag.epc_length, now_ms)) {
        return;
    }

    // Track the most recent EPC accepted past the duplicate filter.
    // Use monotonic uptime, not wall-clock time.
    if (g_state.reader_type == RFID_READER_TYPE_DR90X) {
        g_last_dr90x_accepted_tag_sec =
            static_cast<uint32_t>(now_ms / 1000LL);
    }

    register_session_unique(tag.epc, tag.epc_length);

    char time_str[64];
    get_formatted_time(time_str, sizeof(time_str));

    g_telemetry.total_scanned_count++;
    g_telemetry.unique_scanned_count = g_unique_count;
    strncpy(g_telemetry.last_scanned_epc, tag.epc_string, sizeof(g_telemetry.last_scanned_epc) - 1);
    g_telemetry.last_scanned_epc[sizeof(g_telemetry.last_scanned_epc) - 1] = '\0';
    strncpy(g_telemetry.last_scanned_time, time_str, sizeof(g_telemetry.last_scanned_time) - 1);
    g_telemetry.last_scanned_time[sizeof(g_telemetry.last_scanned_time) - 1] = '\0';

    const bool filter_active = header_filter_active();
    const bool prefix_match = !filter_active || header_matches(tag.epc_string);

    record_recent_tag(tag.epc_string, time_str, prefix_match);

    printf("----------------------------------------\n");
    printf("Reader:         %s\n",
           g_state.reader_type == RFID_READER_TYPE_DR90X ? "DR90X" :
           g_state.reader_type == RFID_READER_TYPE_STR02 ? "STR-02" : "IDT88");
    printf("EPC:            %s\n", tag.epc_string);
    printf("RSSI:         %d dBm\n", (int)tag.rssi);
    printf("Detected Time:  %s\n", time_str);
    if (filter_active) {
        printf("Header Match:   %s\n", prefix_match ? "YES (allowed)" : "NO (disallowed)");
    } else {
        printf("Header Match:   ALL (no filter)\n");
    }
    ESP_LOGI(TAG,
             "TAG_READ reader=%s EPC=%s RSSI=%d dBm time=%s header_match=%s",
             g_state.reader_type == RFID_READER_TYPE_DR90X ? "DR90X" :
             g_state.reader_type == RFID_READER_TYPE_STR02 ? "STR-02" : "IDT88",
             tag.epc_string,
             (int)tag.rssi,
             time_str,
             prefix_match ? "YES" : "NO");

    printf("----------------------------------------\n");
    fflush(stdout);

    if (prefix_match) {
        if (g_state.tag_queue) {
            xQueueSend(g_state.tag_queue, &tag, 0);
        }

        if (MyConf.E_READER_BUZZER_ENABLE) {
            if (g_state.pending_beeps < 10) {
                g_state.pending_beeps++;
            }
        }

        http_push_enqueue(&tag);
        matrix_led_notify_tag_scanned();
    }
}

static void handle_str02_tag_frame(const uint8_t *frame, size_t frame_len)
{
    if (!frame || frame_len < 8) return;

    if (frame[1] != 0x00 || frame[2] != 0x01 || frame[3] != 0x03 ||
        frame[4] != 0x01 || frame[5] != 0x01) {
        return;
    }

    const size_t epc_len = frame[6];
    const size_t epc_start = 7;

    if (epc_len == 0 || epc_len > RFID_MAX_EPC_BYTES ||
        epc_start + epc_len > frame_len) {
        return;
    }

    rfid_tag_data_t tag = {};
    tag.frame_length = frame[0];
    tag.reader_address = frame[1];
    tag.command = frame[2];
    tag.status = frame[3];
    tag.epc_length = epc_len;
    memcpy(tag.epc, frame + epc_start, epc_len);
    bytes_to_hex(tag.epc, epc_len, tag.epc_string, sizeof(tag.epc_string));
    tag.ant = 1;
    const size_t rssi_offset = epc_start + epc_len;
    if (rssi_offset + 3U > frame_len) {
        ESP_LOGW(TAG, "STR-02 tag frame is missing the RSSI/CRC tail");
        return;
    }

    // STR-02 reports RSSI as a signed two's-complement dBm byte immediately
    // after EPC; the final two bytes are the frame CRC.
    const int8_t decoded_rssi_dbm = static_cast<int8_t>(frame[rssi_offset]);
    tag.rssi = decoded_rssi_dbm;
    tag.crc_valid = true;
    tag.tag_type = epc_len == 12 ? RFID_TAG_TYPE_EPC_96 :
                   epc_len == 16 ? RFID_TAG_TYPE_EPC_128 :
                   epc_len == 32 ? RFID_TAG_TYPE_EPC_256 :
                                    RFID_TAG_TYPE_UNKNOWN;

    process_decoded_tag(tag);
}

static void handle_dr90x_frame(const uint8_t *frame, size_t frame_len)
{
    if (!frame || frame_len < 11) return;

    // DR90X response header: B3 B0, sequence, message type, 16-bit total length.
    if (frame[0] != 0xB3 || frame[1] != 0xB0) {
        return;
    }

    const size_t declared_len = (static_cast<size_t>(frame[4]) << 8) | frame[5];
    if (declared_len != frame_len || declared_len < 11) {
        return;
    }

    // Tag report observed from the DR90X SDK:
    // B3 B0 xx 03 00 24 02 03 0C [PC(2)] [EPC(12)] ...
    if (frame[6] != 0x02 || frame[7] != 0x03) {
        return;
    }

    const size_t epc_len = frame[8];
    const size_t epc_start = 11;

    if (epc_len == 0 || epc_len > RFID_MAX_EPC_BYTES ||
        epc_start + epc_len > frame_len) {
        return;
    }

    rfid_tag_data_t tag = {};
    tag.frame_length = frame_len > 255 ? 255 : static_cast<uint8_t>(frame_len);
    tag.reader_address = 0;
    tag.command = frame[7];
    tag.status = 0;
    tag.epc_length = epc_len;
    memcpy(tag.epc, frame + epc_start, epc_len);
    bytes_to_hex(tag.epc, epc_len, tag.epc_string, sizeof(tag.epc_string));
    tag.ant = 1;
    tag.rssi = -60;
    tag.crc_valid = true;
    tag.tag_type = epc_len == 12 ? RFID_TAG_TYPE_EPC_96 :
                   epc_len == 16 ? RFID_TAG_TYPE_EPC_128 :
                   epc_len == 32 ? RFID_TAG_TYPE_EPC_256 :
                                    RFID_TAG_TYPE_UNKNOWN;

    process_decoded_tag(tag);
}

static void parse_str02_frames()
{
    while (g_state.rx_buffer_len >= 1) {
        const size_t frame_len = static_cast<size_t>(g_state.rx_buffer[0]) + 1U;
        if (frame_len < 2 || frame_len > STR02_RX_BUFFER_SIZE) {
            memmove(g_state.rx_buffer, g_state.rx_buffer + 1, g_state.rx_buffer_len - 1U);
            --g_state.rx_buffer_len;
            continue;
        }
        if (g_state.rx_buffer_len < frame_len) break;

        const uint8_t *frame = g_state.rx_buffer;
        if (frame_len == 8 && frame[1] == 0x00 && frame[2] == 0x01 && frame[3] == 0x01) {
            xSemaphoreGive(g_state.inventory_complete_sem);
        } else {
            handle_str02_tag_frame(frame, frame_len);
        }

        const size_t remaining = g_state.rx_buffer_len - frame_len;
        if (remaining) memmove(g_state.rx_buffer, g_state.rx_buffer + frame_len, remaining);
        g_state.rx_buffer_len = remaining;
    }
}

static void parse_dr90x_frames()
{
    while (g_state.rx_buffer_len >= 6) {
        if (g_state.rx_buffer[0] != 0xB3 || g_state.rx_buffer[1] != 0xB0) {
            memmove(g_state.rx_buffer, g_state.rx_buffer + 1, g_state.rx_buffer_len - 1U);
            --g_state.rx_buffer_len;
            continue;
        }

        const size_t frame_len =
            (static_cast<size_t>(g_state.rx_buffer[4]) << 8) | g_state.rx_buffer[5];

        if (frame_len < 11 || frame_len > STR02_RX_BUFFER_SIZE) {
            memmove(g_state.rx_buffer, g_state.rx_buffer + 1, g_state.rx_buffer_len - 1U);
            --g_state.rx_buffer_len;
            continue;
        }

        if (g_state.rx_buffer_len < frame_len) break;

        handle_dr90x_frame(g_state.rx_buffer, frame_len);

        const size_t remaining = g_state.rx_buffer_len - frame_len;
        if (remaining) memmove(g_state.rx_buffer, g_state.rx_buffer + frame_len, remaining);
        g_state.rx_buffer_len = remaining;
    }
}

static void parse_rx_frames()
{
    if (g_state.reader_type == RFID_READER_TYPE_DR90X) {
        parse_dr90x_frames();
    } else {
        parse_str02_frames();
    }
}

static void usb_rx_callback(uint8_t *data, size_t data_len, void *arg)
{
    (void)arg;

    if (!data || data_len == 0) {
        return;
    }

    if (data_len > STR02_RX_BUFFER_SIZE - g_state.rx_buffer_len) {
        g_state.rx_buffer_len = 0;

        if (data_len > STR02_RX_BUFFER_SIZE) {
            return;
        }
    }

    memcpy(g_state.rx_buffer + g_state.rx_buffer_len, data, data_len);
    g_state.rx_buffer_len += data_len;
    parse_rx_frames();
}

static void usb_event_callback(const cdc_acm_host_dev_event_data_t *event, void *)
{
    if (event && event->type == CDC_ACM_HOST_DEVICE_DISCONNECTED) {
        g_state.disconnected = true;
        g_state.connected = false;
        if (MyConf.E_READER_LED_ENABLE) {
            RED.off();
            RED.OnTime = 0;
            RED.OffTime = 0;
        }
        xSemaphoreGive(g_state.disconnected_sem);
    }
}

static void usb_host_library_task(void *)
{
    while (true) {
        uint32_t event_flags = 0;
        usb_host_lib_handle_events(portMAX_DELAY, &event_flags);
        if (event_flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) {
            ESP_ERROR_CHECK(usb_host_device_free_all());
        }
    }
}

static esp_err_t send_raw_locked(const uint8_t *data, size_t len)
{
    if (!g_state.vcp) return ESP_ERR_INVALID_STATE;
    return g_state.vcp->tx_blocking(const_cast<uint8_t *>(data), len);
}

static void configure_connected_reader()
{
    uint8_t frame[8];
    size_t frame_len = 0;

    if (g_state.config.default_power_dbm <= 30) {
        uint8_t power = g_state.config.default_power_dbm;
        if (build_str02_command(STR02_CMD_SET_POWER, &power, 1, frame, sizeof(frame), &frame_len) == ESP_OK) {
            if (xSemaphoreTake(g_state.tx_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
                send_raw_locked(frame, frame_len);
                xSemaphoreGive(g_state.tx_mutex);
            }
        }
    }

    uint8_t antenna = static_cast<uint8_t>(g_state.config.ant_mask & 0xFFU);
    if (antenna == 0) antenna = 1;
    if (build_str02_command(STR02_CMD_SET_ANTENNA, &antenna, 1, frame, sizeof(frame), &frame_len) == ESP_OK) {
        if (xSemaphoreTake(g_state.tx_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
            send_raw_locked(frame, frame_len);
            xSemaphoreGive(g_state.tx_mutex);
        }
    }

    uint8_t mode = g_state.work_mode;
    if (build_str02_command(STR02_CMD_SET_READ_MODE, &mode, 1, frame, sizeof(frame), &frame_len) == ESP_OK) {
        if (xSemaphoreTake(g_state.tx_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
            send_raw_locked(frame, frame_len);
            xSemaphoreGive(g_state.tx_mutex);
        }
    }

    // CRITICAL: Always permanently disable hardware auto-beep notification on raw RF carriers (Opcode 0x40 = 0x00).
    // This stops the module's internal firmware from buzzing 20 times/second whenever any tag is in RF field!
    uint8_t beep_en = 0x00;
    if (build_str02_command(STR02_CMD_SET_BEEP_NOTIF, &beep_en, 1, frame, sizeof(frame), &frame_len) == ESP_OK) {
        if (xSemaphoreTake(g_state.tx_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
            send_raw_locked(frame, frame_len);
            xSemaphoreGive(g_state.tx_mutex);
        }
    }

    // Force buzzer OFF immediately on connect to kill any latch from prior reboot
    uint8_t off_params[3] = {0, 0, 0};
    if (build_str02_command(STR02_CMD_BUZZER, off_params, sizeof(off_params), frame, sizeof(frame), &frame_len) == ESP_OK) {
        if (xSemaphoreTake(g_state.tx_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
            send_raw_locked(frame, frame_len);
            xSemaphoreGive(g_state.tx_mutex);
        }
    }

    vTaskDelay(pdMS_TO_TICKS(100));
    g_state.rx_buffer_len = 0;
    while (xSemaphoreTake(g_state.inventory_complete_sem, 0) == pdTRUE) {}
}

static void reader_usb_task(void *)
{
    while (g_state.running) {
        cdc_acm_host_device_config_t dev_config = {};
        dev_config.connection_timeout_ms = 1000;
        dev_config.out_buffer_size = 512;
        dev_config.event_cb = usb_event_callback;
        dev_config.data_cb = usb_rx_callback;
        dev_config.user_arg = nullptr;

        std::unique_ptr<CdcAcmDevice> vcp;

        if (g_state.reader_type == RFID_READER_TYPE_DR90X) {
            ESP_LOGI(TAG, "Opening DR90X VID=0x%04X PID=0x%04X...",
                     DR90X_VID, DR90X_PID);

            vcp = std::make_unique<CdcAcmDevice>();
            esp_err_t open_err = vcp->open(
                DR90X_VID,
                DR90X_PID,
                DR90X_USB_INTERFACE,
                &dev_config
            );

            if (open_err != ESP_OK) {
                ESP_LOGW(TAG, "DR90X open failed: %s", esp_err_to_name(open_err));
                vcp.reset();
                vTaskDelay(pdMS_TO_TICKS(250));
                continue;
            }
        } else {
            static int64_t last_str02_open_log_us = 0;
            const int64_t now_us = esp_timer_get_time();

            // Avoid repeating the USB-open status on every retry.
            if (last_str02_open_log_us == 0 ||
                now_us - last_str02_open_log_us >= 60000000LL) {
                ESP_LOGI(TAG, "Opening STR-02 USB VCP (retry status)...");
                last_str02_open_log_us = now_us;
            }
            vcp.reset(VCP::open(&dev_config));
        }

        if (!vcp) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        cdc_acm_line_coding_t line_coding = {};
        line_coding.dwDTERate = g_state.reader_type == RFID_READER_TYPE_DR90X
                              ? DR90X_BAUDRATE : STR02_BAUDRATE;
        line_coding.bCharFormat = g_state.reader_type == RFID_READER_TYPE_DR90X
                                ? DR90X_STOP_BITS : STR02_STOP_BITS;
        line_coding.bParityType = g_state.reader_type == RFID_READER_TYPE_DR90X
                                ? DR90X_PARITY : STR02_PARITY;
        line_coding.bDataBits = g_state.reader_type == RFID_READER_TYPE_DR90X
                              ? DR90X_DATA_BITS : STR02_DATA_BITS;

        if (vcp->line_coding_set(&line_coding) != ESP_OK ||
            vcp->set_control_line_state(true, true) != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(250));
            continue;
        }

        g_state.disconnected = false;
        if (xSemaphoreTake(g_state.tx_mutex, portMAX_DELAY) == pdTRUE) {
            g_state.vcp = vcp.get();
            xSemaphoreGive(g_state.tx_mutex);
        }

        const bool is_dr90x = g_state.reader_type == RFID_READER_TYPE_DR90X;

        ESP_LOGI(TAG, "%s USB connected",
                 is_dr90x ? "DR90X" : "STR-02");

        g_state.connected = true;

        if (MyConf.E_READER_LED_ENABLE) {
            RED.on();
            RED.OnTime = 0;
            RED.OffTime = 0;
        } else {
            RED.off();
            RED.OnTime = 0;
            RED.OffTime = 0;
        }

        if (!is_dr90x) {
            configure_connected_reader();
        } else {
            g_state.rx_buffer_len = 0;

            esp_err_t inv_tx_err = ESP_ERR_TIMEOUT;
            if (xSemaphoreTake(g_state.tx_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
                inv_tx_err = send_raw_locked(
                    DR90X_INVENTORY_CMD, sizeof(DR90X_INVENTORY_CMD));
                xSemaphoreGive(g_state.tx_mutex);
            }

            ESP_LOGI(TAG, "DR90X inventory TX: len=%u result=%s (0x%x)",
                     (unsigned)sizeof(DR90X_INVENTORY_CMD),
                     esp_err_to_name(inv_tx_err), (unsigned)inv_tx_err);
            ESP_LOGI(TAG, "DR90X inventory started; waiting for tags...");
        }

        int64_t last_dr90x_inventory_tx_us = esp_timer_get_time();
        while (g_state.running && !g_state.disconnected) {
            if (!is_dr90x) {
                // Process pending STR-02 beeps in task context.
                if (g_state.pending_beeps > 0) {
                    uint8_t beeps = g_state.pending_beeps;
                    g_state.pending_beeps = 0;
                    if (MyConf.E_READER_BUZZER_ENABLE) {
                        if (beeps > 4) beeps = 4;
                        uint8_t params[3] = {2, 2, beeps};
                        uint8_t beep_frame[10];
                        size_t beep_frame_len = 0;
                        if (build_str02_command(STR02_CMD_BUZZER, params, sizeof(params),
                                                beep_frame, sizeof(beep_frame), &beep_frame_len) == ESP_OK) {
                            if (xSemaphoreTake(g_state.tx_mutex, pdMS_TO_TICKS(200)) == pdTRUE) {
                                send_raw_locked(beep_frame, beep_frame_len);
                                xSemaphoreGive(g_state.tx_mutex);
                            }
                        }
                    }
                }

                while (xSemaphoreTake(g_state.inventory_complete_sem, 0) == pdTRUE) {}
                g_state.rx_buffer_len = 0;

                if (g_state.work_mode == 0) {
                    if (xSemaphoreTake(g_state.tx_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
                        send_raw_locked(STR02_INVENTORY_CMD, sizeof(STR02_INVENTORY_CMD));
                        xSemaphoreGive(g_state.tx_mutex);
                    }

                    xSemaphoreTake(g_state.inventory_complete_sem,
                                   pdMS_TO_TICKS(STR02_INVENTORY_TIMEOUT_MS));
                } else {
                    vTaskDelay(pdMS_TO_TICKS(20));
                }

                vTaskDelay(pdMS_TO_TICKS(STR02_INTER_SCAN_DELAY_MS));
            } else {
                // Re-arm inventory once per minute rather than sending
                // a new start command every second.
                const int64_t now_us = esp_timer_get_time();

                const uint32_t now_sec =
                    static_cast<uint32_t>(now_us / 1000000LL);
                const uint32_t last_tag_sec =
                    g_last_dr90x_accepted_tag_sec;
                const uint32_t elapsed_sec =
                    static_cast<uint32_t>(now_sec - last_tag_sec);
                const uint32_t cooldown_ms = duplicate_interval_get_ms_internal();
                const bool cooldown_elapsed =
                    last_tag_sec == 0U ||
                    static_cast<uint64_t>(elapsed_sec) * 1000ULL >=
                        cooldown_ms;

                if (now_us - last_dr90x_inventory_tx_us >=
                        static_cast<int64_t>(DR90X_INVENTORY_INTERVAL_MS) * 1000LL
                    && cooldown_elapsed) {

                    esp_err_t stop_err = ESP_ERR_TIMEOUT;
                    if (xSemaphoreTake(g_state.tx_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
                        stop_err = send_raw_locked(
                            DR90X_STOP_INVENTORY_CMD,
                            sizeof(DR90X_STOP_INVENTORY_CMD));
                        xSemaphoreGive(g_state.tx_mutex);
                    }

                    vTaskDelay(pdMS_TO_TICKS(150));

                    esp_err_t start_err = ESP_ERR_TIMEOUT;
                    if (xSemaphoreTake(g_state.tx_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
                        start_err = send_raw_locked(
                            DR90X_INVENTORY_CMD,
                            sizeof(DR90X_INVENTORY_CMD));
                        xSemaphoreGive(g_state.tx_mutex);
                    }

                    last_dr90x_inventory_tx_us = esp_timer_get_time();
                }

                vTaskDelay(pdMS_TO_TICKS(100));
            }
        }

        if (xSemaphoreTake(g_state.tx_mutex, portMAX_DELAY) == pdTRUE) {
            g_state.vcp = nullptr;
            xSemaphoreGive(g_state.tx_mutex);
        }

        g_state.rx_buffer_len = 0;
        g_state.connected = false;
        if (MyConf.E_READER_LED_ENABLE) {
            RED.off();
            RED.OnTime = 0;
            RED.OffTime = 0;
        }

        while (xSemaphoreTake(g_state.inventory_complete_sem, 0) == pdTRUE) {}
        vTaskDelay(pdMS_TO_TICKS(250));
    }

    g_state.reader_task = nullptr;
    vTaskDelete(nullptr);
}

bool rfid_reader_is_connected(void)
{
    return g_state.connected;
}

rfid_reader_config_t rfid_reader_get_default_config(void)
{
    rfid_reader_config_t cfg = {};
    cfg.uart_port = UART_NUM_2;
    cfg.tx_gpio = 17;
    cfg.rx_gpio = 16;
    cfg.rs485_direction_gpio = 4;
    cfg.baud_rate = STR02_BAUDRATE;
    cfg.uart_rx_buffer_size = 1024;
    cfg.uart_tx_buffer_size = 1024;
    cfg.uart_read_timeout_ticks = pdMS_TO_TICKS(50);
    cfg.uart_write_timeout_ticks = pdMS_TO_TICKS(100);
    cfg.default_power_dbm = STR02_DEFAULT_POWER_DBM;
    cfg.ant_mask = 0x0001;
    cfg.q_value = 4;
    cfg.session = 0;
    cfg.enable_crc_validation = false;
    cfg.enable_duplicate_filter = true;
    cfg.duplicate_timeout_ms = 60000;
    cfg.tag_queue_length = 64;
    return cfg;
}

esp_err_t rfid_reader_init(const rfid_reader_config_t *config)
{
    if (!config || g_state.initialized) return ESP_ERR_INVALID_ARG;

    g_state.config = *config;
    uint32_t default_duplicate_seconds = config->duplicate_timeout_ms / 1000U;
    if ((config->duplicate_timeout_ms % 1000U) != 0U ||
        default_duplicate_seconds > DUPLICATE_INTERVAL_MAX_SECONDS) {
        default_duplicate_seconds = DUPLICATE_INTERVAL_DEFAULT_SECONDS;
    }
    const uint32_t duplicate_seconds = duplicate_interval_load_seconds(default_duplicate_seconds);
    portENTER_CRITICAL(&s_duplicate_interval_mux);
    s_duplicate_interval_seconds = duplicate_seconds;
    portEXIT_CRITICAL(&s_duplicate_interval_mux);
    g_state.config.duplicate_timeout_ms = duplicate_seconds * 1000U;

    g_state.reader_type = (MyConf.E_READER_TYPE <= RFID_READER_TYPE_IDT88)
                         ? static_cast<rfid_reader_model_t>(MyConf.E_READER_TYPE)
                         : RFID_READER_TYPE_STR02;
    g_state.tx_mutex = xSemaphoreCreateMutex();
    g_state.disconnected_sem = xSemaphoreCreateBinary();
    g_state.inventory_complete_sem = xSemaphoreCreateBinary();
    g_state.tag_queue = xQueueCreate(g_state.config.tag_queue_length, sizeof(rfid_tag_data_t));
    if (!g_state.tx_mutex || !g_state.disconnected_sem || !g_state.inventory_complete_sem || !g_state.tag_queue) {
        return ESP_ERR_NO_MEM;
    }

    usb_host_config_t host_config = {};
    host_config.skip_phy_setup = false;
    host_config.intr_flags = ESP_INTR_FLAG_LEVEL1;
    ESP_ERROR_CHECK(usb_host_install(&host_config));

    BaseType_t usb_task_created = xTaskCreate(usb_host_library_task, "usb_lib", 4096, nullptr, 10, &g_state.usb_lib_task_handle);
    if (usb_task_created != pdPASS) return ESP_ERR_NO_MEM;

    ESP_ERROR_CHECK(cdc_acm_host_install(nullptr));
    VCP::register_driver<CP210x>();

    if (!g_recent_tags_mutex) {
        g_recent_tags_mutex = xSemaphoreCreateMutex();
    }
    memset(g_unique_session_tags, 0, sizeof(g_unique_session_tags));
    g_unique_count = 0;
    memset(g_recent_tags, 0, sizeof(g_recent_tags));
    g_recent_tags_count = 0;
    g_state.pending_beeps = 0;

    memset(g_state.cooldown, 0, sizeof(g_state.cooldown));
    g_state.initialized = true;
    return ESP_OK;
}

esp_err_t rfid_reader_start(void)
{
    if (!g_state.initialized) return ESP_ERR_INVALID_STATE;
    if (g_state.running) return ESP_OK;

    g_state.running = true;
    if (xTaskCreate(reader_usb_task, "rfid_usb_task", 6144, nullptr, 6, &g_state.reader_task) != pdPASS) {
        g_state.running = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t rfid_reader_stop(void)
{
    g_state.running = false;
    int guard = 100;
    while (g_state.reader_task && guard-- > 0) vTaskDelay(pdMS_TO_TICKS(10));
    return ESP_OK;
}

esp_err_t rfid_reader_set_reader_type(uint8_t reader_type)
{
    // Reader type is persisted and applied on the next reboot.
    // Never stop/restart the USB host task from the web configuration path.
    if (reader_type > RFID_READER_TYPE_DR90X) {
        return ESP_ERR_INVALID_ARG;
    }

    MyConf.E_READER_TYPE = reader_type;

    ESP_LOGI(TAG,
             "Reader type stored as %u; USB reader will change after reboot",
             reader_type);

    return ESP_OK;
}

rfid_reader_model_t rfid_reader_get_reader_type(void)
{
    return g_state.reader_type;
}

esp_err_t rfid_reader_send_command(const uint8_t *command, size_t command_length)
{
    if (!command || command_length == 0) return ESP_ERR_INVALID_ARG;
    if (!g_state.initialized) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(g_state.tx_mutex, pdMS_TO_TICKS(500)) != pdTRUE) return ESP_ERR_TIMEOUT;
    esp_err_t err = send_raw_locked(command, command_length);
    xSemaphoreGive(g_state.tx_mutex);
    return err;
}

esp_err_t rfid_reader_send_inventory_command(void)
{
    if (g_state.reader_type == RFID_READER_TYPE_DR90X) {
        return rfid_reader_send_command(DR90X_INVENTORY_CMD, sizeof(DR90X_INVENTORY_CMD));
    }
    return rfid_reader_send_command(STR02_INVENTORY_CMD, sizeof(STR02_INVENTORY_CMD));
}

esp_err_t rfid_reader_set_power(uint8_t power_dbm)
{
    if (power_dbm > 30) return ESP_ERR_INVALID_ARG;
    if (g_state.reader_type == RFID_READER_TYPE_DR90X) {
        g_state.config.default_power_dbm = power_dbm;
        return ESP_OK;
    }
    g_state.config.default_power_dbm = power_dbm;

    uint8_t frame[6];
    size_t frame_len = 0;
    esp_err_t err = build_str02_command(STR02_CMD_SET_POWER, &power_dbm, 1, frame, sizeof(frame), &frame_len);
    if (err != ESP_OK) return err;

    esp_err_t send_err = rfid_reader_send_command(frame, frame_len);
    return send_err == ESP_ERR_INVALID_STATE ? ESP_OK : send_err;
}

esp_err_t rfid_reader_set_antenna(uint16_t ant_mask)
{
    if (ant_mask == 0 || (ant_mask & 0xFF00U)) return ESP_ERR_INVALID_ARG;
    if (g_state.reader_type == RFID_READER_TYPE_DR90X) {
        g_state.config.ant_mask = ant_mask;
        return ESP_OK;
    }
    g_state.config.ant_mask = ant_mask;
    uint8_t antenna = static_cast<uint8_t>(ant_mask & 0xFFU);

    uint8_t frame[6];
    size_t frame_len = 0;
    esp_err_t err = build_str02_command(STR02_CMD_SET_ANTENNA, &antenna, 1, frame, sizeof(frame), &frame_len);
    if (err != ESP_OK) return err;
    esp_err_t send_err = rfid_reader_send_command(frame, frame_len);
    return send_err == ESP_ERR_INVALID_STATE ? ESP_OK : send_err;
}

esp_err_t rfid_reader_set_work_mode(uint8_t work_mode)
{
    if (work_mode > 1) return ESP_ERR_INVALID_ARG;
    if (g_state.reader_type == RFID_READER_TYPE_DR90X) {
        g_state.work_mode = work_mode;
        return ESP_OK;
    }
    g_state.work_mode = work_mode;
    uint8_t frame[6];
    size_t frame_len = 0;
    esp_err_t err = build_str02_command(STR02_CMD_SET_READ_MODE, &work_mode, 1, frame, sizeof(frame), &frame_len);
    if (err != ESP_OK) return err;
    esp_err_t send_err = rfid_reader_send_command(frame, frame_len);
    return send_err == ESP_ERR_INVALID_STATE ? ESP_OK : send_err;
}

esp_err_t rfid_reader_set_buzzer_enable(uint8_t enable)
{
    if (g_state.reader_type == RFID_READER_TYPE_DR90X) {
        (void)enable;
        return ESP_OK;
    }
    // Always keep opcode 0x40 at 0x00 so autonomous scan-beep never turns on
    uint8_t beep_en = 0x00;
    uint8_t frame[6];
    size_t frame_len = 0;
    esp_err_t err = build_str02_command(STR02_CMD_SET_BEEP_NOTIF, &beep_en, 1, frame, sizeof(frame), &frame_len);
    if (err != ESP_OK) return err;

    esp_err_t send_err = rfid_reader_send_command(frame, frame_len);

    if (!enable) {
        g_state.pending_beeps = 0;
        uint8_t off_params[3] = {0, 0, 0};
        uint8_t off_frame[10];
        size_t off_frame_len = 0;
        if (build_str02_command(STR02_CMD_BUZZER, off_params, sizeof(off_params), off_frame, sizeof(off_frame), &off_frame_len) == ESP_OK) {
            rfid_reader_send_command(off_frame, off_frame_len);
        }
    }

    return send_err == ESP_ERR_INVALID_STATE ? ESP_OK : send_err;
}

esp_err_t rfid_reader_beep(uint8_t active_time_50ms, uint8_t silent_time_50ms, uint8_t times)
{
    if (!g_state.initialized || !g_state.connected) return ESP_ERR_INVALID_STATE;
    if (!MyConf.E_READER_BUZZER_ENABLE) return ESP_OK; // Completely silent if disabled
    if (active_time_50ms == 0 && times > 0) active_time_50ms = 2;
    if (silent_time_50ms == 0 && times > 1) silent_time_50ms = 2;

    uint8_t params[3] = {active_time_50ms, silent_time_50ms, times};
    uint8_t frame[10];
    size_t frame_len = 0;
    esp_err_t err = build_str02_command(STR02_CMD_BUZZER, params, sizeof(params), frame, sizeof(frame), &frame_len);
    if (err != ESP_OK) return err;

    return rfid_reader_send_command(frame, frame_len);
}

bool rfid_reader_get_tag(rfid_tag_data_t *tag, TickType_t timeout_ticks)
{
    if (!tag || !g_state.tag_queue) return false;
    return xQueueReceive(g_state.tag_queue, tag, timeout_ticks) == pdTRUE;
}

esp_err_t rfid_reader_decode_packet(const uint8_t *packet, size_t packet_length, rfid_tag_data_t *decoded_tag)
{
    if (!packet || !decoded_tag || packet_length < 8) return ESP_ERR_INVALID_ARG;
    if (static_cast<size_t>(packet[0]) + 1U != packet_length) return ESP_ERR_INVALID_SIZE;
    if (packet[1] != 0x00 || packet[2] != 0x01 || packet[3] != 0x03 || packet[4] != 0x01 || packet[5] != 0x01) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    size_t epc_len = packet[6];
    if (epc_len == 0 || epc_len > RFID_MAX_EPC_BYTES || 7U + epc_len + 3U > packet_length) return ESP_ERR_INVALID_SIZE;

    memset(decoded_tag, 0, sizeof(*decoded_tag));
    decoded_tag->frame_length = packet[0];
    decoded_tag->reader_address = packet[1];
    decoded_tag->command = packet[2];
    decoded_tag->status = packet[3];
    decoded_tag->ant = 1;
    decoded_tag->rssi = static_cast<int8_t>(packet[7U + epc_len]);
    decoded_tag->epc_length = epc_len;
    memcpy(decoded_tag->epc, packet + 7, epc_len);
    bytes_to_hex(decoded_tag->epc, epc_len, decoded_tag->epc_string, sizeof(decoded_tag->epc_string));
    decoded_tag->crc_valid = true;
    decoded_tag->tag_type = epc_len == 12 ? RFID_TAG_TYPE_EPC_96 :
                             epc_len == 16 ? RFID_TAG_TYPE_EPC_128 :
                             epc_len == 32 ? RFID_TAG_TYPE_EPC_256 : RFID_TAG_TYPE_UNKNOWN;
    return ESP_OK;
}

esp_err_t rfid_reader_process(void)
{
    parse_rx_frames();
    return ESP_OK;
}

esp_err_t rfid_reader_hex_string_to_bytes(const char *hex_string, uint8_t *output, size_t output_capacity, size_t *output_length)
{
    if (!hex_string || !output || !output_length) return ESP_ERR_INVALID_ARG;
    size_t chars = 0;
    for (const char *p = hex_string; *p; ++p) {
        if (!isspace(static_cast<unsigned char>(*p))) ++chars;
    }
    if (chars == 0 || (chars & 1U)) return ESP_ERR_INVALID_ARG;
    size_t out_len = chars / 2U;
    if (out_len > output_capacity) return ESP_ERR_INVALID_SIZE;

    size_t w = 0;
    int high = -1;
    for (const char *p = hex_string; *p; ++p) {
        if (isspace(static_cast<unsigned char>(*p))) continue;
        char c = *p;
        int v = (c >= '0' && c <= '9') ? c - '0' :
                (c >= 'a' && c <= 'f') ? c - 'a' + 10 :
                (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (v < 0) return ESP_ERR_INVALID_ARG;
        if (high < 0) high = v << 4;
        else { output[w++] = static_cast<uint8_t>(high | v); high = -1; }
    }
    *output_length = w;
    return ESP_OK;
}

const char *rfid_reader_tag_type_to_string(rfid_tag_type_t tag_type)
{
    switch (tag_type) {
        case RFID_TAG_TYPE_EPC_96: return "96-bit EPC";
        case RFID_TAG_TYPE_EPC_128: return "128-bit EPC";
        case RFID_TAG_TYPE_EPC_256: return "256-bit EPC";
        default: return "Unknown EPC";
    }
}

rfid_telemetry_t rfid_reader_get_telemetry(void)
{
    return g_telemetry;
}


uint32_t rfid_reader_get_duplicate_interval_seconds(void)
{
    return duplicate_interval_get_seconds_internal();
}

esp_err_t rfid_reader_set_duplicate_interval_seconds(uint32_t seconds)
{
    if (seconds > DUPLICATE_INTERVAL_MAX_SECONDS) return ESP_ERR_INVALID_ARG;

    esp_err_t err = duplicate_interval_nvs_init();
    if (err != ESP_OK) return err;

    nvs_handle_t handle;
    err = nvs_open(DUPLICATE_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;

    err = nvs_set_u32(handle, DUPLICATE_NVS_KEY, seconds);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not save duplicate interval: %s", esp_err_to_name(err));
        return err;
    }

    // Apply immediately after the durable NVS commit.
    portENTER_CRITICAL(&s_duplicate_interval_mux);
    s_duplicate_interval_seconds = seconds;
    portEXIT_CRITICAL(&s_duplicate_interval_mux);
    g_state.config.duplicate_timeout_ms = seconds * 1000U;
    ESP_LOGI(TAG, "Duplicate EPC interval set to %u seconds", (unsigned)seconds);
    return ESP_OK;
}
