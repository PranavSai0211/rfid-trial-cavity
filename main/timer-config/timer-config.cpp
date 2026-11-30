#include <stdio.h>
#include "timer-config.h"
#include "input-config/input-config.h"
#include "esp_log.h"
#include "led-config/led-config.h"
#include "ver-mgmt/ver-mgmt.h"
#include <WiFi.h>

static const char *TAG = "TIMER";

const char *ntpServer = "pool.ntp.org";
const long gmtOffset_sec = 19800;
const int daylightOffset_sec = 0;
char timeStringBuff[50];
time_t init_Time;
struct tm timeinfo;

volatile int T_MCount;  // Trigger

hw_timer_t *timer = NULL;
portMUX_TYPE timerMux = portMUX_INITIALIZER_UNLOCKED;

// Code with critical section

volatile bool F_OneSec = 0;
volatile bool F_OneMin = 0;
volatile word T_OneSec = 0;
volatile word T_100msSec;
volatile word T_OneMin;
volatile word T_CommTimeOut;


void onTime() {
    /**
   * @brief Contains interrupt and time handling functions.
   *
   */
  // Interrupt. It will come every 100msec.
  portENTER_CRITICAL(&timerMux);
  T_MCount++;
  T_100msSec++;
  //T_CommTimeOut++;
  if (!(T_MCount % 10))  //for one sec
  {
    F_OneSec = 1;
    T_OneSec++;
  }
  if (!(T_MCount % 600))  //for 1 min
  {
    F_OneMin = 1;
    T_OneMin++;
  }

  portEXIT_CRITICAL(&timerMux);
  
  GREEN.BlinkLoop();
  RED.BlinkLoop();
  WHITE.BlinkLoop();
  ORANGE.BlinkLoop();
  POWER_LED.BlinkLoop();
  // GREEN.BlinkLoop();
  IN_Config.Poll();
  for (int inp = 0; inp < MAX_INPUT; inp++){
    IN_Pin[inp].Poll();
    IN_Pin_Analog[inp].Poll();
    // IN_MENU.Poll();
    // IN_ENTER.Poll();
    // IN_UP.Poll();
    // IN_DOWN.Poll();
  }
}  //End of Timer handler loop


void printLocalTime() {
   /**
   * @brief Prints the local time by polling an NTP server. Time is formatted as "YYYY-MM-DD HH:MM:SS"
   * 
   */
  ESP_LOGI(TAG, "Polling NTP server");
  if (!getLocalTime(&timeinfo, 100)) {
    ESP_LOGE(TAG, "Failed to obtain time from NTP server");
    char timeStringBuff[50] = "FailedToGetTime";
    return;
  }
  strftime(timeStringBuff, sizeof(timeStringBuff), "%Y-%m-%d %H:%M:%S", &timeinfo);
  init_Time = mktime(&timeinfo);
  ESP_LOGI(TAG, "%s", timeStringBuff);
}

static volatile bool g_ntp_triggered = false;
static uint32_t g_ntp_trigger_time = 0;
static bool g_ntp_in_progress = false;
static uint32_t g_ntp_start_time = 0;
bool g_ntp_synced = false;
static uint32_t g_ntp_last_retry = 0;

void trigger_ntp_sync_event(void) {
  g_ntp_triggered = true;
  g_ntp_trigger_time = millis();
}

void check_ntp_status(void) {
  if (g_ntp_synced) {
    return;
  }

  // Check if system time is already valid
  time_t now;
  time(&now);
  struct tm timeinfoComp;
  localtime_r(&now, &timeinfoComp);
  if (timeinfoComp.tm_year + 1900 >= 2025) {
    g_ntp_synced = true;
    g_ntp_in_progress = false;
    strftime(timeStringBuff, sizeof(timeStringBuff), "%Y-%m-%d %H:%M:%S", &timeinfoComp);
    init_Time = mktime(&timeinfoComp);
    ESP_LOGI("NTP", "Synchronization successful");
    return;
  }

  // If triggered, start query after a 2-second delay to ensure DNS registers fully
  if (g_ntp_triggered && (millis() - g_ntp_trigger_time >= 2000)) {
    g_ntp_triggered = false;
    g_ntp_in_progress = true;
    g_ntp_start_time = millis();
    g_ntp_last_retry = millis();

    ESP_LOGI("NTP", "Synchronizing...");
    configTime(gmtOffset_sec, daylightOffset_sec, ntpServer, "time.google.com", "time.cloudflare.com");
  }

  // Check timeout if in progress (give background daemon 30 seconds to resolve/ping)
  if (g_ntp_in_progress) {
    // If successfully updated internally by SNTP check
    if (getLocalTime(&timeinfo, 50)) {
      g_ntp_synced = true;
      g_ntp_in_progress = false;
      strftime(timeStringBuff, sizeof(timeStringBuff), "%Y-%m-%d %H:%M:%S", &timeinfo);
      init_Time = mktime(&timeinfo);
      ESP_LOGI("NTP", "Synchronization successful");
      return;
    }

    if (millis() - g_ntp_start_time > 30000) {
      g_ntp_in_progress = false;
      ESP_LOGW("NTP", "Synchronization failed");
      ESP_LOGI("NTP", "Retrying later");
    }
  } else {
    // Periodic retry if WiFi is connected and it has been > 15 seconds since last attempt
    if (WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress(0, 0, 0, 0)) {
      if (millis() - g_ntp_last_retry > 15000) {
        g_ntp_triggered = true;
        g_ntp_last_retry = millis();
      }
    }
  }
}
