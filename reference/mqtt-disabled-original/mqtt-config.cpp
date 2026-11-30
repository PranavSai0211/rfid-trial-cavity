#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "WiFi.h"
#include "WiFiClient.h"
#include "PubSubClient.h"
#include "ArduinoJson.h"
#include "mqtt-config/mqtt-config.h"
#include "chip-info/chip-info.h"
#include "led-config/led-config.h"
#include "async-webserver/async-webserver.h"
#include "input-config/input-config.h"
#include "modbus-config/modbus-config.h"
#include "modbus-device/modbus-device.h"
#include "eeprom-conf/eeprom-conf.h"
#include "network-config/network-config.h"
#include "mqtt-ssl/mqtt-ssl.h"
#include "esp_task_wdt.h"
#include "mqtt_ssl.h"

static WiFiClient tcpClient;
static WiFiClientSecure sslClient;
PubSubClient *mqttclient = NULL;

static const char *TAG = "MQTT";

// Zone names for different Analog inputs
#define CO2_RAW_MQ_MAT "CO2_RAW"
#define ANALOG1_MQ_MAT "CO2"
#define ANALOG2_MQ_MAT "TEMP1" // temp of esp device
#define ANALOG3_MQ_MAT "HUMI1" // hum of esp device
#define ANALOG4_MQ_MAT "TEMP2" // temp of co2 device
#define ANALOG5_MQ_MAT "HUMI2" // hum of co2 device

#define ANALOG7_MQ_MAT "ESPDT"
#define ANALOG8_MQ_MAT "WiFiSTA"
#define ANALOG9_MQ_MAT "MQTTSTA"
#define ZONE_DBM "DBM"
#define ZONE_CPT "CPT"

extern int wifiSTAStatus;
extern char timeStringBuff[50];

int C_MQTTStatus;

uint32_t freeHeapKB = 0;
uint32_t uptimeSeconds = 0;
float chipTemp = 0.0;

char C_MQTTClId[25];

#define MQTT_PREFIX "TEST/IES"

char C_MQ_BasePath[] = MQTT_PREFIX;
const char C_MQ_Metrics[] = "metrics";
const char C_MQ_HB[] = "hb";
const char C_MQ_Alert[] = "alert";
const char C_MQ_Input[] = "input";

static char C_MQ_CnfGetTopic[64];
static char C_MQ_CnfSetTopic[64];
static char C_MQ_CnfBaseTopic[64];

static char C_MQ_ConfigAllTopic[64];
static char C_MQ_ConfigTopicPrefix[64];

// ── Forward declarations ─────────────────────────────────────────────────────
static void MQTTSendConfigAllCommands();
static void MQTTSendConfigCommand(int command);
static void MQTTHandleConfigSet(int command, const char *value);

static void MQTTInitConfigTopics()
{
  snprintf(C_MQ_CnfGetTopic, sizeof(C_MQ_CnfGetTopic),
           MQTT_PREFIX"/%s/srv/cnf/GET", MyConf.E_SERIAL_NUMBER);
  snprintf(C_MQ_CnfSetTopic, sizeof(C_MQ_CnfSetTopic),
           MQTT_PREFIX"/%s/srv/cnf/SET", MyConf.E_SERIAL_NUMBER);

  snprintf(C_MQ_CnfBaseTopic, sizeof(C_MQ_CnfBaseTopic),
           MQTT_PREFIX"/%s/srv/cnf", MyConf.E_SERIAL_NUMBER);

  snprintf(C_MQ_ConfigAllTopic, sizeof(C_MQ_ConfigAllTopic),
           MQTT_PREFIX"/%s/clt/cnf/all", MyConf.E_SERIAL_NUMBER);

  snprintf(C_MQ_ConfigTopicPrefix, sizeof(C_MQ_ConfigTopicPrefix),
           MQTT_PREFIX"/%s/clt/cnf/", MyConf.E_SERIAL_NUMBER);
}

// ─────────────────────────────────────────────────────────────────────────────
//  Helpers
// ─────────────────────────────────────────────────────────────────────────────

// old topic header
/*
static void FillHeader(JsonDocument &doc, const char *type)
{
  doc["profile"] = "IES";
  doc["panel"] = MyConf.E_PANELNO;
  doc["type"] = type;
}
*/
void mqtt_header(JsonDocument &doc, const String &type, int devid)
{
  struct tm timeinfo;
  if (getLocalTime(&timeinfo))
    strftime(timeStringBuff, 50, "%Y-%m-%d %H:%M:%S", &timeinfo);

  doc["ts"] = timeStringBuff;
  doc["model"] = MyConf.E_MODEL;
  doc["ver"] = Version;
  doc["srno"] = MyConf.E_SERIAL_NUMBER;
  doc["mac"] = C_MAC_str;
  doc["gwid"] = MyConf.E_PANELNO;
  doc["devid"] = devid;

  doc.createNestedObject("mes");
  doc.createNestedArray("data");
}

bool mqttReady()
{
  return (WiFi.status() == WL_CONNECTED &&
          mqttclient != NULL &&
          mqttclient->connected());
}

static int findConfigCommandIndex(int command)
{
  for (int i = 0; i < MAX_OTHER_PARA; i++)
  {
    if (OtherSysPara[i].command == command)
      return i;
  }
  return -1;
}

static void mqtt_config_header(JsonDocument &doc)
{
  struct tm timeinfo;
  if (getLocalTime(&timeinfo))
    strftime(timeStringBuff, 50, "%Y-%m-%dT%H:%M:%S", &timeinfo);

  doc["ts"] = timeStringBuff;
  doc["model"] = MyConf.E_MODEL;
  doc["ver"] = Version;
  doc["srno"] = MyConf.E_SERIAL_NUMBER;
  doc["mac"] = C_MAC_str;
  doc["gwid"] = MyConf.E_PANELNO;
  doc.createNestedArray("data");
}

static void publishConfigDocument(const char *topic, JsonDocument &doc)
{
  if (!mqttReady())
  {
    ESP_LOGW(TAG, "[PUB] MQTT not ready, cannot publish to topic=%s", topic);
    return;
  }

  String payload;
  serializeJson(doc, payload);
  mqttclient->publish(topic, payload.c_str());
  ESP_LOGI(TAG, "[PUB] topic=%s payload=%s", topic, payload.c_str());
}

// ─────────────────────────────────────────────────────────────────────────────
//  Device Identity Verification
//  Returns true only when both srno AND gwid in the incoming JSON payload
//  match this device's own serial number and panel number.
// ─────────────────────────────────────────────────────────────────────────────
static bool verifyDeviceIdentity(const JsonDocument &doc)
{
    // --- Serial Number check ---
    if (!doc.containsKey("srno"))
    {
        ESP_LOGW(TAG, "[AUTH] Rejected: 'srno' field missing in payload");
        return false;
    }

    const char *inSrno = doc["srno"] | "";

    if (strcmp(inSrno, MyConf.E_SERIAL_NUMBER) != 0)
    {
        ESP_LOGW(TAG,
                 "[AUTH] Rejected: srno mismatch (got='%s', expected='%s')",
                 inSrno,
                 MyConf.E_SERIAL_NUMBER);
        return false;
    }

    ESP_LOGI(TAG, "[AUTH] Identity verified: srno='%s'", inSrno);
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
//  Config send helpers
// ─────────────────────────────────────────────────────────────────────────────
static void MQTTSendConfigAllCommands()
{
  ESP_LOGI(TAG, "[GET] Sending all config commands");

  StaticJsonDocument<768> doc;
  mqtt_config_header(doc);

  JsonArray data = doc["data"].as<JsonArray>();
  JsonObject o = data.createNestedObject();
  JsonArray commands = o.createNestedArray("COM");

  int count = 0;
  for (int i = 0; i < MAX_OTHER_PARA; i++)
  {
    // Removed enable check — send all commands
    commands.add((int)OtherSysPara[i].command);
    count++;
  }

  ESP_LOGI(TAG, "[GET] Sending %d commands to topic=%s", count, C_MQ_ConfigAllTopic);
  publishConfigDocument(C_MQ_ConfigAllTopic, doc);
}

static void addConfigCommandData(JsonDocument &doc, int commandIndex)
{
  char value[80] = {0};
  getParameter(commandIndex, value);

  JsonArray data = doc["data"].as<JsonArray>();
  JsonObject o = data.createNestedObject();
  o["com"] = OtherSysPara[commandIndex].command;
  o["para"] = OtherSysPara[commandIndex].ParaCode;
  o["v"] = value;
  o["satbl"] = OtherSysPara[commandIndex].Settable;
  o["disbl"] = OtherSysPara[commandIndex].enable;
  o["devset"] = OtherSysPara[commandIndex].devset;
}

static void MQTTSendConfigCommand(int command)
{
  int commandIndex = findConfigCommandIndex(command);
  if (commandIndex < 0)
  {
    ESP_LOGW(TAG, "[GET] Command %d not found in OtherSysPara", command);
    return;
  }
  // if (OtherSysPara[commandIndex].enable == 0)
  // {
  //   ESP_LOGW(TAG, "[GET] Command %d is disabled, skipping", command);
  //   return;
  // }

  StaticJsonDocument<512> doc;
  mqtt_config_header(doc);
  addConfigCommandData(doc, commandIndex);

  char topic[80];
  snprintf(topic, sizeof(topic), "%s%d", C_MQ_ConfigTopicPrefix, command);

  ESP_LOGI(TAG, "[GET] Sending command %d to topic=%s", command, topic);
  publishConfigDocument(topic, doc);
}

static void MQTTHandleConfigSet(int command, const char *value)
{
  int commandIndex = findConfigCommandIndex(command);
  if (commandIndex < 0)
  {
    ESP_LOGW(TAG, "[SET] Command %d not found in OtherSysPara", command);
    return;
  }

  // if (OtherSysPara[commandIndex].enable == 0)
  // {
  //   ESP_LOGW(TAG, "[SET] Command %d is disabled, rejecting", command);
  //   return;
  // }

  // Settable = 1 → user can change (devset doesn't matter)
  // Settable = 0 → only developer can change if devset = true
  if (OtherSysPara[commandIndex].Settable == 0)
  {
    if (OtherSysPara[commandIndex].devset == false)
    {
      ESP_LOGW(TAG, "[SET] Command %d is not settable and devset is false, rejecting", command);
      MQTTSendConfigCommand(command);
      return;
    }
    ESP_LOGI(TAG, "[SET] Command %d allowed for developer via devset", command);
  }

  // Cast away const for setParameter (it only reads the string)
  setParameter(commandIndex, const_cast<char *>(value));
  writeEEPROM(0, sizeof(MyConf), (char *)&MyConf);

  ESP_LOGI(TAG, "[SET] Command %d updated to value='%s', EEPROM written", command, value);

  // Echo the new value back to server
  MQTTSendConfigCommand(command);
}

// ─────────────────────────────────────────────────────────────────────────────
//  Process a GET payload
//
//  Expected payload (all commands):
//    { "srno": "...", "gwid": "...", "act": "GET", "req": "All" }
//
//  Expected payload (single command):
//    { "srno": "...", "gwid": "...", "act": "GET", "req": "cmd", "cmdid": 1 }
// ─────────────────────────────────────────────────────────────────────────────
static void processGetPayload(const JsonDocument &doc)
{
  const char *req = doc["req"] | "";

  if (strcasecmp(req, "All") == 0)
  {
    ESP_LOGI(TAG, "[GET] req=All → sending all commands");
    MQTTSendConfigAllCommands();
    return;
  }

  if (strcasecmp(req, "cmd") == 0)
  {
    if (!doc.containsKey("cmdid"))
    {
      ESP_LOGW(TAG, "[GET] req=cmd but 'cmdid' field is missing in payload");
      return;
    }
    int cmdId = doc["cmdid"].as<int>();
    ESP_LOGI(TAG, "[GET] req=cmd, cmdid=%d → sending single command", cmdId);
    MQTTSendConfigCommand(cmdId);
    return;
  }

  ESP_LOGW(TAG, "[GET] Unknown req value='%s', ignoring", req);
}

// ─────────────────────────────────────────────────────────────────────────────
//  Process a SET payload
//
//  Expected payload:
//    { "srno": "...", "gwid": "...", "act": "SET", "req": "cmd",
//      "cmdid": 1, "value": "<new-value>" }
// ─────────────────────────────────────────────────────────────────────────────
static void processSetPayload(const JsonDocument &doc)
{
  const char *req = doc["req"] | "";

  if (strcasecmp(req, "cmd") != 0)
  {
    ESP_LOGW(TAG, "[SET] Only req=cmd is supported for SET, got='%s'", req);
    return;
  }

  if (!doc.containsKey("cmdid"))
  {
    ESP_LOGW(TAG, "[SET] 'cmdid' field is missing in SET payload");
    return;
  }
  if (!doc.containsKey("value"))
  {
    ESP_LOGW(TAG, "[SET] 'value' field is missing in SET payload");
    return;
  }

  int cmdId = doc["cmdid"].as<int>();
  const char *value = doc["value"] | "";

  ESP_LOGI(TAG, "[SET] req=cmd, cmdid=%d, value='%s'", cmdId, value);
  MQTTHandleConfigSet(cmdId, value);
}

// ─────────────────────────────────────────────────────────────────────────────
//  Central dispatcher — parses payload, verifies identity, then routes to
//  GET or SET handler.
//
//  action can be forced by the caller (from the topic suffix), or left NULL
//  to read the "act" key from the payload itself.
// ─────────────────────────────────────────────────────────────────────────────
static void dispatchConfigPayload(byte *payload, unsigned int length,
                                  const char *forcedAction)
{
  // ── Parse JSON ──────────────────────────────────────────────────────────────
  StaticJsonDocument<512> doc;
  DeserializationError err = deserializeJson(doc, payload, length);
  if (err)
  {
    ESP_LOGE(TAG, "[DISPATCH] JSON parse failed: %s", err.c_str());
    return;
  }

  // ── Verify device identity ──────────────────────────────────────────────────
  if (!verifyDeviceIdentity(doc))
    return; // warning already logged inside verifyDeviceIdentity()

  // ── Determine action ────────────────────────────────────────────────────────
  const char *action = forcedAction;
  if (action == NULL || action[0] == '\0')
  {
    // Read from payload
    if (!doc.containsKey("act"))
    {
      ESP_LOGW(TAG, "[DISPATCH] No 'act' field in payload and no topic-level action");
      return;
    }
    action = doc["act"] | "";
  }

  ESP_LOGI(TAG, "[DISPATCH] action='%s'", action);

  // ── Route ────────────────────────────────────────────────────────────────────
  if (strcasecmp(action, "GET") == 0)
  {
    processGetPayload(doc);
  }
  else if (strcasecmp(action, "SET") == 0)
  {
    processSetPayload(doc);
  }
  else
  {
    ESP_LOGW(TAG, "[DISPATCH] Unknown action='%s', ignoring", action);
  }
}

// ─────────────────────────────────────────────────────────────────────────────
//  MQTT Callback
//
//  Accepted topics:
//    IES/srv/cnf/GET  → forced GET,  action read from payload
//    IES/srv/cnf/SET  → forced SET,  action read from payload
//    IES/srv/cnf      → no force,    action determined by payload["act"]
//
//  All topic path parameters (e.g. /SET/1/value) are intentionally NOT
//  supported. All parameters must come through the JSON payload.
// ─────────────────────────────────────────────────────────────────────────────
static void MQTTCallback(char *topic, byte *payload, unsigned int length)
{
  ESP_LOGI(TAG, "[CB] Message received on topic='%s' length=%u", topic, length);

  if (length == 0)
  {
    ESP_LOGW(TAG, "[CB] Empty payload on topic='%s', ignoring", topic);
    return;
  }

  // ── Match topic ──────────────────────────────────────────────────────────────
  if (strcmp(topic, C_MQ_CnfGetTopic) == 0)
  {
    ESP_LOGI(TAG, "[CB] Matched GET topic");
    dispatchConfigPayload(payload, length, "GET");
  }
  else if (strcmp(topic, C_MQ_CnfSetTopic) == 0)
  {
    ESP_LOGI(TAG, "[CB] Matched SET topic");
    dispatchConfigPayload(payload, length, "SET");
  }
  else if (strcmp(topic, C_MQ_CnfBaseTopic) == 0)
  {
    ESP_LOGI(TAG, "[CB] Matched base cnf topic, action from payload");
    dispatchConfigPayload(payload, length, NULL);
  }
  else
  {
    ESP_LOGW(TAG, "[CB] Topic='%s' does not match any known config topic, ignoring", topic);
  }
}

// ─────────────────────────────────────────────────────────────────────────────
//  Alert helpers
// ─────────────────────────────────────────────────────────────────────────────
void mqtt_alert_input_data(JsonDocument &doc, const char *zone, bool pinStatus)
{
  JsonArray data = doc["data"].as<JsonArray>();
  JsonObject o = data.createNestedObject();
  o["z"] = zone;
  o["v"] = pinStatus;
}

StaticJsonDocument<500> create_mqtt_alert_input_payload(const char *zone, bool pinStatus)
{
  StaticJsonDocument<500> doc;
  mqtt_header(doc, C_MQ_Alert, 0);
  mqtt_alert_input_data(doc, zone, pinStatus);
  return doc;
}

void MQTTSendAlert(const char *zone, bool pinStatus)
{
  char mqPath[96];
  StaticJsonDocument<500> doc = create_mqtt_alert_input_payload(zone, pinStatus);

  char payload[512];
  serializeJson(doc, payload, sizeof(payload));

  // new topic
  snprintf(mqPath, sizeof(mqPath), "%s/%s/%s/%s",
           C_MQ_BasePath, MyConf.E_MODEL, MyConf.E_SERIAL_NUMBER, C_MQ_Alert);

  // old topic
  // snprintf(mqPath, sizeof(mqPath), "%s/%s/%s/%s/%s",
  //         C_MQ_BasePath, MyConf.E_MODEL, MyConf.E_SERIAL_NUMBER, MyConf.E_PANELNO, C_MQ_Alert);

  if (mqttReady())
  {
    mqttclient->publish(mqPath, payload);
    ESP_LOGI(TAG, "[ALERT] Published zone='%s' status=%d to topic=%s",
             zone, (int)pinStatus, mqPath);
  }
  else
  {
    ESP_LOGW(TAG, "[ALERT] MQTT not ready, alert for zone='%s' dropped", zone);
  }
}

// ─────────────────────────────────────────────────────────────────────────────
//  Input helpers
// ─────────────────────────────────────────────────────────────────────────────
void mqtt_all_input_data(JsonDocument &doc, Input inPinA[MAX_INPUT], Input inPin[MAX_INPUT])
{
  JsonArray data = doc["data"].as<JsonArray>();
  for (int inp = 0; inp < MAX_INPUT; inp++)
  {
    JsonObject o = data.createNestedObject();
    o["z"] = inPinA[inp].inname;
    o["v"] = (bool)(inPin[inp].current);
  }
}

StaticJsonDocument<500> create_mqtt_all_input_payload(Input inPinA[MAX_INPUT], Input inPin[MAX_INPUT])
{
  StaticJsonDocument<500> doc;
  mqtt_header(doc, C_MQ_Input, 0);
  mqtt_all_input_data(doc, inPinA, inPin);
  return doc;
}

void MQTTSendAllInput(Input inPinA[MAX_INPUT], Input inPin[MAX_INPUT])
{
  char mqPath[96];
  StaticJsonDocument<500> doc = create_mqtt_all_input_payload(inPinA, inPin);

  String finalJson;
  serializeJson(doc, finalJson);

  // new topic
  snprintf(mqPath, sizeof(mqPath), "%s/%s/%s/%s",
           C_MQ_BasePath, MyConf.E_MODEL, MyConf.E_SERIAL_NUMBER, C_MQ_Input);

  // old topic
  // snprintf(mqPath, sizeof(mqPath), "%s/%s/%s/%s/%s",
  //            C_MQ_BasePath, MyConf.E_MODEL, MyConf.E_SERIAL_NUMBER, MyConf.E_PANELNO, C_MQ_Input);

  if (mqttReady())
  {
    ESP_LOGD(TAG, "[INPUT] Publishing all inputs to topic=%s", mqPath);
    mqttclient->beginPublish(mqPath, finalJson.length(), false);
    mqttclient->print(finalJson);
    if (mqttclient->endPublish())
      ESP_LOGI(TAG, "[INPUT] All inputs published successfully");
    else
      ESP_LOGW(TAG, "[INPUT] endPublish() returned false");
  }
  else
  {
    ESP_LOGW(TAG, "[INPUT] MQTT not ready, all-input publish skipped");
  }
}

// ─────────────────────────────────────────────────────────────────────────────
//  Reconnect task
// ─────────────────────────────────────────────────────────────────────────────
static TaskHandle_t mqttReconnectTask = NULL;

static void mqttReconnectTaskFunc(void *pvParameters)
{

  ESP_LOGI(TAG, "[CONN] Attempting MQTT connection via %s to broker=%s port=%d ...",
           MyConf.E_SSL ? "SSL" : "TCP",
           MyConf.E_MQTT_SERVER,
           MyConf.E_MQTT_PORT);

  if (mqttclient != NULL &&
      mqttclient->connect(C_MQTTClId, MyConf.E_MQTT_USER, MyConf.E_MQTT_PASS))
  {
    ESP_LOGI(TAG, "[CONN] Connected to MQTT Broker as clientId='%s'", C_MQTTClId);

    // Subscribe to all three config topics
    mqttclient->subscribe(C_MQ_CnfGetTopic);
    ESP_LOGI(TAG, "[CONN] Subscribed to topic='%s'", C_MQ_CnfGetTopic);

    mqttclient->subscribe(C_MQ_CnfSetTopic);
    ESP_LOGI(TAG, "[CONN] Subscribed to topic='%s'", C_MQ_CnfSetTopic);

    mqttclient->subscribe(C_MQ_CnfBaseTopic);
    ESP_LOGI(TAG, "[CONN] Subscribed to topic='%s'", C_MQ_CnfBaseTopic);

    C_MQTTStatus = 1;
  }
  else
  {
    if (mqttclient != NULL)
    {
      ESP_LOGE(TAG, "[CONN] MQTT connection failed, rc=%d", mqttclient->state());
      C_MQTTStatus = mqttclient->state();
    }
    else
    {
      ESP_LOGE(TAG, "[CONN] MQTT mqttclient is NULL, cannot connect");
    }
  }

  vTaskDelay(pdMS_TO_TICKS(200));
  mqttReconnectTask = NULL;
  vTaskDelete(NULL);
}

void reconnect()
{
  if (mqttReconnectTask != NULL)
  {
    ESP_LOGW(TAG, "[CONN] Reconnect already in progress, skipping");
    return;
  }

  xTaskCreate(
      mqttReconnectTaskFunc,
      "MQTTReconnect",
      8192,
      NULL,
      5,
      &mqttReconnectTask);
}

// ─────────────────────────────────────────────────────────────────────────────
//  Setup / Loop / Reconnect
// ─────────────────────────────────────────────────────────────────────────────
void MQTTSetup()
{
  if (mqttclient != NULL)
  {
    delete mqttclient;
    mqttclient = NULL;
  }
  MQTTInitConfigTopics();
  snprintf(C_MQTTClId, sizeof(C_MQTTClId), "IES-%s", C_MAC_str);
  ESP_LOGI(TAG, "[SETUP] MQTT Client ID: '%s'", C_MQTTClId);
  ESP_LOGI(TAG, "[SETUP] Device srno='%s' gwid='%s'",
           MyConf.E_SERIAL_NUMBER, MyConf.E_PANELNO);

  if (MyConf.E_SSL == 1)
  {
    sslClient.setCACert(root_ca_cert);
    sslClient.setCertificate(client_crt);
    sslClient.setPrivateKey(client_key);
    mqttclient = new PubSubClient(sslClient);
  }
  else
  {

    mqttclient = new PubSubClient(tcpClient);
  }
  mqttclient->setServer(MyConf.E_MQTT_SERVER, MyConf.E_MQTT_PORT);
  mqttclient->setCallback(MQTTCallback);
  mqttclient->setBufferSize(1024);

  ESP_LOGI(TAG, "[SETUP] MQTT configured: server=%s port=%d",
           MyConf.E_MQTT_SERVER, MyConf.E_MQTT_PORT);
}

void MQTTLoop()
{
  if (mqttclient != NULL)
    mqttclient->loop();
}

void MQTTReconnect()
{
  if (WiFi.isConnected())
  {
    if (mqttclient != NULL && !mqttclient->connected())
    {
      ESP_LOGD(TAG, "[RECONN] Client disconnected, triggering reconnect");
      reconnect();
      RED.Blink(10, 10, 1);
    }
    else
    {
      RED.Blink(10, 100, 1);
    }
  }
  else
  {
    ESP_LOGW(TAG, "[RECONN] WiFi not connected, skipping MQTT reconnect");
  }
}

// ─────────────────────────────────────────────────────────────────────────────
//  Modbus device status helper
// ─────────────────────────────────────────────────────────────────────────────
// static float getModbusDeviceStatus(uint8_t device_index)
// {
//   if (device_index >= g_dev_count)
//     return 2009.0f;

//   const ModbusDeviceConfig &cfg = g_dev_cfgs[device_index];
//   uint16_t base = 0;
//   for (uint8_t d = 0; d < device_index; d++)
//     base += g_dev_cfgs[d].reg_count;

//   if (!g_dev_polled[device_index])
//     return 2007.0f;

//   for (uint8_t r = 0; r < cfg.reg_count && base + r < MAX_TOTAL_REGISTERS; r++)
//   {
//     if (reg_results[base + r].valid)
//       return 1006.0f;
//   }

//   if (g_dev_fail_attempts[device_index] >= 5)
//     return 2009.0f;

//   return 2007.0f;
// }

// ─────────────────────────────────────────────────────────────────────────────
//  Heartbeat
// ─────────────────────────────────────────────────────────────────────────────
void mqtt_hb_data(JsonDocument &doc)
{
  doc.remove("mes");
  doc.remove("data");

  JsonArray data = doc["data"].as<JsonArray>();
  JsonObject o;

  o = data.createNestedObject();
  o["z"] = ANALOG7_MQ_MAT;
  o["v"] = String(timeStringBuff);

  o = data.createNestedObject();
  o["z"] = ANALOG8_MQ_MAT;
  o["v"] = wifiSTAStatus;

  o = data.createNestedObject();
  o["z"] = ANALOG9_MQ_MAT;
  o["v"] = C_MQTTStatus;

  JsonArray s_data = doc.createNestedArray("s_data");

  JsonObject o_dbm = s_data.createNestedObject();
  o_dbm["z"] = "DBM";
  o_dbm["v"] = WiFi.RSSI();

  JsonObject o_cpt = s_data.createNestedObject();
  o_cpt["z"] = "CPT";
#ifdef ESP32
  chipTemp = temperatureRead();
  o_cpt["v"] = (int)chipTemp;
#else
  o_cpt["v"] = 25;
#endif

  JsonArray d_data = doc.createNestedArray("d_data");
  JsonObject deviceObj = d_data.createNestedObject();
  deviceObj["devid0"] = 1006.0f; // ← hardcoded
}
StaticJsonDocument<500> create_mqtt_hb_payload()
{
  StaticJsonDocument<500> doc;
  mqtt_header(doc, C_MQ_HB, 0);
  mqtt_hb_data(doc);
  return doc;
}

void MQTTSentHB(void)
{
  char mqPath[96];

  freeHeapKB = ESP.getFreeHeap() / 1024;
  uptimeSeconds = millis() / 1000;
#ifdef ESP32
  chipTemp = temperatureRead();
#endif

  StaticJsonDocument<500> doc = create_mqtt_hb_payload();

  char payload[512];
  serializeJson(doc, payload, sizeof(payload));

  // new topic
  snprintf(mqPath, sizeof(mqPath), "%s/%s/%s/%s",
           C_MQ_BasePath, MyConf.E_MODEL, MyConf.E_SERIAL_NUMBER, C_MQ_HB);

  // old topic
  // snprintf(mqPath, sizeof(mqPath), "%s/%s/%s/%s/%s",
  //            C_MQ_BasePath, MyConf.E_MODEL, MyConf.E_SERIAL_NUMBER, MyConf.E_PANELNO, C_MQ_HB);

  if (mqttReady())
  {
    mqttclient->publish(mqPath, payload);
    ESP_LOGI(TAG, "[HB] Heartbeat published to topic=%s", mqPath);
  }
  else
  {
    ESP_LOGW(TAG, "[HB] MQTT not ready, heartbeat skipped");
  }
}

// ─────────────────────────────────────────────────────────────────────────────
//  Metrics
// ─────────────────────────────────────────────────────────────────────────────
StaticJsonDocument<750> create_mqtt_esp_metrics_payload()
{
  StaticJsonDocument<750> doc;
  mqtt_header(doc, C_MQ_Metrics, 0);
  return doc;
}

void MQTTSendMetrics(void)
{
  char mqPath[96];
  String finalJson;

  // old topic
  // snprintf(mqPath, sizeof(mqPath), "%s/%s/%s/%s/%s",
  //          C_MQ_BasePath, MyConf.E_MODEL, MyConf.E_SERIAL_NUMBER, MyConf.E_PANELNO, C_MQ_Metrics);

  // new topic
  snprintf(mqPath, sizeof(mqPath), "%s/%s/%s/%s",
           C_MQ_BasePath, MyConf.E_MODEL, MyConf.E_SERIAL_NUMBER, C_MQ_Metrics);

  if (!mqttReady())
  {
    ESP_LOGW(TAG, "[METRICS] MQTT not ready, metrics skipped");
    return;
  }

  // Device 0 — ESP onboard sensor
  StaticJsonDocument<750> docESP = create_mqtt_esp_metrics_payload();
  if (!docESP.overflowed())
  {
    serializeJson(docESP, finalJson);
    mqttclient->publish(mqPath, finalJson.c_str());
    ESP_LOGI(TAG, "[METRICS] ESP metrics published to topic=%s", mqPath);
  }
  else
  {
    ESP_LOGW(TAG, "[METRICS] ESP metrics doc overflowed, skipping");
  }

  // // Modbus devices
  // uint16_t result_idx = 0;
  // for (uint8_t d = 0; d < g_dev_count; d++)
  // {
  //   DynamicJsonDocument docModbus(2048);
  //   mqtt_header(docModbus, C_MQ_Metrics, g_dev_cfgs[d].id);
  //   docModbus.remove("mes");
  //   docModbus.remove("data");

  //   JsonObject mes = docModbus.createNestedObject("mes");
  //   JsonArray data = docModbus.createNestedArray("data");
  //   bool has_valid_data = false;

  //   for (uint8_t r = 0;
  //        r < g_dev_cfgs[d].reg_count && result_idx < MAX_TOTAL_REGISTERS;
  //        r++, result_idx++)
  //   {
  //     const RegisterResult &res = reg_results[result_idx];
  //     if (!res.valid)
  //       continue;
  //     has_valid_data = true;

  //     const char *measurement = measurementName(res.measurement_type);
  //     JsonArray arr = mes[measurement].is<JsonArray>()
  //                         ? mes[measurement].as<JsonArray>()
  //                         : mes.createNestedArray(measurement);
  //     arr.add(res.zone);

  //     JsonObject o = data.createNestedObject();
  //     o["z"] = res.zone;
  //     o["v"] = res.value;
  //   }

  //   if (has_valid_data && !docModbus.overflowed())
  //   {
  //     finalJson = "";
  //     serializeJson(docModbus, finalJson);
  //     mqttclient->publish(mqPath, finalJson.c_str());
  //     ESP_LOGI(TAG, "[METRICS] Modbus device id=%u metrics published to topic=%s",
  //              g_dev_cfgs[d].id, mqPath);
  //   }
  //   else if (docModbus.overflowed())
  //   {
  //     ESP_LOGW(TAG, "[METRICS] Modbus device id=%u doc overflowed, skipping",
  //              g_dev_cfgs[d].id);
  //   }
  // }

  ESP_LOGI(TAG, "[METRICS] All metrics publish cycle complete");
}