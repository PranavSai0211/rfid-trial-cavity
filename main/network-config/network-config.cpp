#include <stdio.h>
#include "network-config/network-config.h"
#include "esp_log.h"
#include "WiFi.h"
#include "eeprom-conf/eeprom-conf.h"
#include "input-config/input-config.h"
#include "led-config/led-config.h"
#include "timer-config/timer-config.h"
#include "http-config/http-config.h"
#include "wifi-config/wifi-config.h"
// #include "ver-mgmt.h"
// #include "RTC_Config/RTC_Config.h"


static const char *TAG = "NETWORK";

byte C_WiFi_STAOn = 0;
byte C_WiFi_APOn = 0;
int32_t rssi_network_strenght_dBm;
byte NetworkMode;

int wifiSTAStatus;
int No_Of_Channel;

byte C_MAC[6];
String C_MACStr;

void PollWiFi_STA(void)
{
  if (WiFi.softAPgetStationNum() > 0 && !wifi_obj.is_force_reconnect_requested())
  {
    // Client is connected to Hotspot. Do not disrupt Hotspot with station channel scans!
    return;
  }

  if (WiFi.status() != WL_CONNECTED)
  {
    C_WiFi_STAOn = 0;
    ESP_LOGI(TAG, "Requesting reconnect to %s", MyConf.E_SSID);
    WiFi.reconnect();
  }
} // End of PollWiFi_STA loop

void ShowWiFiStatus(int i)
{
  ESP_LOGD(TAG, "NetworkMode = %d", NetworkMode);
  ESP_LOGD(TAG, "C_WiFi_APOn %d ", C_WiFi_APOn);
  ESP_LOGD(TAG, "C_WiFi_STA %d", C_WiFi_STAOn);
  switch (i)
  {
  case 1:

    No_Of_Channel = WiFi.softAPgetStationNum();

    ESP_LOGD(TAG, "AP IP: %s", ((WiFi.softAPIP()).toString()).c_str());
    ESP_LOGD(TAG, "%d Device Connected", No_Of_Channel);
    break;

  case 2:
    wifiSTAStatus = WiFi.status();

    ESP_LOGD(TAG, "WiFi STA Status: %d", wifiSTAStatus);
    if (WiFi.status() == WL_CONNECTED) // returning 3
    {
      ESP_LOGD(TAG, "WiFi is Connected");
      rssi_network_strenght_dBm = WiFi.RSSI();
      // ESP_LOGI(TAG, "Signal Strength: %ld dBm", rssi_network_strenght_dBm);
      
      if (MyConf.E_WIFI_LED_ENABLE)
      {
        GREEN.on();
        GREEN.OnTime = 0;
        GREEN.OffTime = 0;
      }
      else
      {
        GREEN.off();
        GREEN.OnTime = 0;
        GREEN.OffTime = 0;
      }
    }
    else if (WiFi.status() == WL_IDLE_STATUS)
    {
      ESP_LOGD(TAG, "WiFi is in Idle State");

      if (MyConf.E_WIFI_LED_ENABLE) GREEN.Blink(20, 10, 1); // 2s on / 1s off
    }
    else
    {
      ESP_LOGD(TAG, "WiFi is not connected");
      if (MyConf.E_WIFI_LED_ENABLE) GREEN.Blink(5, 5, 1); // 0.5s on / 0.5s off
    
      ESP_LOGD(TAG, "IP Address: %s", ((WiFi.localIP()).toString()).c_str());
    }
    break;
  default:
    No_Of_Channel = WiFi.softAPgetStationNum();

    ESP_LOGD(TAG, "AP IP: %s", ((WiFi.softAPIP()).toString()).c_str());
    ESP_LOGD(TAG, "%d Device Connected", No_Of_Channel);
    wifiSTAStatus = WiFi.status();
    ESP_LOGD(TAG, "WiFi STA Status: %d", wifiSTAStatus);
    if (WiFi.status() == WL_CONNECTED) // returning 3
    {
      ESP_LOGD(TAG, "WiFi is Connected");
      rssi_network_strenght_dBm = WiFi.RSSI();
      // ESP_LOGI(TAG, "Signal Strength: %ld dBm", rssi_network_strenght_dBm);
      ESP_LOGD(TAG, "IP Address: %s", ((WiFi.localIP()).toString()).c_str());

      if (MyConf.E_WIFI_LED_ENABLE)
      {
        GREEN.on();
        GREEN.OnTime = 0;
        GREEN.OffTime = 0;
      }
      else
      {
        GREEN.off();
        GREEN.OnTime = 0;
        GREEN.OffTime = 0;
      }
    }
    else if (WiFi.status() == WL_IDLE_STATUS)
    {
      ESP_LOGD(TAG, "WiFi is in Idle State");
      if (MyConf.E_WIFI_LED_ENABLE) GREEN.Blink(20, 10, 1); // 2s on / 1s off
    }
    else
    {
      ESP_LOGD(TAG, "WiFi is not connected");
      if (MyConf.E_WIFI_LED_ENABLE) GREEN.Blink(5, 5, 1); // 0.5s on / 0.5s off
    }
    break;

  } // End of ShowWiFiStatus loop
}
const char *dns21 = "8.8.8.8";

void SetupStaticIP_AP_STA()
{
  ESP_LOGI(TAG, "Setting Up Static WiFi");

  // AP Mode setting
  // WiFi.setHostname(MyConf.E_HOSTNAME); // define hostname
  // WiFi.persistent(false);

  if (IN_Config.readraw() == 0)
  // if (digitalRead(CONFIG_PIN) == 0)
  {
    NetworkMode = NW_AP;
    ESP_LOGD(TAG, "CONFIG PIN reads 0");
    WiFi.mode(WIFI_MODE_AP);
  }
  else
  {
    NetworkMode = NW_STA;
    ESP_LOGD(TAG, "CONFIG PIN reads 1");
    WiFi.mode(WIFI_MODE_STA);
  }

  // AP Mode Setting
  if (NetworkMode & NW_AP)
  {
    ESP_LOGD(TAG, "Static NW_AP");
    ESP_LOGI(TAG, "Setting up WiFI Access Point");
    WiFi.softAP(MyConf.E_MYSSID, MyConf.E_MYPSWD);

    ESP_LOGI(TAG, "AP IP: %s", ((WiFi.softAPIP()).toString()).c_str());
    C_WiFi_APOn = 1;
    delay(500);
  }

  // STA Mode setting
  if (NetworkMode & NW_STA)
  {
    bool validConfig = true;
    ESP_LOGD(TAG, "Static NW_STA");

    IPAddress apip_, apgw, apsub, apdns1, apdns2;

    if (apip_.fromString(MyConf.E_MYIP))
    {
      // try to parse into the IPAddress
      ESP_LOGI(TAG, "Setting IP: %s", (apip_.toString()).c_str());
    }
    else
    {
      ESP_LOGE(TAG, "Received Unparsable IP");
      validConfig = false;
    }

    if (apgw.fromString(MyConf.E_GW))
    {
      // try to parse into the IPAddress
      ESP_LOGI(TAG, "Setting Gateway IP: %s", (apgw.toString()).c_str());
    }
    else
    {
      ESP_LOGE(TAG, "Received Unparsable Gateway IP");
      validConfig = false;
    }

    if (apsub.fromString(MyConf.E_NM))
    {
      // try to parse into the IPAddress
      ESP_LOGI(TAG, "Setting SUbnet: %s", (apsub.toString()).c_str());
    }
    else
    {
      ESP_LOGE(TAG, "Received Unparsable Subnet");
      validConfig = false;
    }

    if (apdns1.fromString(MyConf.E_DNS))
    {
      // try to parse into the IPAddress
      ESP_LOGI(TAG, "Setting DNS1: %s", (apdns1.toString()).c_str());
    }
    else
    {
      ESP_LOGE(TAG, "Received Unparsable DNS1");
      validConfig = false;
    }
    if (apdns2.fromString(dns21))
    {
      // try to parse into the IPAddress
      ESP_LOGI(TAG, "Setting DNS2: %s", (apdns2.toString()).c_str());
    }
    else
    {
      ESP_LOGE(TAG, "Received Unparsable DNS2");
      validConfig = false;
    }

    if (validConfig)
    {

      WiFi.config(apip_, apgw, apsub, apdns1, apdns2);
      ESP_LOGI(TAG, "Network Details configured.");
    }
    else
    {
      ESP_LOGE(TAG, "Network Details are not configured correctly.");
      ESP_LOGI(TAG, "Connecting to %s on DHCP", MyConf.E_SSID);
    }
    WiFi.setAutoReconnect(true);
    WiFi.begin(MyConf.E_SSID, MyConf.E_WPSWD);
    C_WiFi_STAOn = 0;
    ESP_LOGI(TAG, "Static station connection started for %s", MyConf.E_SSID);
  }
  WiFi.macAddress(C_MAC);
  C_MACStr = String(C_MAC[0], HEX) + String(C_MAC[1], HEX) + String(C_MAC[2], HEX) + String(C_MAC[3], HEX) + String(C_MAC[4], HEX) + String(C_MAC[5], HEX);
  ESP_LOGI(TAG, "MAC = %s", C_MACStr.c_str());
} // End of SetupWifi_AP_STA loop

void SetupWiFi_AP_STA()
{
  ESP_LOGI(TAG, "Setting Up WiFi on DHCP");

  // AP Mode setting
  // WiFi.setHostname(MyConf.E_HOSTNAME); // define hostname
  // WiFi.persistent(false);
  if (IN_Config.readraw() == 0)
  // if (digitalRead(CONFIG_PIN) == 0)
  {
    NetworkMode = NW_AP;
    ESP_LOGD(TAG, "CONFIG PIN reads 0");
    WiFi.mode(WIFI_MODE_AP);
  }
  else
  {
    NetworkMode = NW_STA;
    ESP_LOGD(TAG, "CONFIG PIN reads 1");
    WiFi.mode(WIFI_MODE_STA);
  }

  if (NetworkMode & NW_AP)
  {
    ESP_LOGD(TAG, "NW_AP");
    ESP_LOGI(TAG, "Setting up WiFI Access Point");
    WiFi.softAP(MyConf.E_MYSSID, MyConf.E_MYPSWD);
    ESP_LOGI(TAG, "AP IP: %s", ((WiFi.softAPIP()).toString()).c_str());
    C_WiFi_APOn = 1;
    delay(500);
  }
  // STA Mode setting
  if (NetworkMode & NW_STA)
  {
    ESP_LOGD(TAG, "NW_STA");
    ESP_LOGI(TAG, "Connecting to %s", MyConf.E_SSID);
    WiFi.setAutoReconnect(true);
    WiFi.begin(MyConf.E_SSID, MyConf.E_WPSWD);
    C_WiFi_STAOn = 0;
    ESP_LOGI(TAG, "DHCP station connection started for %s", MyConf.E_SSID);
  }

  WiFi.macAddress(C_MAC);
  C_MACStr = String(C_MAC[0], HEX) + String(C_MAC[1], HEX) + String(C_MAC[2], HEX) + String(C_MAC[3], HEX) + String(C_MAC[4], HEX) + String(C_MAC[5], HEX);
  ESP_LOGI(TAG, "MAC = %s", C_MACStr.c_str());
} // End of SetupWifi_AP_STA loop

bool enableConfigHotspot()
{
  ESP_LOGI(TAG, "Setting up AP Mode for Configuration");
  NetworkMode = NW_AP;
  WiFi.softAP(MyConf.E_MYSSID, MyConf.E_MYPSWD);
  ESP_LOGI(TAG, "AP IP: %s", ((WiFi.softAPIP()).toString()).c_str());
  C_WiFi_APOn = 1;
  WiFi.macAddress(C_MAC);
  C_MACStr = String(C_MAC[0], HEX) + String(C_MAC[1], HEX) + String(C_MAC[2], HEX) + String(C_MAC[3], HEX) + String(C_MAC[4], HEX) + String(C_MAC[5], HEX);
  ESP_LOGI(TAG, "MAC = %s", C_MACStr.c_str());
  uint8_t clients;
  F_OneMin = 0;
  ESP_LOGI(TAG, "Waiting for client to connect...");
  while (1)
  {
    clients = WiFi.softAPgetStationNum();
    if (clients == 0)
    {
      if (F_OneMin == 1) {
        F_OneMin = 0;
        ESP_LOGW(TAG, "No configuration client yet; keeping hotspot enabled.");
      }
      else
      {
        if (F_OneSec)
        {
          ESP_LOGD(TAG, "Waiting for client to connect...");
          if (MyConf.E_WIFI_LED_ENABLE) GREEN.Blink(01, 01, 1);
          else { GREEN.off(); GREEN.OnTime = 0; GREEN.OffTime = 0; }
          F_OneSec = 0;
        }
      }
    }
    else
    {
      {
        ESP_LOGI(TAG, "Client has connected");
        if (MyConf.E_WIFI_LED_ENABLE) GREEN.Blink(05, 05, 1);
        else { GREEN.off(); GREEN.OnTime = 0; GREEN.OffTime = 0; }
        return true;
      }
    }
  }
}



static bool g_sta_was_connected = false;

void on_connect_callback()
{
  g_sta_was_connected = true;
  ESP_LOGI(TAG, "Connected to WiFi");
  if (MyConf.E_WIFI_LED_ENABLE)
  {
    GREEN.on();
    GREEN.OnTime = 0;
    GREEN.OffTime = 0;
  }
  else
  {
    GREEN.off();
    GREEN.OnTime = 0;
    GREEN.OffTime = 0;
  }
}

void on_disconnect_callback()
{
  if (g_sta_was_connected)
  {
    g_sta_was_connected = false;
    ESP_LOGI(TAG, "WiFi Disconnected");
  }
  if (MyConf.E_WIFI_LED_ENABLE)
  {
    GREEN.Blink(5, 5, 1);
  }
  else
  {
    GREEN.off();
    GREEN.OnTime = 0;
    GREEN.OffTime = 0;
  }
}

void on_client_connected()
{
  ESP_LOGI(TAG, "Client Connected");
}
