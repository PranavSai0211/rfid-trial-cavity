#ifndef MQTT_CONFIG
#define MQTT_CONFIG

#include "Arduino.h"
#include "WiFiClient.h"
#include "WiFiClientSecure.h"     
#include "PubSubClient.h"
#include "input-config/input-config.h"

extern PubSubClient *mqttclient;
extern int C_MQTTStatus;
extern char C_MQTTClId[25];

void MQTTSetup(void);
void MQTTLoop(void);
void MQTTReconnect(void);
void MQTTStartReconnectTask(void);
void MQTTSentHB(void);
void MQTTSendMetrics(void);
void MQTTSendAllInput(Input inPinA[MAX_INPUT], Input inPin[MAX_INPUT]);
void MQTTSendAlert(const char *zone, bool pinStatus);

#endif