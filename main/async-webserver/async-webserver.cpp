#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include <time.h>
#include <string.h>
#include "freertos/queue.h"
#include <SPIFFS.h>
#include <stdio.h>
#include <errno.h>
#include <memory>
#include "async-webserver/async-webserver.h"
#include "rfid_reader/rfid_reader.h"
#include "ESPAsyncWebServer.h"
#include "chip-info/chip-info.h"
#include "network-config/network-config.h"
#include "eeprom-conf/eeprom-conf.h"
#include "esp_log.h"
#include "esp_system.h"
#include "led-config/led-config.h"
#include "SPIFFS.h"
#include "ver-mgmt/ver-mgmt.h"
#include "ESPmDNS.h"
// #include "mqtt-config/mqtt-config.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "http-config/http-config.h"
#include "wifi-config/wifi-config.h"

static const char *TAG = "WEBSERVER";

class SharedSpiffsIoGuard
{
public:
  explicit SharedSpiffsIoGuard(uint32_t timeout_ms = 1000)
      : acquired_(http_push_spiffs_lock(timeout_ms)) {}
  ~SharedSpiffsIoGuard() { if (acquired_) http_push_spiffs_unlock(); }
  bool acquired() const { return acquired_; }
  SharedSpiffsIoGuard(const SharedSpiffsIoGuard &) = delete;
  SharedSpiffsIoGuard &operator=(const SharedSpiffsIoGuard &) = delete;
private:
  bool acquired_;
};

static constexpr size_t PERSISTENT_LOG_MAX_FILE_BYTES = 256U * 1024U;
static uint32_t last_persist_log_open_error_ms = 0;
static uint32_t last_persist_log_rotate_ms = 0;


AsyncWebServer Asy_server(80);
AsyncWebServer Asy_server_8080(8080);

#ifdef ENABLE_REMOTE_LOG
char log_buffer[LOG_BUFFER_SIZE];
int log_index = 0;
static QueueHandle_t persistent_log_queue = nullptr;
static volatile uint32_t persistent_log_dropped = 0;
static void enqueue_persistent_log(const char *line);
#endif

const char *http_username = "Iam";
const char *http_password = "Iam_123";
const char *register_username = "mqtt-set";
const char *register_password = "mqtt-set123#@!";

byte C_SaveConfigHTTP = 0;
byte F_ResetDevice = 0;

bool F_irReceiverCommand = false;

String iniPath = "/commands.ini";
// char logBuffer[LOG_BUFFER_SIZE];
size_t ESP_LOGIndex = 0;

#ifdef ENABLE_REMOTE_LOG
void check_and_clear_log_buffer()
{
  if (log_index >= LOG_CLEAR_THRESHOLD)
  {
    memset(log_buffer, 0, LOG_BUFFER_SIZE);
    log_index = 0;
  }
}

void strip_ansi_escape_codes(char *dest, const char *src)
{
  while (*src)
  {
    if (*src == '\033')
    {
      while (*src && *src != 'm')
      {
        src++;
      }
      src++;
    }
    else
    {
      *dest++ = *src++;
    }
  }
  *dest = '\0';
}

int log_handler(const char *format, va_list args)
{
  char temp_buffer[256];
  va_list args_copy;
  va_copy(args_copy, args);

  int len = vsnprintf(temp_buffer, sizeof(temp_buffer), format, args);

  if (len > 0)
  {
    check_and_clear_log_buffer();

    if (log_index + len >= LOG_BUFFER_SIZE)
    {
      len = LOG_BUFFER_SIZE - log_index - 1;
    }

    strip_ansi_escape_codes(log_buffer + log_index, temp_buffer);
    log_index += strlen(log_buffer + log_index);
    log_buffer[log_index] = '\0';
    enqueue_persistent_log(temp_buffer);
  }

  vprintf(format, args_copy);
  va_end(args_copy);

  return len;
}

struct WifiConnectTaskArgs {
    char ssid[64];
    char pass[128];
    int dhcp;
};

static volatile bool wifi_connect_task_pending = false;

static void wifi_connect_worker(void *parameter)
{
    WifiConnectTaskArgs *args =
        static_cast<WifiConnectTaskArgs *>(parameter);

    if (args != nullptr) {
        wifi_obj.force_connect(args->ssid, args->pass, args->dhcp);
        free(args);
    }

    wifi_connect_task_pending = false;
    vTaskDelete(nullptr);
}

static bool schedule_wifi_connect_task(
    const char *ssid, const char *pass, int dhcp)
{
    if (ssid == nullptr || ssid[0] == '\0') return false;
    if (wifi_connect_task_pending) return false;

    WifiConnectTaskArgs *args =
        static_cast<WifiConnectTaskArgs *>(malloc(sizeof(WifiConnectTaskArgs)));
    if (args == nullptr) return false;

    memset(args, 0, sizeof(*args));
    strlcpy(args->ssid, ssid, sizeof(args->ssid));
    strlcpy(args->pass, pass ? pass : "", sizeof(args->pass));
    args->dhcp = dhcp;

    wifi_connect_task_pending = true;
    BaseType_t result = xTaskCreate(
        wifi_connect_worker, "wifi_connect", 4096, args, 3, nullptr);

    if (result != pdPASS) {
        wifi_connect_task_pending = false;
        free(args);
        return false;
    }
    return true;
}

void init_custom_logging()
{
  // Set India Standard Time before the persistent logger starts.
  setenv("TZ", "IST-5:30", 1);
  tzset();
  service_persistent_logs();
  esp_log_set_vprintf(log_handler);
  ESP_LOGI(TAG, "Initialising Custom Logging");
}

void web_log_print(const char *format, ...)
{
  char temp_buffer[256];
  va_list args;

  va_start(args, format);
  int len = vsnprintf(temp_buffer, sizeof(temp_buffer), format, args);
  va_end(args);

  if (len > 0)
  {
    check_and_clear_log_buffer();

    if (log_index + len >= LOG_BUFFER_SIZE)
    {
      len = LOG_BUFFER_SIZE - log_index - 1;
    }

    strip_ansi_escape_codes(log_buffer + log_index, temp_buffer);
    log_index += strlen(log_buffer + log_index);
    log_buffer[log_index] = '\0';
    enqueue_persistent_log(temp_buffer);
  }

  va_list args_print;
  va_start(args_print, format);
  vprintf(format, args_print);
  va_end(args_print);
}

void clear_log_buffer()
{
  memset(log_buffer, 0, LOG_BUFFER_SIZE);
  log_index = 0;
}


// Persistent rolling log archive. This task is deliberately separate from loop().
#define PERSISTENT_LOG_ENTRY_SIZE 256
#define PERSISTENT_LOG_QUEUE_DEPTH 24
#define PERSISTENT_LOG_BATCH_SIZE 768

static bool get_valid_log_time(struct tm *out_tm)
{
  time_t now = time(nullptr);
  // Treat pre-2024 system time as unsynchronized rather than generating false dates.
  if (now < (time_t)1704067200) return false;
  return localtime_r(&now, out_tm) != nullptr && out_tm->tm_year >= (2024 - 1900);
}

static void make_daily_log_path(const struct tm *ti, char *path, size_t path_size)
{
  snprintf(path, path_size, "/rfidlog_%04d%02d%02d.log",
           ti->tm_year + 1900, ti->tm_mon + 1, ti->tm_mday);
}

static bool is_daily_log_filename(const String &path)
{
  if (path.length() != 21 || !path.startsWith("/rfidlog_") || !path.endsWith(".log")) return false;
  for (int i = 9; i < 17; ++i)
  {
    char c = path.charAt(i);
    if (c < '0' || c > '9') return false;
  }
  return true;
}


/* PERSIST_LOG: bounded lock housekeeping enabled */
static constexpr size_t PERSISTENT_LOG_FREE_RESERVE_BYTES = 4U * 1024U * 1024U;
static uint32_t persistent_log_low_space_notice_ms = 0;
static bool persistent_log_archive_disabled = false; // diagnostic archive only; queue has priority

// Diagnostic logs are expendable; queue.bin and queue_ptr.bin are never candidates.
static bool remove_oldest_daily_log_except(const char *protected_path,
                                           const char *second_protected_path = nullptr)
{
  File root = SPIFFS.open("/");
  if (!root || !root.isDirectory())
  {
    if (root) root.close();
    return false;
  }

  String oldest_path;
  File entry = root.openNextFile();
  while (entry)
  {
    String name = entry.name();
    entry.close();
    if (!name.startsWith("/")) name = String("/") + name;
    if (name != String(protected_path) &&
        (second_protected_path == nullptr || name != String(second_protected_path)) &&
        is_daily_log_filename(name))
    {
      // YYYYMMDD filenames sort chronologically.
      if (oldest_path.isEmpty() || name.compareTo(oldest_path) < 0) oldest_path = name;
    }
    entry = root.openNextFile();
  }
  root.close();

  if (oldest_path.isEmpty()) return false;
  if (!SPIFFS.remove(oldest_path)) return false;
  printf("PERSIST_LOG: Removed oldest diagnostic log %s to protect RFID queue storage\n",
         oldest_path.c_str());
  return true;
}


static bool make_persistent_log_space(const char *path, size_t incoming_bytes,
                                      const char *second_protected_path = nullptr)
{
  // Diagnostic logs are expendable. Never modify or remove RFID queue files.
  if (SPIFFS.exists(path))
  {
    File current = SPIFFS.open(path, FILE_READ);
    if (current)
    {
      size_t current_size = current.size();
      current.close();

      if (current_size + incoming_bytes > PERSISTENT_LOG_MAX_FILE_BYTES)
      {
        if (SPIFFS.remove(path))
        {
          printf("PERSIST_LOG: Rotated oversized diagnostic log %s; yielding SPIFFS lock\n",
                 path);
        }
        return false;
      }
    }
  }

  size_t total = SPIFFS.totalBytes();
  size_t used = SPIFFS.usedBytes();
  size_t free_bytes = total > used ? total - used : 0;
  const size_t desired_free = incoming_bytes + PERSISTENT_LOG_FREE_RESERVE_BYTES;

  if (free_bytes >= desired_free) return true;

  // Remove at most ONE old daily log in this lock acquisition.
  // Return immediately so the RFID queue can acquire the mutex.
  if (remove_oldest_daily_log_except(path, second_protected_path))
    return false;

  const char *unsynced = "/rfidlog_unsynced.log";

  // If no old daily log remains, discard only one diagnostic log at a time.
  if (SPIFFS.exists(path) && SPIFFS.remove(path))
  {
    printf("PERSIST_LOG: Removed current diagnostic log to protect RFID queue; yielding lock\n");
    return false;
  }

  if (strcmp(path, unsynced) != 0 &&
      (second_protected_path == nullptr ||
       strcmp(second_protected_path, unsynced) != 0) &&
      SPIFFS.exists(unsynced) &&
      SPIFFS.remove(unsynced))
  {
    printf("PERSIST_LOG: Removed unsynchronized diagnostic log; yielding lock\n");
    return false;
  }

  total = SPIFFS.totalBytes();
  used = SPIFFS.usedBytes();
  free_bytes = total > used ? total - used : 0;

  // Permit an append only when there is enough room for the incoming batch.
  if (free_bytes >= incoming_bytes) return true;

  uint32_t now_ms = millis();
  if (now_ms - persistent_log_low_space_notice_ms >= 5000U)
  {
    persistent_log_low_space_notice_ms = now_ms;
    printf("PERSIST_LOG: Low SPIFFS space (free=%u); retaining diagnostic batch and protecting RFID queue\n",
           (unsigned)free_bytes);
  }

  return false;
}


static bool flush_persistent_log_batch(char *batch, size_t &batch_len, const char *path)
{
  if (batch_len == 0) return true;
  SharedSpiffsIoGuard fs_guard(1500);
  if (!fs_guard.acquired()) return false;
  if (persistent_log_archive_disabled) { batch_len = 0; batch[0] = '\0'; return true; }

  // Reserve space for diagnostics without intentionally deleting RFID queue files.
  if (!make_persistent_log_space(path, batch_len)) return false;

  // A clock outage routes all logs to one unsynchronized file. Bound every log
  // file so diagnostics cannot consume the space reserved for RFID queue.bin.
  if (SPIFFS.exists(path))
  {
    File current = SPIFFS.open(path, FILE_READ);
    if (current)
    {
      size_t old_size = current.size();
      current.close();
      if (old_size + batch_len > PERSISTENT_LOG_MAX_FILE_BYTES)
      {
        if (!SPIFFS.remove(path))
        {
          uint32_t now_ms = millis();
          if (now_ms - last_persist_log_open_error_ms >= 5000U)
          {
            last_persist_log_open_error_ms = now_ms;
            printf("PERSIST_LOG: Cannot rotate oversized %s; RFID queue storage has priority\n", path);
          }
          return false;
        }
        uint32_t now_ms = millis();
        if (now_ms - last_persist_log_rotate_ms >= 60000U)
        {
          last_persist_log_rotate_ms = now_ms;
          printf("PERSIST_LOG: Rotated %s at %u-byte limit to reserve flash for RFID queue\n",
                 path, (unsigned)PERSISTENT_LOG_MAX_FILE_BYTES);
        }
      }
    }
    else
    {
      // If a log file cannot even be read (for example, after SPIFFS fills),
      // discard only that log file so queue.bin and its metadata get priority.
      if (!SPIFFS.remove(path)) return false;
    }
  }

  // Reclaim space from diagnostic logs only before each append. All of this
  // runs under SharedSpiffsIoGuard, so queue.bin / queue metadata are serialized.
  const size_t needed_free = batch_len + 256U * 1024U;
  for (unsigned attempt = 0; attempt < 32; ++attempt)
  {
    const size_t total_now = SPIFFS.totalBytes();
    const size_t used_now = SPIFFS.usedBytes();
    const size_t free_now = total_now > used_now ? total_now - used_now : 0;
    if (free_now >= needed_free) break;

    String oldest_path;
    File root = SPIFFS.open("/");
    if (root && root.isDirectory())
    {
      File entry = root.openNextFile();
      while (entry)
      {
        String name = entry.name();
        entry.close();
        if (!name.startsWith("/")) name = String("/") + name;
        if (name != String(path) && is_daily_log_filename(name) &&
            (oldest_path.isEmpty() || name.compareTo(oldest_path) < 0))
          oldest_path = name;
        entry = root.openNextFile();
      }
      root.close();
    }

    if (!oldest_path.isEmpty() && SPIFFS.remove(oldest_path))
    {
      printf("PERSIST_LOG: Removed old diagnostic log %s to free SPIFFS for RFID queue\n",
             oldest_path.c_str());
      continue;
    }

    const char *unsynced_path = "/rfidlog_unsynced.log";
    if (strcmp(path, unsynced_path) != 0 && SPIFFS.exists(unsynced_path) && SPIFFS.remove(unsynced_path))
    {
      printf("PERSIST_LOG: Removed unsynchronized diagnostic log to free SPIFFS for RFID queue\n");
      continue;
    }

    // Last resort: discard this diagnostic log, never an RFID queue file.
    if (SPIFFS.exists(path) && SPIFFS.remove(path))
    {
      printf("PERSIST_LOG: Removed current diagnostic log %s to prioritize RFID storage\n", path);
      continue;
    }
    break;
  }

  {
    const size_t total_now = SPIFFS.totalBytes();
    const size_t used_now = SPIFFS.usedBytes();
    const size_t free_now = total_now > used_now ? total_now - used_now : 0;
    if (free_now < batch_len)
    {
      printf("PERSIST_LOG: SPIFFS remains full; dropping diagnostic batch, RFID queue takes priority\n");
      batch_len = 0;
      batch[0] = '\0';
      return true;
    }
  }

  errno = 0;
  File file = SPIFFS.open(path, FILE_APPEND);
  if (!file)
  {
    const int open_errno = errno;
    // The path is a diagnostic log only; do not let a broken log file keep
    // triggering SPIFFS garbage collection hundreds of times per minute.
    const bool is_diagnostic = (strcmp(path, "/rfidlog_unsynced.log") == 0) || is_daily_log_filename(String(path));
    bool recovered = false;
    if (is_diagnostic && SPIFFS.remove(path)) {
      errno = 0;
      file = SPIFFS.open(path, FILE_APPEND);
      recovered = (bool)file;
    }
    if (!file) {
      uint32_t now_ms = millis();
      if (now_ms - last_persist_log_open_error_ms >= 5000U) {
        last_persist_log_open_error_ms = now_ms;
        printf("PERSIST_LOG: cannot open diagnostic log %s (errno=%d); disabling archive for this boot; RFID queue has priority\n",
               path, open_errno);
      }
      persistent_log_archive_disabled = true;
      batch_len = 0;
      batch[0] = '\0';
      return true;
    }
    if (recovered) printf("PERSIST_LOG: recreated diagnostic log %s after an open failure\n", path);
  }

  size_t written = file.write((const uint8_t *)batch, batch_len);
  file.flush();
  file.close();
  if (written != batch_len)
  {
    uint32_t now_ms = millis();
    if (now_ms - last_persist_log_open_error_ms >= 5000U)
    {
      last_persist_log_open_error_ms = now_ms;
      printf("PERSIST_LOG: Short write to %s (%u/%u); retaining log batch for retry\n",
             path, (unsigned)written, (unsigned)batch_len);
    }
    return false;
  }
  batch_len = 0;
  batch[0] = '\0';
  return true;
}


static bool merge_unsynchronized_log(const char *daily_path)
{
  (void)daily_path;

  // Keep pre-NTP logs in /rfidlog_unsynced.log.
  // Copying up to 128 KiB while holding the shared SPIFFS mutex can block
  // the persistent RFID queue uploader. The separate file remains available
  // through the existing log download functionality.
  return true;
}



static bool prune_old_daily_logs(const struct tm *now_tm)
{
  SharedSpiffsIoGuard fs_guard(500);
  if (!fs_guard.acquired())
    return false;

  char keep_dates[7][9] = {};

  for (int age = 0; age < 7; ++age)
  {
    struct tm keep_tm = *now_tm;
    keep_tm.tm_hour = 12;
    keep_tm.tm_min = 0;
    keep_tm.tm_sec = 0;
    keep_tm.tm_mday -= age;

    if (mktime(&keep_tm) != (time_t)-1)
      strftime(keep_dates[age], sizeof(keep_dates[age]), "%Y%m%d", &keep_tm);
  }

  File root = SPIFFS.open("/");
  if (!root || !root.isDirectory())
  {
    if (root) root.close();
    return false;
  }

  File entry = root.openNextFile();

  while (entry)
  {
    String name = entry.name();
    size_t file_size = entry.size();
    entry.close();

    if (!name.startsWith("/"))
      name = String("/") + name;

    if (is_daily_log_filename(name))
    {
      String date = name.substring(9, 17);
      bool keep = false;

      for (int i = 0; i < 7; ++i)
      {
        if (date.equals(keep_dates[i]))
        {
          keep = true;
          break;
        }
      }

      if (!keep || file_size > PERSISTENT_LOG_MAX_FILE_BYTES)
      {
        bool removed = SPIFFS.remove(name);
        root.close();

        if (removed)
          printf("PERSIST_LOG: Removed one expired diagnostic log; yielding SPIFFS lock\n");

        return false;
      }
    }

    entry = root.openNextFile();
  }

  root.close();

  // No more files need pruning today.
  return true;
}


static void persistent_log_task(void *arg)
{
  (void)arg;
  static char batch[PERSISTENT_LOG_BATCH_SIZE] = {};
  static char item[PERSISTENT_LOG_ENTRY_SIZE] = {};
  static char clean[PERSISTENT_LOG_ENTRY_SIZE] = {};
  char batch_path[40] = {};
  size_t batch_len = 0;
  bool clock_logs_merged = false;
  int last_pruned_date = 0;
  TickType_t last_flush_tick = xTaskGetTickCount();

  for (;;)
  {
    struct tm now_tm = {};
    bool valid_time = get_valid_log_time(&now_tm);
    char daily_path[40] = {};
    if (valid_time) make_daily_log_path(&now_tm, daily_path, sizeof(daily_path));

    // Flush pre-sync entries before merging their file into today's dated file.
    if (valid_time && !clock_logs_merged)
    {
      if (batch_len == 0 || flush_persistent_log_batch(batch, batch_len, batch_path))
      {
        if (merge_unsynchronized_log(daily_path)) clock_logs_merged = true;
      }
    }

    if (valid_time && clock_logs_merged)
    {
      int ymd = (now_tm.tm_year + 1900) * 10000 + (now_tm.tm_mon + 1) * 100 + now_tm.tm_mday;
      if (ymd != last_pruned_date)
      {
        if (prune_old_daily_logs(&now_tm))
          last_pruned_date = ymd;
      }
    }

    BaseType_t received = xQueueReceive(persistent_log_queue, item, pdMS_TO_TICKS(250));
    if (received == pdTRUE)
    {
      item[PERSISTENT_LOG_ENTRY_SIZE - 1] = '\0';
      strip_ansi_escape_codes(clean, item);
      clean[PERSISTENT_LOG_ENTRY_SIZE - 1] = '\0';
      size_t line_len = strlen(clean);
      if (line_len > 0)
      {
        struct tm entry_tm = {};
        bool entry_time_valid = get_valid_log_time(&entry_tm);
        char target_path[40] = "/rfidlog_unsynced.log";
        if (entry_time_valid && clock_logs_merged)
          make_daily_log_path(&entry_tm, target_path, sizeof(target_path));

        if (batch_len > 0 && batch_path[0] != '\0' && strcmp(batch_path, target_path) != 0)
        {
          // If flash is temporarily busy, retain the batch in its previous file until retry.
          if (flush_persistent_log_batch(batch, batch_len, batch_path)) batch_path[0] = '\0';
        }
        if (batch_len == 0)
          strlcpy(batch_path, target_path, sizeof(batch_path));

        size_t newline_len = (clean[line_len - 1] == '\n') ? 0 : 1;
        if (line_len + newline_len >= sizeof(batch))
        {
          ++persistent_log_dropped;
        }
        else
        {
          if (batch_len + line_len + newline_len >= sizeof(batch))
          {
            if (flush_persistent_log_batch(batch, batch_len, batch_path))
              strlcpy(batch_path, target_path, sizeof(batch_path));
          }
          if (batch_len + line_len + newline_len < sizeof(batch))
          {
            memcpy(batch + batch_len, clean, line_len);
            batch_len += line_len;
            if (newline_len) batch[batch_len++] = '\n';
            batch[batch_len] = '\0';
          }
          else
          {
            ++persistent_log_dropped;
          }
        }
      }
    }

    if (batch_len > 0 &&
        (batch_len > (sizeof(batch) * 2 / 3) ||
         (xTaskGetTickCount() - last_flush_tick) >= pdMS_TO_TICKS(1000)))
    {
      if (flush_persistent_log_batch(batch, batch_len, batch_path))
      {
        batch_path[0] = '\0';
        last_flush_tick = xTaskGetTickCount();
      }
    }
  }
}

static void enqueue_persistent_log(const char *line)
{
  if (persistent_log_queue == nullptr || line == nullptr) return;
  char item[PERSISTENT_LOG_ENTRY_SIZE] = {};
  strncpy(item, line, sizeof(item) - 1);
  if (xQueueSend(persistent_log_queue, item, 0) != pdTRUE) ++persistent_log_dropped;
}

void service_persistent_logs(void)
{
  if (persistent_log_queue != nullptr) return;
  persistent_log_queue = xQueueCreate(PERSISTENT_LOG_QUEUE_DEPTH, PERSISTENT_LOG_ENTRY_SIZE);
  if (persistent_log_queue == nullptr)
  {
    printf("PERSIST_LOG: Queue allocation failed; persistent archive disabled\n");
    return;
  }
  BaseType_t result = xTaskCreatePinnedToCore(
      persistent_log_task, "persist_log", 8192, nullptr, 1, nullptr, 0);
  if (result != pdPASS)
  {
    vQueueDelete(persistent_log_queue);
    persistent_log_queue = nullptr;
    printf("PERSIST_LOG: Task creation failed; persistent archive disabled\n");
    return;
  }
  printf("PERSIST_LOG: Background seven-day logger started\n");
}

struct LogDownloadState
{
  File active_file;
  char paths[8][40] = {};
  size_t path_count = 0;
  size_t path_index = 0;
  char pending[192] = {};
  size_t pending_len = 0;
  size_t pending_pos = 0;
  bool footer_queued = false;
};

static void insert_sorted_daily_path(char daily[7][40], size_t &count, const char *path)
{
  if (count == 7 && strcmp(path, daily[0]) <= 0) return;
  size_t limit = count < 7 ? count : 6;
  if (count == 7) memmove(daily[0], daily[1], 6 * sizeof(daily[0]));
  else ++count;
  size_t pos = limit;
  while (pos > 0 && strcmp(daily[pos - 1], path) > 0)
  {
    strlcpy(daily[pos], daily[pos - 1], sizeof(daily[pos]));
    --pos;
  }
  strlcpy(daily[pos], path, sizeof(daily[pos]));
}

static void collect_download_log_paths(LogDownloadState &state)
{
  SharedSpiffsIoGuard fs_guard(1500);
  if (!fs_guard.acquired()) return;
  char daily[7][40] = {};
  size_t daily_count = 0;
  File root = SPIFFS.open("/");
  if (root && root.isDirectory())
  {
    File entry = root.openNextFile();
    while (entry)
    {
      String name = entry.name();
      entry.close();
      if (!name.startsWith("/")) name = String("/") + name;
      if (is_daily_log_filename(name)) insert_sorted_daily_path(daily, daily_count, name.c_str());
      entry = root.openNextFile();
    }
    root.close();
  }

  if (SPIFFS.exists("/rfidlog_unsynced.log"))
    strlcpy(state.paths[state.path_count++], "/rfidlog_unsynced.log", sizeof(state.paths[0]));

  if (daily_count == 0)
  {
    struct tm now_tm = {};
    if (get_valid_log_time(&now_tm))
    {
      for (int age = 6; age >= 0; --age)
      {
        struct tm day = now_tm;
        day.tm_hour = 12;
        day.tm_mday -= age;
        if (mktime(&day) == (time_t)-1) continue;
        char path[40] = {};
        make_daily_log_path(&day, path, sizeof(path));
        if (SPIFFS.exists(path)) insert_sorted_daily_path(daily, daily_count, path);
      }
    }
  }
  for (size_t i = 0; i < daily_count && state.path_count < 8; ++i)
    strlcpy(state.paths[state.path_count++], daily[i], sizeof(state.paths[0]));
}

static size_t fill_log_download_chunk(const std::shared_ptr<LogDownloadState> &state,
                                      uint8_t *buffer, size_t max_len)
{
  if (!state || buffer == nullptr || max_len == 0) return 0;
  SharedSpiffsIoGuard fs_guard(1500);
  if (!fs_guard.acquired()) return 0;
  size_t written = 0;
  while (written < max_len)
  {
    if (state->pending_pos < state->pending_len)
    {
      size_t amount = state->pending_len - state->pending_pos;
      if (amount > max_len - written) amount = max_len - written;
      memcpy(buffer + written, state->pending + state->pending_pos, amount);
      written += amount;
      state->pending_pos += amount;
      continue;
    }

    if (state->active_file)
    {
      int n = state->active_file.read(buffer + written, max_len - written);
      if (n > 0)
      {
        written += (size_t)n;
        continue;
      }
      state->active_file.close();
      ++state->path_index;
      continue;
    }

    if (state->path_index < state->path_count)
    {
      state->active_file = SPIFFS.open(state->paths[state->path_index], FILE_READ);
      if (!state->active_file)
      {
        ++state->path_index;
        continue;
      }
      int n = snprintf(state->pending, sizeof(state->pending),
                       "\n===== LOG FILE: %s =====\n", state->paths[state->path_index]);
      state->pending_len = (n < 0) ? 0 : ((size_t)n < sizeof(state->pending) ? (size_t)n : sizeof(state->pending) - 1);
      state->pending_pos = 0;
      continue;
    }

    if (!state->footer_queued)
    {
      const char *footer = state->path_count == 0
          ? "\nNo persistent log files found yet. Keep the device running and retry.\nEND OF LOG EXPORT\n"
          : "\nEND OF SEVEN-DAY LOG EXPORT\n";
      strlcpy(state->pending, footer, sizeof(state->pending));
      state->pending_len = strlen(state->pending);
      state->pending_pos = 0;
      state->footer_queued = true;
      continue;
    }
    return written;
  }
  return written;
}

static void handle_persistent_log_download(AsyncWebServerRequest *request)
{
  time_t now = time(nullptr);
  struct tm now_tm = {};
  bool time_valid = now >= (time_t)1704067200 && localtime_r(&now, &now_tm) != nullptr && now_tm.tm_year >= (2024 - 1900);
  char filename[80] = {};
  char timestamp[40] = {};
  if (time_valid)
  {
    strftime(filename, sizeof(filename), "trial_cavity_logs_%Y-%m-%d_%H-%M-%S.txt", &now_tm);
    strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", &now_tm);
  }
  else
  {
    snprintf(filename, sizeof(filename), "trial_cavity_logs_time-not-synced_uptime-%lu.txt", (unsigned long)(millis() / 1000));
    strlcpy(timestamp, "ESP32 clock is not synchronized; the real download date/time is unavailable", sizeof(timestamp));
  }

  std::shared_ptr<LogDownloadState> state = std::make_shared<LogDownloadState>();
  collect_download_log_paths(*state);
  int header_len = snprintf(state->pending, sizeof(state->pending),
      "TRIAL CAVITY - LAST SEVEN DAYS OF PERSISTENT LOGS\nDownload requested: %s\n"
      "Daily files are listed oldest to newest. Startup logs captured before clock synchronization are listed first.\n",
      timestamp);
  state->pending_len = (header_len < 0) ? 0 : ((size_t)header_len < sizeof(state->pending) ? (size_t)header_len : sizeof(state->pending) - 1);
  state->pending_pos = 0;

  AsyncWebServerResponse *response = request->beginChunkedResponse(
      "text/plain; charset=utf-8",
      [state](uint8_t *buffer, size_t maxLen, size_t index) -> size_t
      {
        (void)index;
        return fill_log_download_chunk(state, buffer, maxLen);
      });
  response->addHeader("Content-Disposition", String("attachment; filename=\"") + filename + "\"");
  request->send(response);
}


static void handle_daily_log_list(AsyncWebServerRequest *request)
{
  // Do not enumerate SPIFFS in the HTTP request handler.
  // List the last seven calendar dates; the download handler checks file existence.
  String html =
      "<!doctype html><html><head><meta charset='utf-8'>"
      "<meta name='viewport' content='width=device-width,initial-scale=1'>"
      "<title>Daily Log Downloads</title>"
      "<style>body{font-family:Arial;background:#f4f6f8;padding:18px;color:#222}"
      "main{max-width:760px;margin:auto}.entry{background:#fff;border:1px solid #ddd;"
      "border-radius:8px;padding:14px;margin:10px 0;display:flex;gap:12px;"
      "justify-content:space-between;align-items:center;flex-wrap:wrap}"
      ".btn{display:inline-block;background:#00563c;color:white;padding:9px 12px;"
      "border-radius:5px;text-decoration:none;font-weight:bold}"
      ".muted{font-size:13px;color:#666;margin-top:5px}</style></head><body><main>"
      "<h1>Daily Log Downloads</h1>"
      "<p>Select a date to download that day's logs. Dates without a stored log "
      "will return a 'file not found' message.</p>"
      "<p><a class='btn' href='/download-logs'>Download combined seven-day logs</a></p>";

  time_t now = time(nullptr);
  struct tm now_tm = {};
  bool valid_time =
      now >= (time_t)1704067200 &&
      localtime_r(&now, &now_tm) != nullptr &&
      now_tm.tm_year >= (2024 - 1900);

  if (valid_time)
  {
    for (int age = 0; age < 7; ++age)
    {
      struct tm day = now_tm;
      day.tm_hour = 12;
      day.tm_min = 0;
      day.tm_sec = 0;
      day.tm_mday -= age;

      time_t day_epoch = mktime(&day);
      if (day_epoch == (time_t)-1 ||
          localtime_r(&day_epoch, &day) == nullptr)
        continue;

      char date[9] = {};
      char pretty[11] = {};
      if (strftime(date, sizeof(date), "%Y%m%d", &day) == 0 ||
          strftime(pretty, sizeof(pretty), "%Y-%m-%d", &day) == 0)
        continue;

      html += "<div class='entry'><div><strong>";
      html += pretty;
      html += "</strong><div class='muted'>Daily device log</div></div>";
      html += "<a class='btn' href='/download-day?date=";
      html += date;
      html += "'>Download this day</a></div>";
    }
  }
  else
  {
    html += "<div class='entry'>Device time is not synchronized, so dated "
            "downloads cannot be listed reliably yet. Use the combined log "
            "download and retry after time synchronization.</div>";
  }

  html += "<div class='entry'><div><strong>Pre-synchronization startup logs</strong>"
          "<div class='muted'>May not have accurate timestamps.</div></div>"
          "<a class='btn' href='/download-day?unsynced=1'>Download startup logs</a></div>";

  html += "<p><a href='/logs'>Back to live logs</a></p>"
          "</main></body></html>";

  request->send(200, "text/html; charset=utf-8", html);
}
struct DailyFileDownloadState
{
  File file;
};

static void handle_one_day_log_download(AsyncWebServerRequest *request)
{
  String path;
  String filename;

  if (request->hasParam("unsynced"))
  {
    if (request->getParam("unsynced")->value() != "1")
    {
      request->send(400, "text/plain", "Invalid request.");
      return;
    }

    path = "/rfidlog_unsynced.log";
    filename = "trial_cavity_startup_logs_pre_sync.txt";
  }
  else
  {
    if (!request->hasParam("date"))
    {
      request->send(400, "text/plain", "Missing date parameter.");
      return;
    }

    String date = request->getParam("date")->value();
    if (date.length() != 8)
    {
      request->send(400, "text/plain", "Date must be YYYYMMDD.");
      return;
    }

    for (size_t i = 0; i < 8; ++i)
    {
      if (date[i] < '0' || date[i] > '9')
      {
        request->send(400, "text/plain", "Date must contain digits only.");
        return;
      }
    }

    path = "/rfidlog_";
    path += date;
    path += ".log";

    filename = "trial_cavity_logs_";
    filename += date.substring(0, 4);
    filename += "-";
    filename += date.substring(4, 6);
    filename += "-";
    filename += date.substring(6, 8);
    filename += ".txt";
  }

  // Open once and stream the selected daily log in small chunks.
  std::shared_ptr<DailyFileDownloadState> state =
      std::make_shared<DailyFileDownloadState>();
  state->file = SPIFFS.open(path, FILE_READ);

  if (!state->file)
  {
    request->send(404, "text/plain", "No log file exists for that selection.");
    return;
  }

  AsyncWebServerResponse *response = request->beginChunkedResponse(
      "text/plain; charset=utf-8",
      [state](uint8_t *buffer, size_t maxLen, size_t index) -> size_t
      {
        (void)index;
        if (!state->file)
          return 0;
        return state->file.read(buffer, maxLen);
      });

  response->addHeader("Content-Disposition",
      String("attachment; filename=\"") + filename + "\"");
  request->send(response);
}
#endif

String cssButton(String route, String text)
{
  String button = "\
  <button \
    onclick=\"window.location.href='" +
                  route + "'\" \
    style=\"\
        display: inline-block;\
        background-color: #00563c; \
        color: white; \
        text-align: center; \
        font-weight: bold;\
        width: 150px; \
        height: 50px; \
        border: none; \
        border-radius: 5px; \
        margin: 8px 0; \
        cursor: pointer;\">" +
                  text + "</button>";

  return button;
}

// Visual separator used between dashboard areas.  Keeping it as a small element
// avoids the oversized dashed headings that previously broke up the page.
String cssH1line = "<div class='section-divider' aria-hidden='true'></div>";

/**************************************************************************************************************************************************/

String indexPage(String h1, String message, String button, String route)
{

  String index_html = " \
  <html lang='en'> \
  <head> \
      <meta charset='UTF-8'> \
      <meta name='viewport' content='width=device-width, initial-scale=1.0'> \
      <meta http-equiv='refresh' content='6;url=" + route + "'> \
      <title>Trial_Room</title> \
      <style> \
          body { \
              font-family: Arial, sans-serif; \
              background: linear-gradient(135deg, #edf5f2, #f7f9fc); \
              color: #162620; \
              text-align: center; \
              padding: 50px 20px; \
          } \
          h1 { \
              color: #00563c; \
              margin-bottom: 10px; \
          } \
          label { \
              font-size: 1.2em; \
              color: #666; \
          } \
          button { \
              background: #00563c; \
              color: white; \
              padding: 15px 32px; \
              text-align: center; \
              font-size: 16px; \
              border: none; \
              border-radius: 8px; \
              cursor: pointer; \
              transition: background-color 0.3s ease; \
          } \
          button:hover { \
              background-color: #007552; \
          } \
          .container { \
              margin: auto; \
              width: min(100%, 520px); \
              background-color: white; \
              padding: 32px; \
              border-radius: 16px; \
              border: 1px solid #dce8e3; \
              box-shadow: 0 18px 45px rgba(17, 60, 45, 0.12); \
          } \
      </style> \
  </head> \
  <body> \
      <div class='container'> \
          <h1>" + h1 + "</h1>  \
          <h2>" + message +
                      "</h2><br>\
          <button onclick=\"window.location.href='" +
                      route + "';\">" + button + "</button> \
          <p style='font-size:13px; color:#777; margin-top:15px;'>Automatically redirecting in 6 seconds...</p> \
      </div> \
  </body> \
  </html> ";

  return index_html;
}

/**************************************************************************************************************************************************/

String cssStyle = R"raw(<style>
:root {
  color-scheme: dark;
  --bg: #0a1220;
  --panel: #111d30;
  --panel-soft: #16253a;
  --panel-hover: #1a2c43;
  --border: #293d55;
  --text: #edf4fc;
  --muted: #9aacc1;
  --cyan: #39c6d6;
  --cyan-hover: #58d7e4;
  --green: #38d99a;
  --amber: #f3bb58;
  --red: #fa737d;
  --shadow: 0 12px 32px rgba(0,0,0,.20);
}

* { box-sizing: border-box; }

html {
  min-height: 100%;
  background: var(--bg);
  scroll-behavior: smooth;
}

body {
  font-family: Inter, "Segoe UI", Arial, sans-serif;
  background:
    radial-gradient(ellipse at 10% 0%, rgba(35,116,145,.16), transparent 36%),
    radial-gradient(ellipse at 95% 15%, rgba(39,93,143,.12), transparent 30%),
    var(--bg);
  color: var(--text);
  max-width: 1320px;
  min-height: 100vh;
  margin: 0 auto;
  padding: 26px 24px 56px;
  line-height: 1.55;
  font-size: 14px;
}

body::before {
  content: "TAGID   /   TRIAL CAVITY                      DEVICE MANAGEMENT CONSOLE";
  display: block;
  position: sticky;
  top: 0;
  z-index: 50;
  margin: -26px -24px 28px;
  padding: 15px 26px;
  background: rgba(13,25,42,.96);
  border-bottom: 1px solid var(--border);
  color: var(--cyan);
  font-size: 12px;
  font-weight: 800;
  letter-spacing: 1.7px;
  backdrop-filter: blur(12px);
}

h1 {
  color: var(--text);
  font-size: clamp(23px, 3vw, 32px);
  line-height: 1.2;
  font-weight: 750;
  letter-spacing: -.6px;
  margin: 24px 0 18px;
}

h2 {
  color: var(--text);
  font-size: 19px;
  font-weight: 700;
  margin: 0 0 14px;
}

h3 {
  color: #dce9f8;
  font-size: 15px;
  font-weight: 700;
  margin: 18px 0 10px;
}

p {
  color: var(--muted);
  line-height: 1.65;
}

small {
  color: var(--muted);
}

a {
  color: var(--cyan);
  text-decoration: none;
}

a:hover {
  color: var(--cyan-hover);
  text-decoration: underline;
}

/* Original separator is retained, but rendered as a clean divider. */
h1[style*="#00563c"] {
  display: block;
  height: 1px;
  min-height: 1px;
  width: 100%;
  margin: 22px 0;
  padding: 0;
  border: 0;
  border-bottom: 1px solid var(--border);
  overflow: hidden;
  font-size: 0 !important;
  line-height: 0;
  color: transparent !important;
}

/* Dashboard cards */
.card,
section {
  background: linear-gradient(145deg, var(--panel), #101a2a) !important;
  border: 1px solid var(--border) !important;
  border-radius: 15px !important;
  padding: 21px !important;
  margin: 15px 0 !important;
  box-shadow: var(--shadow);
}

.badge-stat {
  display: grid !important;
  grid-template-columns: repeat(auto-fit, minmax(165px, 1fr));
  gap: 12px !important;
  margin: 15px 0 !important;
}

.stat-box {
  min-width: 0 !important;
  background: var(--panel-soft) !important;
  border: 1px solid var(--border) !important;
  border-radius: 12px !important;
  padding: 16px !important;
  text-align: left !important;
  transition: border-color .2s ease, transform .2s ease;
}

.stat-box:hover {
  border-color: rgba(57,198,214,.55) !important;
  transform: translateY(-2px);
}

.stat-title {
  color: var(--muted) !important;
  font-size: 10px !important;
  font-weight: 800 !important;
  letter-spacing: 1px;
  text-transform: uppercase;
}

.stat-value {
  color: var(--text) !important;
  font-size: 21px !important;
  font-weight: 750 !important;
  line-height: 1.4;
  margin-top: 7px !important;
  overflow-wrap: anywhere;
}

.stat-value[style*="green"] { color: var(--green) !important; }
.stat-value[style*="red"] { color: var(--red) !important; }
.stat-value[style*="#e65100"] { color: var(--amber) !important; }

/* Configuration forms */
form {
  margin: 10px 0;
}

form[action="/get"],
form[action="/push_batch_size"],
form[action="/duplicate_interval"],
form[action="/clear_queue"],
form[action="/sync_now"],
form[action="/control"] {
  display: flex !important;
  flex-wrap: wrap;
  align-items: center;
  gap: 12px;
  padding: 15px 17px;
  background: var(--panel) !important;
  border: 1px solid var(--border);
  border-radius: 11px;
}

form[action="/wifi_connect"] {
  display: block !important;
  padding: 17px;
  background: var(--panel) !important;
  border: 1px solid var(--border);
  border-radius: 12px;
}

form[action="/wifi_connect"] > div {
  display: grid !important;
  grid-template-columns: 145px minmax(0, 1fr);
  align-items: center;
  gap: 12px;
  margin: 10px 0 !important;
}

label {
  display: inline-block;
  width: auto !important;
  color: #cfdeed;
  font-size: 13px;
  font-weight: 650;
  text-align: left;
}

input,
select,
textarea {
  max-width: 100%;
  min-height: 42px;
  background: #0b1728 !important;
  color: var(--text) !important;
  border: 1px solid #354c66 !important;
  border-radius: 8px !important;
  padding: 9px 12px !important;
  font-family: inherit;
  font-size: 14px !important;
  text-align: left !important;
  outline: none;
  transition: border-color .2s ease, box-shadow .2s ease;
}

input:focus,
select:focus,
textarea:focus {
  border-color: var(--cyan) !important;
  box-shadow: 0 0 0 3px rgba(57,198,214,.13);
}

input:disabled {
  background: #18263a !important;
  color: #9aacc1 !important;
  opacity: 1;
}

input[type="hidden"] {
  display: none;
}

input[type="checkbox"],
input[type="radio"] {
  width: auto;
  min-height: auto;
  accent-color: var(--cyan);
}

input[type="submit"],
button,
.submit-button {
  display: inline-flex !important;
  align-items: center;
  justify-content: center;
  min-width: 112px;
  min-height: 42px;
  height: auto !important;
  padding: 10px 17px !important;
  background: var(--cyan) !important;
  color: #071522 !important;
  border: 1px solid var(--cyan) !important;
  border-radius: 8px !important;
  font-family: inherit;
  font-size: 12px !important;
  font-weight: 850 !important;
  letter-spacing: .45px;
  cursor: pointer;
  box-shadow: 0 5px 14px rgba(27,153,172,.13);
  transition: background .18s ease, transform .18s ease, box-shadow .18s ease;
}

input[type="submit"]:hover,
button:hover,
.submit-button:hover {
  background: var(--cyan-hover) !important;
  transform: translateY(-1px);
  box-shadow: 0 8px 20px rgba(27,153,172,.2);
}

button[style*="#a00000"],
input[style*="#a00000"],
button[style*="red"] {
  background: #a83d4b !important;
  border-color: #c65a67 !important;
  color: #fff !important;
}

/* RFID feed */
.table-feed {
  width: 100%;
  border-collapse: separate !important;
  border-spacing: 0;
  margin-top: 12px;
  background: var(--panel);
  border: 1px solid var(--border);
  border-radius: 11px;
  overflow: hidden;
  font-size: 13px;
}

.table-feed th {
  background: #1b3049 !important;
  color: #aeeaf0 !important;
  padding: 13px 12px !important;
  font-size: 10px;
  text-transform: uppercase;
  letter-spacing: .8px;
  text-align: left;
  border-bottom: 1px solid var(--border);
}

.table-feed td {
  color: #d8e4f1;
  padding: 12px !important;
  border-bottom: 1px solid rgba(54,76,101,.55) !important;
  text-align: left;
}

.table-feed tr:nth-child(even) {
  background: rgba(30,49,72,.45) !important;
}

.table-feed tr:last-child td {
  border-bottom: 0 !important;
}

/* Live log console */
.terminal-box {
  background: #070d16 !important;
  color: #b5d2e8 !important;
  border: 1px solid #263b54;
  border-radius: 11px !important;
  font-family: "SFMono-Regular", Consolas, monospace !important;
  font-size: 12px !important;
  line-height: 1.6;
  padding: 17px !important;
  height: 300px !important;
  overflow-y: auto;
  white-space: pre-wrap;
  word-break: break-word;
}

/* Developer settings page shares this stylesheet. */
body .dev-row {
  display: grid !important;
  grid-template-columns: minmax(130px, 220px) minmax(150px, 1fr) auto;
  align-items: center;
  gap: 12px;
  width: 100%;
  padding: 13px;
  background: var(--panel-soft);
  border: 1px solid var(--border);
  border-radius: 10px;
}

body .dev-row .dev-label {
  width: auto !important;
  color: #cfdeed;
}

body .dev-row .dev-input {
  width: 100% !important;
}

body .dev-row .dev-submit {
  width: auto !important;
  min-width: 105px;
  height: auto !important;
}

/* Small screens */
@media (max-width: 700px) {
  body {
    padding: 18px 14px 38px;
  }

  body::before {
    margin: -18px -14px 22px;
    padding: 13px 15px;
    font-size: 10px;
    letter-spacing: 1px;
  }

  h1 { font-size: 23px; }
  h2 { font-size: 17px; }

  .card,
  section {
    padding: 15px !important;
  }

  .badge-stat {
    grid-template-columns: repeat(2, minmax(0, 1fr));
  }

  form[action="/get"] {
    display: grid !important;
    grid-template-columns: 1fr;
    gap: 8px;
  }

  form[action="/wifi_connect"] > div {
    grid-template-columns: 1fr;
    gap: 5px;
  }

  body .dev-row {
    grid-template-columns: 1fr;
  }

  .table-feed {
    min-width: 560px;
  }

  .terminal-box {
    height: 260px !important;
  }

  input,
  select,
  textarea {
    width: 100% !important;
    max-width: 100%;
  }

  button,
  input[type="submit"] {
    max-width: 100%;
  }
}

/* ===== TAGID Day/Night Theme ===== */
html[data-theme="night"] {
  color-scheme: dark;
  --ui-page: #0a1424;
  --ui-panel: #101f33;
  --ui-surface: #192b42;
  --ui-surface-alt: #203650;
  --ui-line: #304862;
  --ui-text: #edf5ff;
  --ui-muted: #9db1c8;
  --ui-input: #0d1a2b;
  --ui-button: #087f96;
}

html[data-theme="day"] {
  color-scheme: light;
  --ui-page: #eef3f8;
  --ui-panel: #ffffff;
  --ui-surface: #f6f9fc;
  --ui-surface-alt: #e7eff6;
  --ui-line: #cbd7e3;
  --ui-text: #1b2b3d;
  --ui-muted: #60748a;
  --ui-input: #ffffff;
  --ui-button: #087f91;
}

body {
  background: var(--ui-page) !important;
  color: var(--ui-text) !important;
  transition: background .2s, color .2s;
}

.card, section, .stat-box,
[style*="background:#ffffff"],
[style*="background: #ffffff"],
[style*="background:#f9f9f9"],
[style*="background: #f9f9f9"] {
  background: var(--ui-panel) !important;
  color: var(--ui-text) !important;
  border-color: var(--ui-line) !important;
}

.stat-box {
  background: var(--ui-surface) !important;
  border-radius: 12px !important;
}

h1, h2, h3, .stat-value {
  color: var(--ui-text) !important;
}

.stat-title, label, small, p {
  color: var(--ui-muted) !important;
}

/* Bright RFID indicator: electric cyan */
#rfid_status_badge,
#wifi_status_val {
  font-size: 21px !important;
  font-weight: 900 !important;
  letter-spacing: .25px;
  line-height: 1.4;
}

#rfid_status_badge[data-status="connected"] {
  color: #35ddff !important;
  text-shadow: 0 0 14px rgba(53,221,255,.40);
}

/* Bright Wi-Fi indicator: vivid lime */
#wifi_status_val[data-status="connected"] {
  color: #c4ff50 !important;
  text-shadow: 0 0 14px rgba(196,255,80,.32);
}

/* Disconnected: clear warning red */
#rfid_status_badge[data-status="disconnected"],
#wifi_status_val[data-status="disconnected"] {
  color: #ff6678 !important;
  text-shadow: 0 0 12px rgba(255,102,120,.25);
}

#rfid_status_badge[data-status]::before,
#wifi_status_val[data-status]::before {
  content: "●";
  display: inline-block;
  font-size: 12px;
  margin-right: 8px;
  vertical-align: 2px;
}

/* Day theme readable equivalents */
html[data-theme="day"] #rfid_status_badge[data-status="connected"] {
  color: #007fa7 !important;
  text-shadow: none;
}

html[data-theme="day"] #wifi_status_val[data-status="connected"] {
  color: #548d00 !important;
  text-shadow: none;
}

html[data-theme="day"] #rfid_status_badge[data-status="disconnected"],
html[data-theme="day"] #wifi_status_val[data-status="disconnected"] {
  color: #c62845 !important;
  text-shadow: none;
}

/* Inputs, tables and log viewer */
input:not([type="hidden"]), select, textarea {
  background: var(--ui-input) !important;
  color: var(--ui-text) !important;
  border-color: var(--ui-line) !important;
}

.table-feed th {
  background: var(--ui-surface-alt) !important;
  color: var(--ui-text) !important;
}

.table-feed td {
  color: var(--ui-text) !important;
  border-color: var(--ui-line) !important;
}

.table-feed tr:nth-child(even) {
  background: var(--ui-surface) !important;
}

.terminal-box {
  border: 1px solid var(--ui-line);
  border-radius: 10px;
}

/* Header and Day/Night switch */
.theme-toolbar {
  display: flex;
  align-items: center;
  justify-content: space-between;
  gap: 12px;
  margin: 4px 0 12px;
  padding: 8px 0 12px;
  border-bottom: 1px solid var(--ui-line);
}

.theme-brand {
  color: var(--ui-text);
  font-size: 12px;
  font-weight: 900;
  letter-spacing: 1.3px;
}

.theme-brand span {
  color: var(--ui-muted);
  margin-left: 7px;
}

button.theme-toggle {
  min-width: 132px;
  min-height: 38px;
  height: auto;
  padding: 8px 13px;
  border: 1px solid #35cfe8;
  border-radius: 10px;
  background: var(--ui-surface-alt) !important;
  color: var(--ui-text) !important;
  font-size: 11px;
  font-weight: 900;
  cursor: pointer;
}

button.theme-toggle:hover {
  filter: brightness(1.12);
}

@media(max-width: 600px) {
  .theme-toolbar {
    flex-wrap: wrap;
  }
}

</style>)raw";

static const int TOTAL_CONFIG_SECTIONS = 10;

String getConfigPageSection(int section)
{
  switch (section)
  {
  case 0:
  {
    String html = "<!DOCTYPE HTML><html><head>"
                  "<title>iESG Configuration</title>"
                  "<meta name='viewport' content='width=device-width, initial-scale=1'>";
    html += cssStyle;
    html += "</head><body>"
            "<div class='theme-toolbar'>"
            "<div class='theme-brand'>TAGID <span>TRIAL CAVITY</span></div>"
            "<button type='button' class='theme-toggle' id='themeToggle' "
            "onclick='toggleTheme()'>DAY MODE</button>"
            "</div>"
            "<h1>Device Configuration & Live RFID Dashboard</h1>";

    html += "<script>"
            "(function(){"
            "var root=document.documentElement;"
            "function applyTheme(theme){"
            "root.setAttribute('data-theme',theme);"
            "var b=document.getElementById('themeToggle');"
            "if(b){b.textContent=(theme==='night')?'DAY MODE':'NIGHT MODE';}"
            "}"
            "var initial='night';"
            "try{initial=localStorage.getItem('trialCavityTheme')||'night';}catch(e){}"
            "applyTheme(initial);"
            "window.toggleTheme=function(){"
            "var next=root.getAttribute('data-theme')==='night'?'day':'night';"
            "applyTheme(next);"
            "try{localStorage.setItem('trialCavityTheme',next);}catch(e){}"
            "};"
            "})();"
            "</script>";
    html += cssH1line;
    return html;
  }
  case 1:
  {
    String html = "<div class='card'>"
                  "<h2>Live RFID Reader Dashboard</h2>"
                  "<div class='badge-stat'>";

    rfid_telemetry_t page_telem = rfid_reader_get_telemetry();
    const char *last_epc = (page_telem.last_scanned_epc[0] != '\0') ? page_telem.last_scanned_epc : "N/A";
    const char *last_time = (page_telem.last_scanned_time[0] != '\0') ? page_telem.last_scanned_time : "N/A";
    bool rfid_conn = rfid_reader_is_connected();

    const char *reader_name = MyConf.E_READER_TYPE == 1 ? "DR90X" :
                              MyConf.E_READER_TYPE == 0 ? "STR-02" : "IDT88";
    char buf[320];
    snprintf(buf, sizeof(buf),
             "<div class='stat-box'><div class='stat-title'>Reader Status</div><div class='stat-value' id='rfid_status_badge' data-reader-name='%s' data-status='%s' style='color:%s;'>%s - %s</div></div>",
             reader_name, rfid_conn ? "connected" : "disconnected",
             rfid_conn ? "green" : "red",
             rfid_conn ? "CONNECTED" : "DISCONNECTED", reader_name);
    html += buf;

    snprintf(buf, sizeof(buf), "<div class='stat-box'><div class='stat-title'>Total Scanned Tags</div><div class='stat-value' id='rfid_total_scanned'>%lu</div></div>",
             (unsigned long)page_telem.total_scanned_count);
    html += buf;

    snprintf(buf, sizeof(buf), "<div class='stat-box'><div class='stat-title'>Unique EPCs</div><div class='stat-value' id='rfid_unique_scanned'>%lu</div></div>",
             (unsigned long)page_telem.unique_scanned_count);
    html += buf;

    snprintf(buf, sizeof(buf), "<div class='stat-box'><div class='stat-title'>HTTP Queue Depth</div><div class='stat-value' id='rfid_queue_count'>%u / 100000</div></div>",
             (unsigned int)http_push_get_queue_count());
    html += buf;

    snprintf(buf, sizeof(buf), "<div class='stat-box'><div class='stat-title'>Last Scanned EPC</div><div class='stat-value' id='rfid_last_epc' style='font-size:14px; font-family:monospace;'>%s</div></div>",
             last_epc);
    html += buf;

    snprintf(buf, sizeof(buf), "<div class='stat-box'><div class='stat-title'>Last Scanned Time</div><div class='stat-value' id='rfid_last_time' style='font-size:14px;'>%s</div></div>",
             last_time);
    html += buf;

    html += "</div>";
    return html;
  }
  case 2:
  {
    String html = "<h3 style='margin-top:15px; margin-bottom:8px; font-size:14px;'>Recent Scanned Tags Feed</h3>"
                  "<div style='overflow-x:auto;'>"
                  "<table class='table-feed'>"
                  "<thead><tr><th style='width:40px;'>#</th><th>EPC</th><th>Timestamp</th><th style='width:150px;'>Queue Status</th></tr></thead>"
                  "<tbody id='rfid_recent_table'>";

    rfid_recent_tag_t recent_init[RFID_RECENT_TAGS_MAX];
    size_t init_cnt = rfid_reader_get_recent_tags(recent_init, RFID_RECENT_TAGS_MAX);
    const char *init_epcs[RFID_RECENT_TAGS_MAX] = {};
    uint32_t init_queue_positions[RFID_RECENT_TAGS_MAX] = {};
    for (size_t i = 0; i < init_cnt; ++i) init_epcs[i] = recent_init[i].epc;
    uint8_t init_pushed[RFID_RECENT_TAGS_MAX] = {};
    http_push_get_epc_pushed_statuses(init_epcs, init_cnt, init_pushed);
    for (size_t i = 0; i < init_cnt; ++i) {
      if (init_pushed[i]) init_epcs[i] = nullptr;
    }
    http_push_get_epc_queue_positions(init_epcs, init_cnt, init_queue_positions);
    if (init_cnt == 0) {
      html += "<tr><td colspan='4' style='text-align:center; padding:10px; color:#777;'>No tags scanned yet</td></tr>";
    } else {
      char row[512];
      for (size_t i = 0; i < init_cnt; i++) {
        char queue_label[160];
        if (init_pushed[i]) {
          snprintf(queue_label, sizeof(queue_label), "<span style='color:#16733a; font-weight:bold;'>PUSHED</span>");
        } else if (init_queue_positions[i] > 0) {
          snprintf(queue_label, sizeof(queue_label),
                   "<span style='color:#1456b8; font-weight:bold;'>IN QUEUE</span><div style='font-size:10px;color:#555;'>Queue #%u</div>",
                   (unsigned int)init_queue_positions[i]);
        } else {
          snprintf(queue_label, sizeof(queue_label),
                   "<span style='color:#1456b8; font-weight:bold;'>IN QUEUE</span><div style='font-size:10px;color:#555;'>Position pending</div>");
        }
        snprintf(row, sizeof(row), "<tr><td>%u</td><td style='font-family:monospace; font-weight:bold;'>%s</td><td>%s</td><td>%s</td></tr>",
                 (unsigned int)(i + 1), recent_init[i].epc, recent_init[i].time, queue_label);
        html += row;
      }
    }
    html += "</tbody></table></div></div>";
    return html;
  }
  case 3:
  {
    String html = "<script>\
function fetchTelemetry() {\
  fetch('/api/telemetry')\
    .then(function(r) { return r.json(); })\
    .then(function(data) {\
      var badge = document.getElementById('rfid_status_badge');\
      if (badge) {\
        var readerName = badge.getAttribute('data-reader-name') || 'RFID Reader';\
        badge.innerText = (data.connected ? 'CONNECTED - ' : 'DISCONNECTED - ') + readerName;\
        badge.setAttribute('data-status', data.connected ? 'connected' : 'disconnected');\
      }\
      var total = document.getElementById('rfid_total_scanned');\
      if (total) total.innerText = data.total_scanned;\
      var uniq = document.getElementById('rfid_unique_scanned');\
      if (uniq) uniq.innerText = data.unique_scanned;\
      var q = document.getElementById('rfid_queue_count');\
      if (q) q.innerText = data.queue_count + ' / 100000';\
      var epc = document.getElementById('rfid_last_epc');\
      if (epc) epc.innerText = data.last_epc;\
      var t = document.getElementById('rfid_last_time');\
      if (t) t.innerText = data.last_time;\
      var tbody = document.getElementById('rfid_recent_table');\
      if (tbody && data.recent_tags) {\
        if (data.recent_tags.length === 0) {\
          tbody.innerHTML = \"<tr><td colspan='4' style='text-align:center; padding:10px; color:#777;'>No tags scanned yet</td></tr>\";\
        } else {\
          var rows = '';\
          for (var i = 0; i < data.recent_tags.length; i++) {\
            var it = data.recent_tags[i];\
            var qp = Number(it.queue_position || 0), st = it.queue_status || \"IN_QUEUE\", sb;\
            if (st === \"PUSHED\") sb = \"<span style='color:#16733a; font-weight:bold;'>PUSHED</span>\";\
            else if (qp > 0) sb = \"<span style='color:#1456b8; font-weight:bold;'>IN QUEUE</span><div style='font-size:10px;color:#555;'>Queue #\" + qp + \"</div>\";\
            else sb = \"<span style='color:#1456b8; font-weight:bold;'>IN QUEUE</span><div style='font-size:10px;color:#555;'>Position pending</div>\";\
\
            rows += \"<tr><td>\" + (i + 1) + \"</td><td style='font-family:monospace; font-weight:bold;'>\" + it.epc + \"</td><td>\" + it.time + \"</td><td>\" + sb + \"</td></tr>\";\
          }\
          tbody.innerHTML = rows;\
        }\
      }\
      var wBadge = document.getElementById('wifi_status_val');\
      if (wBadge) {\
        wBadge.innerText = data.wifi_connected ? 'CONNECTED' : 'DISCONNECTED';\
        wBadge.setAttribute('data-status', data.wifi_connected ? 'connected' : 'disconnected');\
      }\
      var wSsid = document.getElementById('wifi_ssid_val');\
      if (wSsid) wSsid.innerText = data.wifi_connected ? data.wifi_ssid : 'None';\
      var wIp = document.getElementById('wifi_ip_val');\
      if (wIp) wIp.innerText = data.wifi_ip;\
      var wSync = document.getElementById('wifi_sync_val');\
      if (wSync) {\
        wSync.innerText = data.queue_count + ' tags';\
        wSync.style.color = data.queue_count > 0 ? '#e65100' : 'green';\
      }\
    })\
    .catch(function(e) { console.error('Telemetry fetch error:', e); });\
}\
setInterval(fetchTelemetry, 5000);\
</script>";
    html += cssH1line;
    html += "</p>";
    return html;
  }
  case 4:
  {
    const bool is_wifi_connected = (WiFi.status() == WL_CONNECTED);
    const uint32_t curr_queue = http_push_get_queue_count();

    String html = "<div class='card' style='background:#ffffff; border-left:4px solid #00563c; margin-bottom:20px; padding:15px; border-radius:6px; box-shadow:0 2px 4px rgba(0,0,0,0.1);'>"
                  "<h2 style='margin-top:0; color:#00563c;'>Wi-Fi Connection & Cloud Sync</h2>";

    html += "<div class='badge-stat' style='margin-bottom:15px;'>";
    html += "<div class='stat-box'><div class='stat-title'>Wi-Fi Status</div><div class='stat-value' id='wifi_status_val' style='color:";
    html += is_wifi_connected ? "green" : "red";
    html += ";' data-status='";
    html += is_wifi_connected ? "connected" : "disconnected";
    html += "'>";
    html += is_wifi_connected ? "CONNECTED" : "DISCONNECTED";
    html += "</div></div>";

    html += "<div class='stat-box'><div class='stat-title'>Connected SSID</div><div class='stat-value' id='wifi_ssid_val'>";
    html += is_wifi_connected ? WiFi.SSID() : "None";
    html += "</div></div>";

    html += "<div class='stat-box'><div class='stat-title'>Station IP</div><div class='stat-value' id='wifi_ip_val'>";
    html += is_wifi_connected ? WiFi.localIP().toString() : "N/A";
    html += "</div></div>";

    html += "<div class='stat-box'><div class='stat-title'>Tags Pending Sync</div><div class='stat-value' id='wifi_sync_val' style='color:";
    html += curr_queue > 0 ? "#e65100" : "green";
    html += ";'>";
    html += String(curr_queue) + " tags</div></div>";
    html += "</div>";


    // Configurable HTTP upload batch size.
    html += "<div style='border:1px solid #ddd;border-radius:5px;padding:12px;margin-bottom:12px;background:#f9f9f9;'>";
    html += "<b style='font-size:15px;color:#00563c;'>HTTP Push Batch Size</b>";
    html += "<p style='margin:6px 0;color:#555;'>Select the number of EPC tags per API request:</p>";
    html += "<form action='/push_batch_size' method='POST' style='margin:0;'>";
    html += "<select name='batch_size' style='padding:8px;width:180px;border:1px solid #ccc;border-radius:4px;'>";

    const uint32_t batch_options[] = {50,100,150,200,250,300,350,400,450,500};
    const uint32_t current_batch_size = http_push_get_batch_size();

    for (size_t bi = 0; bi < sizeof(batch_options)/sizeof(batch_options[0]); ++bi) {
      html += "<option value='";
      html += String(batch_options[bi]);
      html += "'";
      if (batch_options[bi] == current_batch_size) html += " selected";
      html += ">";
      html += String(batch_options[bi]);
      html += " tags</option>";
    }

    html += "</select>";
    html += "<button type='submit' style='background:#00563c;color:white;padding:8px 15px;border:0;border-radius:4px;margin-left:8px;font-weight:bold;'>SAVE BATCH SIZE</button>";
    html += "</form>";
    html += "<small style='display:block;margin-top:8px;color:#666;'>Default: 100. Saved permanently in ESP32 NVS.</small>";
    html += "</div>";

    // Section 1: Connect to Stored Wi-Fi
    html += "<div style='border:1px solid #ddd; border-radius:5px; padding:12px; margin-bottom:12px; background:#f9f9f9;'>";
    html += "<b style='font-size:15px; color:#333;'>1. Connect to Stored Wi-Fi (Store Network)</b>";
    html += "<p style='margin:6px 0 10px 0; color:#555;'>Currently Stored SSID: <b style='color:#00563c;'>";
    html += MyConf.E_SSID;
    html += "</b></p>";
    html += "<form action='/wifi_connect' method='POST' style='display:inline; margin:0;'>";
    html += "<input type='hidden' name='action' value='stored'>";
    html += "<button type='submit' style='background-color:#00563c; color:white; padding:8px 16px; border:none; border-radius:4px; font-weight:bold; cursor:pointer;'>CONNECT TO STORE WI-FI & SYNC</button>";
    html += "</form>";
    html += "<form action='/sync_now' method='POST' style='display:inline; margin:0 0 0 10px;'>";
    html += "<button type='submit' style='background-color:#007acc; color:white; padding:8px 16px; border:none; border-radius:4px; font-weight:bold; cursor:pointer;'>SYNC PENDING QUEUE NOW</button>";
    html += "</form>";
    html += "</div>";

    // Section 2: Connect to New / Different Wi-Fi Network
    html += "<div style='border:1px solid #ddd; border-radius:5px; padding:12px; background:#f9f9f9;'>";
    html += "<b style='font-size:15px; color:#333;'>2. Connect to New / Different Wi-Fi Network</b>";
    html += "<p style='margin:6px 0 10px 0; color:#555;'>Enter Wi-Fi network credentials to save into memory and connect immediately:</p>";
    html += "<form action='/wifi_connect' method='POST' style='margin:0;'>";
    html += "<input type='hidden' name='action' value='new'>";
    html += "<div style='margin-bottom:8px;'>";
    html += "<label style='display:inline-block; width:130px; font-weight:bold;'>Network SSID:</label>";
    html += "<input type='text' name='ssid' value='";
    html += MyConf.E_SSID;
    html += "' required style='padding:6px; width:220px; border:1px solid #ccc; border-radius:4px;'>";
    html += "</div>";
    html += "<div style='margin-bottom:8px;'>";
    html += "<label style='display:inline-block; width:130px; font-weight:bold;'>Password:</label>";
    html += "<input type='password' name='pass' placeholder='Enter Wi-Fi Password' style='padding:6px; width:220px; border:1px solid #ccc; border-radius:4px;'>";
    html += "</div>";
    html += "<div style='margin-bottom:12px;'>";
    html += "<label style='display:inline-block; width:130px; font-weight:bold;'>IP Mode:</label>";
    html += "<select name='dhcp' style='padding:6px; border:1px solid #ccc; border-radius:4px;'>";
    html += "<option value='1' ";
    if (MyConf.E_DHCP) html += "selected";
    html += ">DHCP (Automatic IP)</option>";
    html += "<option value='0' ";
    if (!MyConf.E_DHCP) html += "selected";
    html += ">Static IP</option>";
    html += "</select>";
    html += "</div>";
    html += "<button type='submit' style='background-color:#00563c; color:white; padding:9px 18px; border:none; border-radius:4px; font-weight:bold; cursor:pointer;'>SAVE, CONNECT & SYNC</button>";
    html += "</form>";
    html += "</div>";
    html += "</div>";
    html += cssH1line;
    html += "</p>";
    return html;
  }
  case 5:
  {
    String sModel = Model;
    String sVersion = Version;
    String sSerialNumber = String(MyConf.E_SERIAL_NUMBER);
    IPAddress ip = WiFi.localIP();
    String ipStr = String(ip[0]) + '.' + String(ip[1]) + '.' + String(ip[2]) + '.' + String(ip[3]);
    String sNO_Of_AP = String(No_Of_Channel);
    String sSTA_status = String(wifiSTAStatus);

    String sSignalStrength = String(rssi_network_strenght_dBm) + " dBm";
    String sSignalStrenghtStatus;

    if (rssi_network_strenght_dBm >= -30) {
      sSignalStrenghtStatus = "Excellent";
    } else if (rssi_network_strenght_dBm >= -50) {
      sSignalStrenghtStatus = "Good";
    } else if (rssi_network_strenght_dBm >= -70) {
      sSignalStrenghtStatus = "Fair";
    } else {
      sSignalStrenghtStatus = "Weak";
    }

    struct devParams {
      const char *paraName;
      String paraVar;
    };

#define MAX_DEV_PARAMS 11
    devParams devPara[MAX_DEV_PARAMS] = {
        {"Model", sModel},
        {"Version", sVersion},
        {"Serial Number", sSerialNumber},
        {"Release Date", sVerDate},
        {"Release Time", sVerTime},
        {"MAC Address", C_MAC_str},
        {"STA Status", sSTA_status},
        {"STA IP Address", ipStr},
        {"WiFi Signal Strength", sSignalStrength},
        {"WiFi Signal Status", sSignalStrenghtStatus},
        {"Devices connected", sNO_Of_AP}
    };

    String html = "<h1>Device and Network Information</h1></p>";
    for (int i = 0; i < MAX_DEV_PARAMS; i++) {
      html += "<form action='/get'><label>";
      html += devPara[i].paraName;
      html += "</label><input type='text' value='";
      html += devPara[i].paraVar;
      html += "' disabled/></p></form>";
    }
    html += cssH1line;
    html += "</p>";
    return html;
  }
  case 6:
  {
    String html = "<h1>Device Configurations</h1></p>";
    char tStr[256];
    char fBuf[512];
    for (int k = 0; k < MAX_OTHER_PARA; k++) {
      String para = OtherSysPara[k].ParaName;
      getParameter(k, tStr);
      if (OtherSysPara[k].enable == 1) {
        if (OtherSysPara[k].Settable == 1) {
          if (OtherSysPara[k].command == MYCONF_RFID_WORK_MODE_COMMAND) {
            int val = atoi(tStr);
            const char *opt0 = (val == 0) ? "selected" : "";
            const char *opt1 = (val == 1) ? "selected" : "";
            snprintf(fBuf, sizeof(fBuf),
                     "<form action='/get'><label>%s</label>"
                     "<select name='%s'>"
                     "<option value='0' %s>Answer Mode</option>"
                     "<option value='1' %s>Active Mode</option>"
                     "</select>"
                     "<input type='submit' class='submit-button' value='Submit'></p></form>",
                     para.c_str(), para.c_str(), opt0, opt1);
            html += fBuf;
          } else if (OtherSysPara[k].command == MYCONF_WIFI_LED_ENABLE_COMMAND ||
                     OtherSysPara[k].command == MYCONF_READER_LED_ENABLE_COMMAND ||
                     OtherSysPara[k].command == MYCONF_READER_BUZZER_ENABLE_COMMAND) {
            int val = atoi(tStr);
            const char *opt0 = (val == 0) ? "selected" : "";
            const char *opt1 = (val == 1) ? "selected" : "";
            snprintf(fBuf, sizeof(fBuf),
                     "<form action='/get'><label>%s</label>"
                     "<select name='%s'>"
                     "<option value='1' %s>Enabled</option>"
                     "<option value='0' %s>Disabled</option>"
                     "</select>"
                     "<input type='submit' class='submit-button' value='Submit'></p></form>",
                     para.c_str(), para.c_str(), opt1, opt0);
            html += fBuf;
          } else if (OtherSysPara[k].command == MYCONF_READER_TYPE_COMMAND) {
            int val = atoi(tStr);
            const char *opt0 = (val == 0) ? "selected" : "";
            const char *opt1 = (val == 1) ? "selected" : "";
            snprintf(fBuf, sizeof(fBuf),
                     "<form action='/get'><label>%s</label>"
                     "<select name='%s'>"
                     "<option value='0' %s>STR-02 USB</option>"
                     "<option value='1' %s>DR90X</option>"
                     "</select>"
                     "<input type='submit' class='submit-button' value='Submit'></p></form>",
                     para.c_str(), para.c_str(), opt0, opt1);
            html += fBuf;
          } else {
            snprintf(fBuf, sizeof(fBuf),
                     "<form action='/get'><label>%s</label>"
                     "<input type='text' name='%s' value='%s'>"
                     "<input type='submit' class='submit-button' value='Submit'></p></form>",
                     para.c_str(), para.c_str(), tStr);
            html += fBuf;
          }
        } else {
          snprintf(fBuf, sizeof(fBuf),
                   "<form action='/get'><label>%s</label>"
                   "<input type='text' value='%s' disabled/></p></form>",
                   para.c_str(), tStr);
          html += fBuf;
        }
      }
    }
    html += cssH1line;
    html += "</p>";
    return html;
  }
  case 7:
  {
    // LED enable/disable options are available as dropdowns under Device Configurations (case 6).
    // Keep this index reserved so the remaining streamed sections retain their current numbering.
    return "";
  }
  case 8:
  {
    String html = "<h1>Live Device Logs</h1>"
                  "<div class='card'>"
                  "<div class='terminal-box' id='live_logs_console'>Loading logs...</div>"
                  "<div style='display:flex;flex-wrap:wrap;gap:8px;margin:10px 0;'>"
                  "<input id='log_search' type='search' placeholder='Search log text...' oninput='renderLogs()' style='padding:7px;min-width:200px;border:1px solid #ccc;border-radius:4px;'>"
                  "<select id='log_filter' onchange='renderLogs()' style='padding:7px;border:1px solid #ccc;border-radius:4px;'>"
                  "<option value='all'>All logs</option><option value='rfid'>RFID / EPC</option><option value='wifi'>Wi-Fi / NTP</option><option value='push'>HTTP Push / Queue</option><option value='errors'>Warnings / Errors</option>"
                  "</select>"
                  "<button id='log_pause_btn' onclick='toggleAutoRefresh()' style='background:#555;'>RESUME AUTO-REFRESH</button>"
                  "</div>"
                  "<div style='margin-top:10px;'>"
                  "<button onclick=\"fetchLogs(true)\" style='margin-right:8px;'>REFRESH LOGS</button>"
                  "<a href='/logs' style='display:inline-block; background-color:#00563c; color:white; padding:6px 14px; text-decoration:none; border-radius:5px; font-weight:bold; font-size:13px;'>FULL SCREEN LOGS</a>"
                  "<a href='/download-logs' style='display:inline-block; background-color:#444; color:white; padding:6px 14px; text-decoration:none; border-radius:5px; font-weight:bold; font-size:13px; margin-left:8px;'>DOWNLOAD ALL 7 DAYS LOGS</a>"
                  "<a href='/daily-logs' style='display:inline-block;background:#00563c;color:white;padding:6px 14px;text-decoration:none;border-radius:5px;font-weight:bold;font-size:13px;margin-left:8px;'>DAILY LOG DOWNLOADS</a>"
                  ""
                  "</div>"
                  "</div>";

    html += R"LOGJS(<script>
var allLogText = '';
var autoRefreshEnabled = false;
function renderLogs() {
  var el = document.getElementById('live_logs_console');
  if (!el) return;
  var searchBox = document.getElementById('log_search');
  var filterBox = document.getElementById('log_filter');
  var query = searchBox ? searchBox.value.trim().toLowerCase() : '';
  var category = filterBox ? filterBox.value : 'all';
  var lines = allLogText.split(/\r?\n/);
  var filtered = lines.filter(function(line) {
    var low = line.toLowerCase();
    var categoryMatch = true;
    if (category === 'rfid') categoryMatch = /rfid|tag_read|epc|reader/.test(low);
    else if (category === 'wifi') categoryMatch = /wifi|wi-fi|network|ntp|ssid|rssi/.test(low);
    else if (category === 'push') categoryMatch = /http_push|queue|sync|push successful|push failed/.test(low);
    else if (category === 'errors') categoryMatch = /^\s*[ew]\s*\(|\berror\b|\bfailed\b|\bwarning\b|\bwarn\b|panic|watchdog|dropped/.test(low);
    return categoryMatch && (!query || low.indexOf(query) !== -1);
  });
  var wasAtBottom = (el.scrollHeight - el.clientHeight <= el.scrollTop + 40);
  el.innerText = filtered.length ? filtered.join('\n') : 'No log entries match the current filter.';
  if (wasAtBottom) el.scrollTop = el.scrollHeight;
}
function fetchLogs(force) {
  if (!autoRefreshEnabled && !force) return;
  fetch('/esplogs?ts=' + Date.now(), {cache: 'no-store'})
    .then(function(response) {
      if (!response.ok) throw new Error('HTTP ' + response.status);
      return response.text();
    })
    .then(function(data) {
      allLogText = data || '';
      renderLogs();
    })
    .catch(function(error) {
      var el = document.getElementById('live_logs_console');
      if (el && !allLogText) el.innerText = 'Unable to load live logs. Check device connectivity and press REFRESH LOGS.';
      console.error('Logs fetch failed:', error);
    });
}
function toggleAutoRefresh() {
  autoRefreshEnabled = !autoRefreshEnabled;
  var button = document.getElementById('log_pause_btn');
  if (button) button.innerText = autoRefreshEnabled ? 'PAUSE AUTO-REFRESH' : 'RESUME AUTO-REFRESH';
  if (autoRefreshEnabled) fetchLogs(true);
}
setInterval(function() { fetchLogs(false); }, 10000);
fetchLogs(true);
</script>)LOGJS";

    html += cssH1line;
    html += "</p>";
    return html;
  }
  case 9:
  {
    String html = "<form action='/get'><label>Refresh Page</label>"
                  "<button name='REFRESH' value='REFRESH' type='submit'>REFRESH</button></form>";
    html += cssH1line;
    html += "</p>";

    html += "<form action='/get'><label>Reset Device</label>"
            "<button name='RESET' value='RESET' type='submit'>RESET</button></form>";
    html += cssH1line;
    html += "</p>";

    html += "<form action='/clear_queue' method='POST'><label>Clear Tag Queue</label>"
            "<button style='background-color: #a00000; width:150px;' type='submit'>CLEAR QUEUE</button></form>";
    html += cssH1line;
    html += "</p>";

#ifdef ENABLE_REMOTE_LOG
    html += cssButton("/logs", "Device Logs");
    html += cssH1line;
    html += "</p>";
#endif

    html += "</body></html>";
    return html;
  }
  default:
    return "";
  }
}

void sendConfigPage(AsyncWebServerRequest *request)
{
  struct PageStreamState {
    int currentSection = 0;
    String currentChunk = "";
    size_t chunkSent = 0;
    bool duplicateSettingsSent = false;
    String finalClosingTags = "";
  };

  auto state = std::make_shared<PageStreamState>();

  request->sendChunked("text/html", [state](uint8_t *buffer, size_t maxLen, size_t index) -> size_t {
    (void)index;
    if (!buffer || maxLen == 0) return 0;

    while (state->currentSection < TOTAL_CONFIG_SECTIONS || state->chunkSent < state->currentChunk.length() || !state->duplicateSettingsSent) {
      if (state->chunkSent >= state->currentChunk.length()) {
        if (state->currentSection >= TOTAL_CONFIG_SECTIONS) {
          if (state->duplicateSettingsSent) return 0;
          state->duplicateSettingsSent = true;
          state->currentChunk =
              String("<section style='margin:18px 0;padding:16px;border:1px solid #ccc;border-radius:8px;background:#fff;'>") +
              String("<h2 style='font-size:18px;margin-top:0;'>Duplicate EPC Read Interval</h2>") +
              String("<p>Choose how long the same EPC is suppressed after an accepted read. Enter 0 to allow repeated reads immediately.</p>") +
              String("<form action='/duplicate_interval' method='POST'>") +
              String("<label for='interval_seconds'>Interval (seconds; 0 to 86400): </label>") +
              String("<input id='interval_seconds' name='interval_seconds' type='number' min='0' max='86400' step='1' required style='width:120px;padding:8px;' value='") +
              String(rfid_reader_get_duplicate_interval_seconds()) +
              String("'> <button type='submit' style='padding:8px 14px;'>Save interval</button></form>") +
              String("<small>Examples: 60 = 1 minute, 75 = 75 seconds, 120 = 2 minutes.</small></section>") +
              state->finalClosingTags;
        } else {
          state->currentChunk = getConfigPageSection(state->currentSection++);
          // If the final generated section closes the document, move those tags
          // after our added settings so the new form stays inside <body>.
          if (state->currentSection >= TOTAL_CONFIG_SECTIONS) {
            int closingAt = state->currentChunk.lastIndexOf("</body>");
            if (closingAt < 0) closingAt = state->currentChunk.lastIndexOf("</html>");
            if (closingAt >= 0) {
              state->finalClosingTags = state->currentChunk.substring(closingAt);
              state->currentChunk.remove(closingAt);
            }
          }
        }
        state->chunkSent = 0;
        if (state->currentChunk.length() == 0) {
          continue;
        }
      }

      size_t remaining = state->currentChunk.length() - state->chunkSent;
      size_t toSend = (remaining < maxLen) ? remaining : maxLen;
      memcpy(buffer, state->currentChunk.c_str() + state->chunkSent, toSend);
      state->chunkSent += toSend;
      return toSend;
    }
    return 0;
  });
}

String generateHTML()
{
  return "";
}


/**************************************************************************************************************************************************/

String ControlPage()
{
  String CHTML = " \
      <!DOCTYPE html> \
      <html> \
      <head> \
          <style> \
              body { \
                  font-family: Arial, sans-serif; \
                  background-color: #f0f0f0; \
              } \
              h1 { \
                  font-size: 120%; \
                  text-align:left; \
              } \
              button { \
              border-radius: 5px; \
              height: 25px; \
              cursor: pointer; \
              transition: background-color 0.3s ease; \
              } \
          </style> \
      </head> \
      <body> \
      <h1>Relay & AC Control</h1>";
  CHTML += cssH1line + "</p>";

  /******************************************************************************************************************************/

  /* LED Control */

  CHTML += "<h1>LED Control</h1></p>";
  CHTML += " \
      <form action='/control' method='POST'> \
      <button name='GREEN' button style='color:green' value='ON' type='submit'>GREEN ON</button> \
      <button name='GREEN' button style='color:red' value='OFF' type='submit'>GREEN OFF</button><br><br> \
      <button name='RED' button style='color:green' value='ON' type='submit'>RED ON</button> \
      <button name='RED' button style='color:red' value='OFF' type='submit'>RED OFF</button> <br><br>\
      </form>";
  CHTML += cssH1line + "</p>";

  /******************************************************************************************************************************/

  /* Input Output Control/Status */
  CHTML += "<h1>Input Status and Output Control</h1></p>";

  CHTML += "<form>";

  for (int inp = 0; inp < MAX_INPUT; inp++)
  {
    String input = "";
    String colour = "";
    if (IN_Pin[inp].current == 0)
    {
      input = String(IN_Pin[inp].inname) + " LOW ";
      colour = "GREEN";
    }
    else if (IN_Pin[inp].current == 1)
    {
      input = String(IN_Pin[inp].inname) + " HIGH ";
      colour = "RED";
    }
    CHTML += "<label name=" + input + "label style=color:" + colour + ">" + input + "</label>";
  }
  CHTML += "</form><br><br><form action='/control' method='POST'>";
  // for (int out = 0; out < MAX_OUTPUT; out++)
  // {
  //   CHTML += "<button name=" + OutRelay[out].oname + " button style=color:green value='ON' type='submit'>" + OutRelay[out].oname + " ON" + "</button>";
  //   CHTML += "<button name=" + OutRelay[out].oname + " button style=color:red value='OFF' type='submit'>" + OutRelay[out].oname + " OFF" + "</button><br><br>";
  // }

  CHTML += "</form>";

  CHTML += cssH1line + "</p>";

  /******************************************************************************************************************************/

  /* AC Models control */

  // CHTML += "<h1>AC Control</h1></p>";

  // CHTML += "<form action='/control' method='POST'>";

  // // Dropdown for AC models
  // CHTML += "<label for='acmodel' style='font-weight:bold; padding-right:20px;'>Select AC Model:</label>";
  // CHTML += "<select name='acmodel' id='acmodel' id='acmode' style='width:250px; height:30px; border-radius:5px; font-weight:bold; cursor:pointer; background-color: #00563c; color:white; text-align:center;'>";
  // CHTML += "<option selected='' disabled></option>";
  // for (int i = 0; i < MAX_AC_MODELS; i++)
  // {
  //   CHTML += "<option value='" + String(ACModels[i].acmodel) + "'>" + String(i) + " - " + String(ACModels[i].acmodel) + "</option>";
  // }
  // CHTML += "</select><br><br>";

  // // Dropdown for Mode
  // CHTML += "<label for='acmode' style='font-weight:bold; padding-right:20px;'>Set Mode:       </label>";
  // CHTML += "<select name='acmode' id='acmode' style='width:250px; height:30px; border-radius:5px; font-weight:bold; cursor:pointer; background-color: #00563c; color:white; text-align:center;'>";
  // CHTML += "<option selected='' disabled></option>";
  // CHTML += "<option value='0'>AUTO</option>";
  // CHTML += "<option value='1'>COOL</option>";
  // CHTML += "<option value='2'>DRY</option>";
  // CHTML += "<option value='3'>FAN</option>";
  // CHTML += "</select><br><br>";

  // // Dropdown for Fan Speed
  // CHTML += "<label for='fspeed' style='font-weight:bold; padding-right:20px;'>Set Fan Speed:  </label>";
  // CHTML += "<select name='fspeed' id='fspeed' style='width:250px; height:30px; border-radius:5px; font-weight:bold; cursor:pointer; background-color: #00563c; color:white; text-align:center;'>";
  // CHTML += "<option selected='' disabled></option>";
  // CHTML += "<option value='0'>MIN</option>";
  // CHTML += "<option value='1'>MED</option>";
  // CHTML += "<option value='2'>MAX</option>";
  // CHTML += "<option value='3'>AUTO</option>";
  // CHTML += "</select><br><br>";

  // // Dropdown for Temperature
  // CHTML += "<label for='actemp' style='font-weight:bold; padding-right:20px;'>Set Temperature:</label>";
  // CHTML += "<select name='actemp' id='actemp' style='width:250px; height:30px; border-radius:5px; font-weight:bold; cursor:pointer; background-color: #00563c; color:white; text-align:center;'>";
  // CHTML += "<option selected='' disabled></option>";
  // for (int i = 17; i < 30; i++)
  // {
  //   CHTML += "<option value'" + String(i) + "'>" + String(i) + "</option>";
  // }
  // CHTML += "</select><br><br>";

  // // Dropdown for Swing
  // CHTML += "<label for='fswing' style='font-weight:bold; padding-right:20px;'>Set Swing:  </label>";
  // CHTML += "<select name='fswing' id='fswing' style='width:250px; height:30px; border-radius:5px; font-weight:bold; cursor:pointer; background-color: #00563c; color:white; text-align:center;'>";
  // CHTML += "<option selected='' disabled></option>";
  // CHTML += "<option value='1'>ON</option>";
  // CHTML += "<option value='0'>OFF</option>";
  // CHTML += "</select><br><br>";

  // // Dropdown for ON/OFF
  // CHTML += "<label for='acstate' style='font-weight:bold; padding-right:20px;'>Set State:      </label>";
  // CHTML += "<select name='acstate' id='acstate' style='width:250px; height:30px; border-radius:5px; font-weight:bold; cursor:pointer; background-color: #00563c; color:white; text-align:center;'>";
  // CHTML += "<option selected='' disabled></option>";
  // CHTML += "<option value='1'>ON</option>";
  // CHTML += "<option value='0'>OFF</option>";
  // CHTML += "</select><br><br>";

  // CHTML += "<button type='submit' id='acmode' style='width:100px; height:40px; border-radius:5px; font-weight:bold; cursor:pointer; background-color: #00563c; color:white; text-align:center;'>Submit</button>";

  // CHTML += "</form>";

  // CHTML += cssH1line + "</p>";

  /******************************************************************************************************************************/

  /* Return to Config Page  */

  CHTML += "<h1>Return to Configuration Page</h1></p>";

  CHTML += cssButton("/config", "Configuration Page");

  CHTML += "</form></body></html>";

  return (CHTML);
}

/**************************************************************************************************************************************************/

String responseMessage = "Press Command Button to Begin";

String ReceiverPage()
{
  String recvHTML = "\
  <!DOCTYPE HTML>\
  <html>\
  <head>\
  <title>IR Receiver Transmitter Page</title>\
  <meta name='viewport' content='width=device-width, initial-scale=1'>\
  <style>\
  body { \
    font-family: Arial, sans-serif; \
    background-color: #f0f0f0; \
        }\
  div {\
    margin-bottom: 10px;\
    } \
  h1 {\
    font-size: 120%; \
    text-align:left;\
    }\
  label {\
  display: inline-block;\
  width: 170px;\
  text-align: left;\
    } \
  input {\
    display: inline-block;\
    width: 150px;\
    text-align: center;\
    } \
  button {\
    display: inline-block;\
    text-align: center;\
    font-weight: bold;\
    width: 150px; \
    padding: 5px; \
    border-radius: \
    5px; \
    margin-right: 10px;\
    background-color: #00563c; \
    color: white; \
    cursor: pointer; \
    transition: background-color 0.3s ease; \
    }\
  button:hover { \
    background-color: #45a049; \
    } \
  </style>";

  recvHTML += "<script>\
    function sendCommand(command) {\
      fetch('/recv_command',\
              {\
                method: 'POST',\
                headers: {\
                'Content-Type': 'application/x-www-form-urlencoded'\
              },\
                body: 'message='+command\
          })\
          .then(response => response.text())\
          .then(data => {\
                  document.getElementById('statusLabel').innerText = data\
                })\
          .catch(error => console.error('Error:', error));\
        }\
    function testCommand(command) {\
      fetch('/send_command',\
              {\
                method: 'POST',\
                headers: {\
                'Content-Type': 'application/x-www-form-urlencoded'\
              },\
                body: 'message='+command\
          })\
          .then(response => response.text())\
          .then(data => {\
                  document.getElementById('statusLabel').innerText = data\
                })\
          .catch(error => console.error('Error:', error));\
        }\
    function saveCommand(command) {\
      fetch('/save_command',\
              {\
                method: 'POST',\
                headers: {\
                'Content-Type': 'application/x-www-form-urlencoded'\
              },\
                body: 'message='+command\
          })\
          .then(response => response.text())\
          .then(data => {\
                  document.getElementById('statusLabel').innerText = data\
                })\
          .catch(error => console.error('Error:', error));\
        }\
    function updateLabel() {\
      fetch('/get_flag_state')\
      .then(response => response.text())\
      .then(data => {\
              document.getElementById('statusLabel').innerText = data;\
            })\
      .catch(error => console.error('Error:', error));\
      }\
  updateLabel();\
  setInterval(updateLabel, 1000)</script></head>";

  recvHTML += "<body><h2>IR Configuration Page</h2>";
  recvHTML += "<h1>Welcome to the IR Receiver Transmitter Page!</h1>";
  recvHTML += "<label>Status: </label><label class='labelClass' id='statusLabel' style='display: inline-block; width:500px; margin: 10px;' for='input2'>" + responseMessage + "</label><br>";
  recvHTML += cssH1line;

  // for (int i = 0; i < MAX_IR_COMMANDS; i++)
  // {
  //   recvHTML += "<button onclick=\"sendCommand('" + ACCommand[i].commName + "')\">" + ACCommand[i].commName + "</button>";

  //   recvHTML += "<button onclick=\"saveCommand('" + ACCommand[i].commName + "')\" type=\"button\">Save</button>";

  //   recvHTML += "<button onclick=\"testCommand('" + ACCommand[i].commName + "')\" type=\"button\">Test</button><br>";
  //   recvHTML += cssH1line + "</p>";
  // }

  recvHTML += cssButton("/file", "Save File");

  recvHTML += cssButton("/download", "Download File");

  recvHTML += "<br><br>";

  recvHTML += cssH1line + "</p>";

  recvHTML += "<h1>Return to Configuration Page</h1></p>";

  recvHTML += cssButton("/config", "Configuration Page");

  recvHTML += "</body></html>";
  return recvHTML;
}

String formatSerialNumber(uint64_t serial)
{
  char serialStr[24];
  snprintf(serialStr, sizeof(serialStr), "%llu", serial);
  return String(serialStr);
}








#ifdef ENABLE_REMOTE_LOG
String generateLogHTML()
{
  String HTML = "\
          <!DOCTYPE html>\
          <html>\
          <head>\
          <title></title>\
          <style>\
              body {\
                  font-family: Arial, sans-serif;\
                  background-color: #f0f0f0;\
              }\
              .container { \
              margin: auto; \
              width: 50%; \
              background-color: white; \
              padding: 20px; \
              border-radius: 10px; \
              box-shadow: 0px 0px 10px 0px rgba(0, 0, 0, 0.1); \
          } \
          </style>\
          <script>\
            function updateLabel()\
              {\
                fetch('/esplogs')\
                    .then(response => response.text())\
                    .then(data => {\
                        document.getElementById('label').innerHTML = data.replace(/\\n/g, '<br>');\
                    })\
                    .catch(error => console.error('Error:', error));\
              }\
            setInterval(updateLabel, 1000); \
      </script>\
      </head>\
      <body>\
      <div class='container'> \
      <label id = 'label'> Loading...</label>\
      </div>\
      </body>\
      </html>\
      ";
  return HTML;
}
#endif
void SetupHTTPServer()
{
  configPageRoutes();
  controlPageRoutes();
  receiverPageRoutes();
 

  /**************************************************************************************************************************/

  /*  HOME PAGE on Port 80  */
  Asy_server.on("/", HTTP_GET, [](AsyncWebServerRequest *request)
  {
    ESP_LOGI(TAG, "Port 80: Serving config for GET / from %s", request->client()->remoteIP().toString().c_str());
    sendConfigPage(request);
  });

#ifdef ENABLE_REMOTE_LOG
  logRoutes();
#endif

  // Captive Portal Endpoints for Android, iOS, Windows
  Asy_server.on("/generate_204", HTTP_GET, [](AsyncWebServerRequest *request) {
    ESP_LOGI(TAG, "Captive portal probe %s from %s", request->url().c_str(), request->client()->remoteIP().toString().c_str());
    sendConfigPage(request);
  });
  Asy_server.on("/gen_204", HTTP_GET, [](AsyncWebServerRequest *request) {
    ESP_LOGI(TAG, "Captive portal probe %s from %s", request->url().c_str(), request->client()->remoteIP().toString().c_str());
    sendConfigPage(request);
  });
  Asy_server.on("/hotspot-detect.html", HTTP_GET, [](AsyncWebServerRequest *request) {
    ESP_LOGI(TAG, "Captive portal probe %s from %s", request->url().c_str(), request->client()->remoteIP().toString().c_str());
    sendConfigPage(request);
  });
  Asy_server.on("/ncsi.txt", HTTP_GET, [](AsyncWebServerRequest *request) {
    ESP_LOGI(TAG, "Captive portal probe %s from %s", request->url().c_str(), request->client()->remoteIP().toString().c_str());
    sendConfigPage(request);
  });
  Asy_server.on("/connecttest.txt", HTTP_GET, [](AsyncWebServerRequest *request) {
    ESP_LOGI(TAG, "Captive portal probe %s from %s", request->url().c_str(), request->client()->remoteIP().toString().c_str());
    sendConfigPage(request);
  });

  Asy_server.on("/favicon.ico", HTTP_GET, [](AsyncWebServerRequest *request) {
    request->send(204);
  });

  Asy_server.onNotFound([](AsyncWebServerRequest *request)
  {
    ESP_LOGI(TAG, "Port 80 NotFound: %s from %s -> serving config", request->url().c_str(), request->client()->remoteIP().toString().c_str());
    sendConfigPage(request);
  });

  Asy_server.begin();

  // Secondary Port 8080 server for backwards compatibility
  Asy_server_8080.on("/", HTTP_GET, [](AsyncWebServerRequest *request)
  {
    ESP_LOGI(TAG, "Port 8080: Serving config for GET / from %s", request->client()->remoteIP().toString().c_str());
    sendConfigPage(request);
  });
  Asy_server_8080.on("/config", HTTP_GET, [](AsyncWebServerRequest *request)
  {
    ESP_LOGI(TAG, "Port 8080: Serving /config to %s", request->client()->remoteIP().toString().c_str());
    sendConfigPage(request);
  });
  auto telemetryHandler = [](AsyncWebServerRequest *request)
  {
    rfid_telemetry_t telem = rfid_reader_get_telemetry();
    bool reader_conn = rfid_reader_is_connected();
    bool wifi_conn = (WiFi.status() == WL_CONNECTED);
    int wifi_rssi = rssi_network_strenght_dBm;
    size_t queue_cnt = http_push_get_queue_count();

    rfid_recent_tag_t recent[RFID_RECENT_TAGS_MAX];
    size_t recent_cnt = rfid_reader_get_recent_tags(recent, RFID_RECENT_TAGS_MAX);
    const char *recent_epcs[RFID_RECENT_TAGS_MAX] = {};
    uint32_t recent_queue_positions[RFID_RECENT_TAGS_MAX] = {};
    for (size_t i = 0; i < recent_cnt; ++i) recent_epcs[i] = recent[i].epc;
    uint8_t recent_pushed[RFID_RECENT_TAGS_MAX] = {};
    http_push_get_epc_pushed_statuses(recent_epcs, recent_cnt, recent_pushed);
    for (size_t i = 0; i < recent_cnt; ++i) {
      if (recent_pushed[i]) recent_epcs[i] = nullptr;
    }
    http_push_get_epc_queue_positions(recent_epcs, recent_cnt, recent_queue_positions);

    String json = "{";
    json += "\"connected\":" + String(reader_conn ? "true" : "false") + ",";
    json += "\"total_scanned\":" + String(telem.total_scanned_count) + ",";
    json += "\"unique_scanned\":" + String(telem.unique_scanned_count) + ",";
    json += "\"queue_count\":" + String(queue_cnt) + ",";
    json += "\"wifi_connected\":" + String(wifi_conn ? "true" : "false") + ",";
    json += "\"wifi_ssid\":\"" + String(wifi_conn ? WiFi.SSID().c_str() : MyConf.E_SSID) + "\",";
    json += "\"wifi_ip\":\"" + String(wifi_conn ? WiFi.localIP().toString().c_str() : "0.0.0.0") + "\",";
    json += "\"wifi_rssi\":" + String(wifi_rssi) + ",";
    json += "\"last_epc\":\"" + String(telem.last_scanned_epc) + "\",";
    json += "\"last_time\":\"" + String(telem.last_scanned_time) + "\",";
    json += "\"recent_tags\":[";
    for (size_t i = 0; i < recent_cnt; i++) {
      if (i > 0) json += ",";
      json += "{\"epc\":\"" + String(recent[i].epc) + "\",";
      json += "\"time\":\"" + String(recent[i].time) + "\",";
      const char *status = recent_pushed[i] ? "PUSHED" : "IN_QUEUE";
      json += "\"queue_position\":" + String(recent_queue_positions[i]) + ",";
      json += "\"queue_status\":\"" + String(status) + "\"}";
    }
    json += "]}";
    request->send(200, "application/json", json);
  };
  Asy_server.on("/api/telemetry", HTTP_GET, telemetryHandler);
  Asy_server_8080.on("/api/telemetry", HTTP_GET, telemetryHandler);
  // Favicon is not a configuration page; answer without rendering HTML.
  Asy_server_8080.on("/favicon.ico", HTTP_GET, [](AsyncWebServerRequest *request) { request->send(204); });
  Asy_server_8080.onNotFound([](AsyncWebServerRequest *request)
  {
    ESP_LOGI(TAG, "Port 8080 NotFound: %s from %s -> serving config", request->url().c_str(), request->client()->remoteIP().toString().c_str());
    sendConfigPage(request);
  });
  Asy_server_8080.begin();

  ESP_LOGI(TAG, "Async Servers Setup complete (Port 80 & Port 8080 active)");
}

#ifdef ENABLE_REMOTE_LOG
void logRoutes()
{

  // Setup the web server route for logs
  Asy_server.on("/logs", HTTP_GET, [](AsyncWebServerRequest *request)
                { 
                  // request->send(200, "text/plain", log_buffer);
                  request->send(200, "text/html", generateLogHTML()); });
  Asy_server.on("/esplogs", HTTP_GET, [](AsyncWebServerRequest *request)
                { request->send(200, "text/plain", log_buffer); });
  Asy_server.on("/download-logs", HTTP_GET, [](AsyncWebServerRequest *request)
  {
    handle_persistent_log_download(request);
  });

  Asy_server.on("/daily-logs", HTTP_GET, [](AsyncWebServerRequest *request)
  {
    ESP_LOGI(TAG, "DAILY_LOG_DIAG: opened daily log list");
    handle_daily_log_list(request);
    ESP_LOGI(TAG, "DAILY_LOG_DIAG: daily log list handler returned");
  });

  Asy_server.on("/download-day", HTTP_GET, [](AsyncWebServerRequest *request)
  {
    ESP_LOGI(TAG, "DAILY_LOG_DIAG: requested individual log download");
    handle_one_day_log_download(request);
    ESP_LOGI(TAG, "DAILY_LOG_DIAG: download handler returned");
  });


  // Mirror log routes for pages opened on port 8080.
  Asy_server_8080.on("/logs", HTTP_GET, [](AsyncWebServerRequest *request)
  { request->send(200, "text/html", generateLogHTML()); });
  Asy_server_8080.on("/esplogs", HTTP_GET, [](AsyncWebServerRequest *request)
  { request->send(200, "text/plain", log_buffer); });
  Asy_server_8080.on("/download-logs", HTTP_GET, [](AsyncWebServerRequest *request)
  { handle_persistent_log_download(request); });
  Asy_server_8080.on("/daily-logs", HTTP_GET, [](AsyncWebServerRequest *request)
  { handle_daily_log_list(request); });
  Asy_server_8080.on("/download-day", HTTP_GET, [](AsyncWebServerRequest *request)
  { handle_one_day_log_download(request); });
}
#endif

static bool validate_header_config(const char* header_cfg) {
    if (!header_cfg || !header_cfg[0]) return true;

    char temp[150];
    strncpy(temp, header_cfg, sizeof(temp) - 1);
    temp[sizeof(temp) - 1] = '\0';

    char* token = strtok(temp, ", \t\n\r");
    while (token != nullptr) {
        size_t len = strlen(token);
        if (len > 0) {
            if (len != 4) {
                return false;
            }
            for (size_t i = 0; i < len; i++) {
                if (!isxdigit((unsigned char)token[i])) {
                    return false;
                }
            }
        }
        token = strtok(nullptr, ", \t\n\r");
    }
    return true;
}

void configPageRoutes()
{
  static bool routes_registered = false;
  if (routes_registered)
  {
    return;
  }
  routes_registered = true;


  Asy_server.on("/api/telemetry", HTTP_GET, [](AsyncWebServerRequest *request)
  {
    rfid_telemetry_t telem = rfid_reader_get_telemetry();
    bool reader_conn = rfid_reader_is_connected();
    bool wifi_conn = (WiFi.status() == WL_CONNECTED);
    int wifi_rssi = rssi_network_strenght_dBm;
    size_t queue_cnt = http_push_get_queue_count();

    rfid_recent_tag_t recent[RFID_RECENT_TAGS_MAX];
    size_t recent_cnt = rfid_reader_get_recent_tags(recent, RFID_RECENT_TAGS_MAX);
    const char *recent_epcs[RFID_RECENT_TAGS_MAX] = {};
    uint32_t recent_queue_positions[RFID_RECENT_TAGS_MAX] = {};
    for (size_t i = 0; i < recent_cnt; ++i) recent_epcs[i] = recent[i].epc;
    uint8_t recent_pushed[RFID_RECENT_TAGS_MAX] = {};
    http_push_get_epc_pushed_statuses(recent_epcs, recent_cnt, recent_pushed);
    for (size_t i = 0; i < recent_cnt; ++i) {
      if (recent_pushed[i]) recent_epcs[i] = nullptr;
    }
    http_push_get_epc_queue_positions(recent_epcs, recent_cnt, recent_queue_positions);

    String json = "{";
    json += "\"connected\":" + String(reader_conn ? "true" : "false") + ",";
    json += "\"total_scanned\":" + String(telem.total_scanned_count) + ",";
    json += "\"unique_scanned\":" + String(telem.unique_scanned_count) + ",";
    json += "\"queue_count\":" + String(queue_cnt) + ",";
    json += "\"wifi_connected\":" + String(wifi_conn ? "true" : "false") + ",";
    json += "\"wifi_ssid\":\"" + String(wifi_conn ? WiFi.SSID().c_str() : MyConf.E_SSID) + "\",";
    json += "\"wifi_ip\":\"" + String(wifi_conn ? WiFi.localIP().toString().c_str() : "0.0.0.0") + "\",";
    json += "\"wifi_rssi\":" + String(wifi_rssi) + ",";
    json += "\"last_epc\":\"" + String(telem.last_scanned_epc) + "\",";
    json += "\"last_time\":\"" + String(telem.last_scanned_time) + "\",";
    json += "\"recent_tags\":[";
    for (size_t i = 0; i < recent_cnt; i++) {
      if (i > 0) json += ",";
      json += "{\"epc\":\"" + String(recent[i].epc) + "\",";
      json += "\"time\":\"" + String(recent[i].time) + "\",";
      const char *status = recent_pushed[i] ? "PUSHED" : "IN_QUEUE";
      json += "\"queue_position\":" + String(recent_queue_positions[i]) + ",";
      json += "\"queue_status\":\"" + String(status) + "\"}";
    }
    json += "]}";
    request->send(200, "application/json", json);
  });

  Asy_server.on("/config", HTTP_GET, [](AsyncWebServerRequest *request)
  {
    ESP_LOGI(TAG, "Port 80: Serving /config to %s", request->client()->remoteIP().toString().c_str());
    sendConfigPage(request);
  });

  Asy_server.on("/clear_queue", HTTP_GET, [](AsyncWebServerRequest *request)
  {
    bool cleared = http_push_clear_queue();
    request->send(200, "text/html", indexPage("Clear Queue", cleared ? "Queue cleared successfully (0 EPCs remaining)." : "Failed to clear queue.", "Return to Config Page", "/config"));
  });

  Asy_server.on("/clear_queue", HTTP_POST, [](AsyncWebServerRequest *request)
  {
    bool cleared = http_push_clear_queue();
    request->send(200, "text/html", indexPage("Clear Queue", cleared ? "Queue cleared successfully (0 EPCs remaining)." : "Failed to clear queue.", "Return to Config Page", "/config"));
  });

  auto handle_wifi_connect = [](AsyncWebServerRequest *request) {
    String action = "";
    if (request->hasParam("action", true)) action = request->getParam("action", true)->value();
    else if (request->hasParam("action")) action = request->getParam("action")->value();

    if (action == "new") {
      String ssid = "";
      String pass = "";
      int dhcp = 1;

      if (request->hasParam("ssid", true)) ssid = request->getParam("ssid", true)->value();
      else if (request->hasParam("ssid")) ssid = request->getParam("ssid")->value();

      if (request->hasParam("pass", true)) pass = request->getParam("pass", true)->value();
      else if (request->hasParam("pass")) pass = request->getParam("pass")->value();

      if (request->hasParam("dhcp", true)) dhcp = request->getParam("dhcp", true)->value().toInt();
      else if (request->hasParam("dhcp")) dhcp = request->getParam("dhcp")->value().toInt();

      ssid.trim();
      pass.trim();

      if (ssid.length() == 0) {
        request->send(200, "text/html", indexPage("Wi-Fi Error", "SSID cannot be blank!", "Return to Config", "/config"));
        return;
      }

      strncpy(MyConf.E_SSID, ssid.c_str(), sizeof(MyConf.E_SSID) - 1);
      MyConf.E_SSID[sizeof(MyConf.E_SSID) - 1] = '\0';

      strncpy(MyConf.E_WPSWD, pass.c_str(), sizeof(MyConf.E_WPSWD) - 1);
      MyConf.E_WPSWD[sizeof(MyConf.E_WPSWD) - 1] = '\0';

      MyConf.E_DHCP = dhcp;
      writeEEPROM(0, sizeof(MyConf), (char *)&MyConf);

      ESP_LOGI(TAG, "Saved new Wi-Fi credentials to EEPROM: %s", MyConf.E_SSID);

      if (!schedule_wifi_connect_task(
              MyConf.E_SSID, MyConf.E_WPSWD, MyConf.E_DHCP)) {
          request->send(503, "text/html",
              indexPage("Wi-Fi Error",
                  "Could not start the connection task. Please retry.",
                  "Return to Config Page", "/config"));
          return;
      }

      uint32_t q = http_push_get_queue_count();
      String msg = "New Wi-Fi saved to EEPROM. Connecting to '" + ssid + "'... Pending queue of " + String(q) + " tags will automatically sync to cloud once connected.";
      request->send(200, "text/html", indexPage("Wi-Fi Connecting", msg, "Return to Config Page", "/config"));
    } else {
      // Connect to stored Wi-Fi
      ESP_LOGI(TAG, "Forcing connection to stored Wi-Fi: %s", MyConf.E_SSID);
      // Avoid restarting an in-progress connection attempt.
      if (wifi_obj.is_force_reconnect_requested()) {
          request->send(200, "text/html",
              indexPage("Wi-Fi Connecting",
                  "A Wi-Fi connection attempt is already in progress.",
                  "Return to Config Page", "/config"));
          return;
      }

      if (!schedule_wifi_connect_task(
              MyConf.E_SSID, MyConf.E_WPSWD, MyConf.E_DHCP)) {
          request->send(503, "text/html",
              indexPage("Wi-Fi Error",
                  "Could not start the connection task. Please retry.",
                  "Return to Config Page", "/config"));
          return;
      }

      uint32_t q = http_push_get_queue_count();
      String msg = "Connecting to stored Wi-Fi '" + String(MyConf.E_SSID) + "'... Pending queue of " + String(q) + " tags will automatically sync to cloud once connected.";
      request->send(200, "text/html", indexPage("Wi-Fi Connecting", msg, "Return to Config Page", "/config"));
    }
  };

  auto handle_sync_now = [](AsyncWebServerRequest *request) {
    uint32_t q = http_push_get_queue_count();
    if (WiFi.status() == WL_CONNECTED) {
      http_push_notify_reconnect();
      String msg = "Cloud synchronization triggered! Queue of " + String(q) + " tags is syncing to the cloud URL.";
      request->send(200, "text/html", indexPage("Cloud Syncing", msg, "Return to Config Page", "/config"));
    } else {
      String msg = "Device is currently disconnected from Wi-Fi (" + String(q) + " tags pending in queue). Please use 'Connect to Store Wi-Fi' first.";
      request->send(200, "text/html", indexPage("Wi-Fi Offline", msg, "Return to Config Page", "/config"));
    }
  };

  Asy_server.on("/wifi_connect", HTTP_GET, handle_wifi_connect);
  Asy_server.on("/wifi_connect", HTTP_POST, handle_wifi_connect);
  Asy_server.on("/sync_now", HTTP_GET, handle_sync_now);
  Asy_server.on("/sync_now", HTTP_POST, handle_sync_now);

  Asy_server_8080.on("/wifi_connect", HTTP_GET, handle_wifi_connect);
  Asy_server_8080.on("/wifi_connect", HTTP_POST, handle_wifi_connect);
  Asy_server_8080.on("/sync_now", HTTP_GET, handle_sync_now);
  Asy_server_8080.on("/sync_now", HTTP_POST, handle_sync_now);

  auto handle_push_batch_size = [](AsyncWebServerRequest *request) {
    if (!request->hasParam("batch_size", true)) {
      request->send(400, "text/html",
          indexPage("Batch Size", "Missing batch size.", "Return to Configuration Page", "/config"));
      return;
    }

    uint32_t selected = (uint32_t)request->getParam("batch_size", true)->value().toInt();

    if (!http_push_set_batch_size(selected)) {
      request->send(400, "text/html",
          indexPage("Batch Size", "Invalid batch size or NVS save failed. Select 50 to 500 in steps of 50.",
                    "Return to Configuration Page", "/config"));
      return;
    }

    String message = "HTTP upload batch size saved: " + String(selected) +
                     " tags per request. The next upload batch will use this setting.";

    request->send(200, "text/html",
        indexPage("Batch Size Saved", message, "Return to Configuration Page", "/config"));
  };

  Asy_server.on("/push_batch_size", HTTP_POST, handle_push_batch_size);
  Asy_server_8080.on("/push_batch_size", HTTP_POST, handle_push_batch_size);


  auto handle_get_route_both_ports = [](AsyncWebServerRequest *request)
                {
    String inputMessage;
    String inputParam;
    byte i, received;
    received = 0;
    bool F_RefreshPage = 0;
    char a_s[150];
    for (i = 0; i < MAX_OTHER_PARA; i++) {
      if (request->hasParam(OtherSysPara[i].ParaName)) {
        received = 1;
        inputMessage = request->getParam(OtherSysPara[i].ParaName)->value();
        inputParam = OtherSysPara[i].ParaName;
        inputMessage.trim();
        inputMessage.toCharArray(a_s, sizeof(a_s));
        if (OtherSysPara[i].command == 48) { // MYCONF_HEADER_CFG_COMMAND = 48
          if (!validate_header_config(a_s)) {
            request->send(200, "text/html", indexPage("", "Error: Pls enter correct header (exactly 4 hex characters per prefix, e.g. 3036, 3035).", "Return to Config Page", "/config"));
            return;
          }
        }
        if (OtherSysPara[i].command == 9) { // MYCONF_ASPSWD_COMMAND = 9
          if (strlen(a_s) < 8) {
            request->send(200, "text/html", indexPage("", "Error: AP Password must be at least 8 characters long for WPA2 security.", "Return to Config Page", "/config"));
            return;
          }
        }
        if (OtherSysPara[i].command == MYCONF_RFID_POWER_COMMAND)
        {
          int power = atoi(a_s);
          if (power < 0 || power > 30) {
            request->send(200, "text/html", indexPage("", "Error: RFID power must be between 0 and 30.", "Return to Config Page", "/config"));
            return;
          }
          esp_err_t rfid_err = rfid_reader_set_power(static_cast<uint8_t>(power));
          if (rfid_err != ESP_OK) {
            request->send(200, "text/html", indexPage("", "Error: RFID reader did not accept the power setting.", "Return to Config Page", "/config"));
            return;
          }
        }
        if (OtherSysPara[i].command == MYCONF_RFID_WORK_MODE_COMMAND) {
          int work_mode = atoi(a_s);
          if (work_mode < 0 || work_mode > 1) {
            request->send(200, "text/html", indexPage("", "Error: RFID work mode must be 0 (answer) or 1 (active).", "Return to Config Page", "/config"));
            return;
          }
          esp_err_t rfid_err = rfid_reader_set_work_mode(static_cast<uint8_t>(work_mode));
          if (rfid_err != ESP_OK) {
            request->send(200, "text/html", indexPage("", "Error: RFID reader did not accept the work-mode setting.", "Return to Config Page", "/config"));
            return;
          }
        }
        if (OtherSysPara[i].command == MYCONF_READER_BUZZER_ENABLE_COMMAND) {
          int buzzer_en = atoi(a_s);
          if (buzzer_en != 0 && buzzer_en != 1) {
            request->send(200, "text/html", indexPage("", "Error: Reader Buzzer must be 0 (Disabled) or 1 (Enabled).", "Return to Config Page", "/config"));
            return;
          }
        }
        if (OtherSysPara[i].command == MYCONF_READER_TYPE_COMMAND) {
          int r_type = atoi(a_s);
          if (r_type < 0 || r_type > 1) {
            request->send(200, "text/html", indexPage("", "Error: Reader Type must be 0 (STR-02) or 1 (DR90X).", "Return to Config Page", "/config"));
            return;
          }
        }
        if (OtherSysPara[i].command == MYCONF_RSSI_THRESHOLD_COMMAND) {
          int threshold = atoi(a_s);
          if (threshold < -100 || threshold > -10) {
            request->send(200, "text/html", indexPage("", "Error: RSSI threshold must be between -100 and -10 dBm.", "Return to Config Page", "/config"));
            return;
          }
        }
        if(OtherSysPara[i].Settable == 1)
        {
          setParameter(i, a_s);
        }

        if (OtherSysPara[i].command == MYCONF_READER_TYPE_COMMAND)
        {
          // Do not switch the live USB reader from inside the web-request task.
          // Save the selected reader type and apply it on the next boot. This
          // avoids stopping/restarting the USB task while AsyncWebServer is
          // handling the configuration request.
          ESP_LOGI(TAG, "Reader Type set to %s; will apply after EEPROM save", a_s);
          F_ResetDevice = 2;
        }

        if (OtherSysPara[i].command == MYCONF_WIFI_LED_ENABLE_COMMAND)
        {
          led_apply_wifi_enable(MyConf.E_WIFI_LED_ENABLE != 0);
          if (MyConf.E_WIFI_LED_ENABLE != 0)
          {
            if (WiFi.status() == WL_CONNECTED)
            {
              GREEN.on();
              GREEN.OnTime = 0;
              GREEN.OffTime = 0;
            }
            else
            {
              GREEN.Blink(5, 5, 1);
            }
          }
        }
        else if (OtherSysPara[i].command == MYCONF_READER_LED_ENABLE_COMMAND)
        {
          led_apply_reader_enable(MyConf.E_READER_LED_ENABLE != 0);
          if (MyConf.E_READER_LED_ENABLE != 0 && rfid_reader_is_connected())
          {
            RED.on();
            RED.OnTime = 0;
            RED.OffTime = 0;
          }
        }
        else if (OtherSysPara[i].command == MYCONF_READER_BUZZER_ENABLE_COMMAND)
        {
          rfid_reader_set_buzzer_enable(MyConf.E_READER_BUZZER_ENABLE != 0);
        }

        C_SaveConfigHTTP = 1;
        ESP_LOGI(TAG, "Updating %s to %s", OtherSysPara[i].ParaName, a_s);
        break;
      }
    }

    if (!received) {
      if (request->hasParam("RESET")) {
        inputMessage = "No message sent -RESET_DEV";
        inputParam = "RESET_DEV";
        F_ResetDevice = 1;
        ESP_LOGI(TAG, "Resetting Device");
      }
      if (request->hasParam("REFRESH")) {
        inputMessage = "No message sent -REFRESH_DEV";
        inputParam = "REFRESH_DEV";
        F_RefreshPage = 1;
        ESP_LOGI(TAG, "Refreshing Config Page");
      } else {
        inputMessage = "No message sent";
        inputParam = "none";
        ESP_LOGE(TAG, "%s", inputMessage.c_str());
      }
    }
    if (F_RefreshPage == 0 && F_ResetDevice == 0) {
      request->send(200, "text/html", indexPage("", "Parameter: " + inputParam + " updated with value: " + inputMessage, "Return to Config Page", "/config"));
    } else if (F_RefreshPage == 1) {
      delay(50);
      request->redirect("/config");
    } else if (F_ResetDevice == 2) {

      request->send(200, "text/html",
                    indexPage("", "Reader Type saved. Device will restart...",
                              "Return to Home Page", "/"));
      // Do NOT restart here.
      // main.cpp waits until C_SaveConfigHTTP becomes 0 after EEPROM.commit().
    } else if (F_ResetDevice == 1) {

      request->send(200, "text/html",
                    indexPage("", "Resetting Device...",
                              "Return to Home Page", "/"));
      delay(1000);
      esp_restart();
    } };
  auto handle_duplicate_interval = [](AsyncWebServerRequest *request) {
    if (!request->hasParam("interval_seconds", true)) {
      request->send(400, "text/html", indexPage("Duplicate EPC Interval Error",
                    "Missing interval_seconds parameter.", "Return to Configuration Page", "/config"));
      return;
    }

    String value = request->getParam("interval_seconds", true)->value();
    value.trim();
    if (value.length() == 0 || value.length() > 5) {
      request->send(400, "text/html", indexPage("Duplicate EPC Interval Error",
                    "Enter an integer from 0 to 86400 seconds.", "Return to Configuration Page", "/config"));
      return;
    }
    for (size_t i = 0; i < value.length(); ++i) {
      if (value[i] < '0' || value[i] > '9') {
        request->send(400, "text/html", indexPage("Duplicate EPC Interval Error",
                      "Enter an integer from 0 to 86400 seconds.", "Return to Configuration Page", "/config"));
        return;
      }
    }

    const long parsed_seconds = value.toInt();
    if (parsed_seconds < 0 || parsed_seconds > 86400) {
      request->send(400, "text/html", indexPage("Duplicate EPC Interval Error",
                    "Interval must be between 0 and 86400 seconds.", "Return to Configuration Page", "/config"));
      return;
    }

    esp_err_t err = rfid_reader_set_duplicate_interval_seconds(static_cast<uint32_t>(parsed_seconds));
    if (err != ESP_OK) {
      request->send(500, "text/html", indexPage("Duplicate EPC Interval Error",
                    String("Could not persist the setting: ") + esp_err_to_name(err),
                    "Return to Configuration Page", "/config"));
      return;
    }

    String message = "Duplicate EPC read interval saved: " + String(parsed_seconds) + " seconds. ";
    message += (parsed_seconds == 0)
                   ? "Repeated reads are allowed immediately."
                   : "Repeated EPCs can be accepted again after this interval.";
    request->send(200, "text/html", indexPage("Duplicate EPC Interval", message,
                  "Return to Configuration Page", "/config"));
  };
  Asy_server.on("/duplicate_interval", HTTP_POST, handle_duplicate_interval);
  Asy_server_8080.on("/duplicate_interval", HTTP_POST, handle_duplicate_interval);

  Asy_server.on("/get", HTTP_GET, handle_get_route_both_ports);
  Asy_server_8080.on("/get", HTTP_GET, handle_get_route_both_ports);
}

void controlPageRoutes()
{
  Asy_server.on("/led_test", HTTP_POST, [](AsyncWebServerRequest *request)
  {
    if (request->hasParam("GREEN", true))
    {
      if (request->getParam("GREEN", true)->value() == "ON") GREEN.on();
      else GREEN.off();
      GREEN.OnTime = 0;
      GREEN.OffTime = 0;
    }

    if (request->hasParam("RED", true))
    {
      if (request->getParam("RED", true)->value() == "ON") RED.on();
      else RED.off();
      RED.OnTime = 0;
      RED.OffTime = 0;
    }

    request->send(200, "text/html", indexPage("LED Test", "LED test command applied. Return to the Configuration Page to see the current Wi-Fi/reader status.", "Configuration Page", "/config"));
  });

  Asy_server.on("/accontrol", HTTP_GET, [](AsyncWebServerRequest *request)
                { request->send(200, "text/html", ControlPage()); });

  Asy_server.on("/control", HTTP_POST, [](AsyncWebServerRequest *request)
                {
    int numArgs = request->args();  // Get the number of arguments received

    ESP_LOGI(TAG, "Number of arguments received: %d", numArgs);

    for (int i = 0; i < numArgs; i++) {
      ESP_LOGI(TAG, "Arg %d: %s = %s", i, (request->argName(i)).c_str(), (request->arg(i)).c_str());
    }
    // if (request->hasArg("GREEN")) {
    //   if (request->arg("GREEN") == "ON") {
    //     GREEN.on();
    //     delay(1500);

    //   } else if (request->arg("GREEN") == "OFF") {
    //     GREEN.off();
    //     delay(1500);
    //   }
    // }

    // if (request->hasArg("RED")) {
    //   if (request->arg("RED") == "ON") {
    //     RED.on();
    //     delay(1500);

    //   } else if (request->arg("RED") == "OFF") {
    //     RED.off();
    //     delay(1500);
    //   }
    // }
    // for (int i = 0; i < MAX_OUTPUT; i++) {
    //   if (request->hasArg((OutRelay[i].oname).c_str())) {
    //     if (request->arg(OutRelay[i].oname) == "ON") {
    //       ESP_LOGI(TAG, "Received ON request for %s", (OutRelay[i].oname).c_str());
    //       OutRelay[i].on();
    //     } else if (request->arg(OutRelay[i].oname) == "OFF") {
    //       ESP_LOGI(TAG, "Received OFF request for %s", (OutRelay[i].oname).c_str());
    //       OutRelay[i].off();
    //     }
    //   }
    // }

    // for (int i = 0; i < MAX_AC_MODELS; i++) {
    //   // if (request->hasArg(ACModels[i].acmodel)) {
    //   if (request->arg("acmodel") == ACModels[i].acmodel) {
    //     ESP_LOGI(TAG, "Received Control request for %s", ACModels[i].acmodel);
    //     if (request->hasArg("acstate")) {
    //       ACValues.onoff = request->arg("acstate").toInt();
    //     } else {
    //       ACValues.onoff = 0;
    //     }
    //     if (request->hasArg("acmode")) {
    //       ACValues.acmode = request->arg("acmode").toInt();
    //     } else {
    //       ACValues.acmode = 1;
    //     }
    //     if (request->hasArg("actemp")) {
    //       ACValues.temp = request->arg("actemp").toInt();
    //     } else {
    //       ACValues.temp = 23;
    //     }
    //     if (request->hasArg("fspeed")) {
    //       ACValues.fspeed = request->arg("fspeed").toInt();
    //     } else {
    //       ACValues.fspeed = 0;
    //     }
    //     if (request->hasArg("fswing")) {
    //       ACValues.swing = request->arg("fswing").toInt();
    //     } else {
    //       ACValues.swing = 1;
    //     }
    //     strncpy(ACValues.modelstr, ACModels[i].acmodel, sizeof(ACValues.modelstr));
    //     C_ACOnRepeat = MyConf.E_IR_REPEAT;
    //     break;
    //   }

    //   // }
    // }
    // request->send(200, "text/html", ControlPage());
    request->redirect("/accontrol"); });

  Asy_server.on(
      "/upload", HTTP_POST, [](AsyncWebServerRequest *request)
      { request->send(200); },
      [](AsyncWebServerRequest *request, String filename, size_t index, uint8_t *data, size_t len, bool final)
      {
        handleUpload(request, filename, index, data, len, final);
      });
}

String stripColons(const String &value)
{
  String result = "";
  for (size_t i = 0; i < value.length(); i++)
  {
    if (value[i] != ':')
    {
      result += value[i];
    }
  }
  return result;
}

// String RegisterDevicePage()
// {
//     String serialNumber;

//     if(strlen(MyConf.E_SERIAL_NUMBER) > 0)
//     {
//         serialNumber = String(MyConf.E_SERIAL_NUMBER);
//     }
//     else
//     {
//         serialNumber = stripColons(String(C_MAC_str));
//     }

//     String page = "<!DOCTYPE html>";
//     page += "<html><head>";
//     page += cssStyle;

//     page += "<style>"
//             ".row{"
//             "display:flex;"
//             "align-items:center;"
//             "margin-bottom:15px;"
//             "}"
//             ".row label{"
//             "width:150px;"
//             "font-weight:bold;"
//             "}"
//             ".row input{"
//             "width:180px;"
//             "height:30px;"
//             "margin-right:10px;"
//             "text-align:center;"
//             "}"
//             "</style>";

//     page += "</head><body>";

//     page += "<h1>Register Device</h1>";
//     page += cssH1line;

//     /**************** Serial Number ****************/

//     page += "<form action='/register_device' "
//             "method='POST' style='display:block;'>";

//     page += "<div class='row'>";

//     page += "<label>Serial Number</label>";

//     page += "<input type='text' "
//             "name='serial' "
//             "value='" + String(MyConf.E_SERIAL_NUMBER) + "'>";

//     page += "<input type='submit' "
//             "class='submit-button' "
//             "value='Submit'>";

//     page += "</div>";

//     page += "</form>";

//     /**************** SSL ****************/

//     page += "<form action='/register_device' "
//             "method='POST' style='display:block;'>";

//     page += "<div class='row'>";

//     page += "<label>SSL</label>";

//     page += "<input type='number' "
//             "name='ssl' "
//             "min='0' "
//             "max='1' "
//             "value='" + String(MyConf.E_SSL) + "'>";

//     page += "<input type='submit' "
//             "class='submit-button' "
//             "value='Submit'>";

//     page += "</div>";

//     page += "</form>";

//     page += cssH1line;

//     page += cssButton("/config",
//                       "Configuration Page");

//     page += "</body></html>";

//     return page;
// }
void receiverPageRoutes()
{
  // Asy_server.on("/receive", HTTP_GET, [](AsyncWebServerRequest *request)
  //               { request->send(200, "text/html", ReceiverPage()); });

  // Asy_server.on("/register_device", HTTP_GET, [](AsyncWebServerRequest *request)
  //               {
  //   if (!request->authenticate(register_username, register_password)) {
  //     return request->requestAuthentication();
  //   }
  //   request->send(200, "text/html", RegisterDevicePage()); });

  // Asy_server.on("/register_device", HTTP_POST, [](AsyncWebServerRequest *request)
  //               {
  //   if (!request->authenticate(register_username, register_password)) {
  //     return request->requestAuthentication();
  //   }
  //   String serialNumber = stripColons(String(C_MAC_str));
  //   String sslValue = "0";
  //   if (request->hasArg("ssl")) {
  //     sslValue = request->arg("ssl");
  //   }
  //   request->send(200, "text/html", indexPage("", "Device registered successfully. Serial Number: " + serialNumber + " SSL: " + sslValue, "Return to Configuration Page", "/config")); });

  // Asy_server.on("/register_device", HTTP_POST,
  // [](AsyncWebServerRequest *request)
  // {
  //     if (!request->authenticate(register_username,
  //                                register_password))
  //     {
  //         return request->requestAuthentication();
  //     }

  //     /* Serial Number */

  //     if(request->hasArg("serial"))
  //     {
  //         String serialNumber =
  //             request->arg("serial");

  //         serialNumber.trim();

  //         strncpy(
  //             MyConf.E_SERIAL_NUMBER,
  //             serialNumber.c_str(),
  //             sizeof(MyConf.E_SERIAL_NUMBER)-1
  //         );

  //         MyConf.E_SERIAL_NUMBER[
  //             sizeof(MyConf.E_SERIAL_NUMBER)-1
  //         ] = '\0';

  //         C_SaveConfigHTTP = 1;

  //         ESP_LOGI(TAG,
  //                  "Serial Number : %s",
  //                  MyConf.E_SERIAL_NUMBER);
  //     }

  //     /* SSL */

  //     if(request->hasArg("ssl"))
  //     {
  //         MyConf.E_SSL =
  //             request->arg("ssl").toInt();

  //         C_SaveConfigHTTP = 1;

  //         ESP_LOGI(TAG,
  //                  "SSL : %d",
  //                  MyConf.E_SSL);
  //     }

  //     request->redirect("/register_device");
  // });

  Asy_server.on("/recv_command", HTTP_POST, [](AsyncWebServerRequest *request)
                {
    String message;
    if (request->hasArg("message")) {
      message = request->arg("message");
    }
    ESP_LOGI(TAG, "Button Clicked: %s", message.c_str());

    F_irReceiverCommand = true;

    request->send(200, "text/html", message); });

  // Asy_server.on("/get_flag_state", HTTP_GET, [](AsyncWebServerRequest *request)
  //               {
  //   if (F_irReceiverCommand) {

  //     if (F_faultreceive) {
  //       F_faultreceive = false;
  //       responseMessage = "Invalid Signal received; Resend IR Signal";
  //     } else if (F_irSignalReceive) {
  //       responseMessage = "Signal Received!";
  //       F_irReceiverCommand = false;
  //       F_irSignalReceive = false;
  //     } else {
  //       responseMessage = "Waiting for IR signal";
  //     }
  //     request->send(200, "text/plain", responseMessage);
  //   } else {
  //     request->send(200, "text/plain", responseMessage);
  //   } });

  // Asy_server.on("/send_command", HTTP_POST, [](AsyncWebServerRequest *request)
  //               {
  //   String xyz;
  //   String transmitString;
  //   if (request->hasArg("message")) {
  //     xyz = request->arg("message");
  //     for (int i = 0; i < MAX_IR_COMMANDS; i++) {
  //       if (xyz == ACCommand[i].commName) {
  //         transmitString = ACCommand[i].command;
  //         break;
  //       }
  //     }
  //     if (transmitSignal(transmitString)) {
  //       responseMessage = "Transmitting " + xyz + " signal";

  //       request->send(200, "text/html", responseMessage);
  //     } else {
  //       responseMessage = "Command Not Found";
  //       request->send(200, "text/html", responseMessage);
  //     }
  //   } });

  // Asy_server.on("/save_command", HTTP_POST, [](AsyncWebServerRequest *request)
  //               {
  //   String message;
  //   if (hexString.length() > 0) {
  //     if (request->hasArg("message")) {
  //       message = request->arg("message");
  //       if (hexString.length() > 0) {
  //         saveSignal(message);
  //         responseMessage = message + " Saved!";
  //         request->send(200, "text/html", responseMessage);
  //       } else {
  //         request->send(200, "text/html", "Resend signal");
  //       }
  //     }
  //   } });

  // Asy_server.on("/file", HTTP_GET, [](AsyncWebServerRequest *request)
  //               {
  //   saveINI();
  //   request->send(200, "text/html", indexPage("", "AC Commands Saved Successfully", "Return to Receiver Configuration", "/receive")); });

  Asy_server.on("/download", HTTP_GET, [](AsyncWebServerRequest *request)
                {
    if (!SPIFFS.begin(false)) {
      ESP_LOGE(TAG, "SPIFFS initialization failed!");
      return;
    } else {
      request->send(SPIFFS, "/commands.ini", "/", true);
    } });
}

File fsFile;

void handleUpload(AsyncWebServerRequest *request, String filename, size_t index, uint8_t *data, size_t len, bool final)
{

  if (filename != "commands.ini")
  {
    ESP_LOGE(TAG, "File name is Wrong");
    request->send(200, "text/html", indexPage("", "Rename the file to commands.ini and Upload again", "Return to Configuration Page", "/config"));
    return;
  }
  if (!SPIFFS.begin(false))
  {
    ESP_LOGE(TAG, "SPIFFS initialization failed!");
    request->send(200, "text/html", indexPage("", "Error occured while uploading", "Return to Configuration Page", "/config"));

    return;
  }

  if (index == 0)
  {
    // Open file for writing at the start of the upload
    String path = "/" + filename;
    fsFile = SPIFFS.open(path, FILE_WRITE); // Changed to FILE_WRITE for better clarity
    if (!fsFile)
    {
      ESP_LOGE(TAG, "Failed to open file for writing");
      request->send(200, "text/html", indexPage("", "Error occured while uploading", "Return to Configuration Page", "/config"));

      return;
    }
    ESP_LOGI(TAG, "Started writing file: %s", path.c_str());
  }

  if (len > 0)
  {
    // Write data to the file
    size_t bytesWritten = fsFile.write(data, len);
    if (bytesWritten != len)
    {
      ESP_LOGE(TAG, "Write error: Wrote %d instead of %d bytes", bytesWritten, len);
      request->send(200, "text/html", indexPage("", "Error occured while uploading", "Return to Configuration Page", "/config"));

      return;
    }
    ESP_LOGI(TAG, "Wrote %d bytes", len);
  }

  if (final)
  {
    fsFile.close();
    ESP_LOGI(TAG, "File upload completed: %s", filename.c_str());
    iniPath = iniPath + filename;
    ESP_LOGI(TAG, "Uploaded file path: %s", iniPath.c_str());

    // parseINI(iniPath.c_str());
    // request->send(200, "text/html", indexPage("", "Upload Complete", "Return to Configuration Page", "/config"));
  }
}
