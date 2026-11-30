#ifndef EEPROM_CONFIG
#define EEPROM_CONFIG

#include "Arduino.h"
#include "Arduino.h"
#include "EEPROM.h"

enum command
{
  MYCONF_PANELNO_COMMAND = 0,
  MYCONF_WIFI_SSID_COMMAND = 1,
  MYCONF_WIFI_PSWD_COMMAND = 2,
  MYCONF_DHCP_COMMAND = 3,
  MYCONF_DEVICE_IP_COMMAND = 4,
  MYCONF_GATEWAY_COMMAND = 5,
  MYCONF_SUBNET_COMMAND = 6,
  MYCONF_DNS_COMMAND = 7,
  MYCONF_APNAME_COMMAND = 8,
  MYCONF_ASPSWD_COMMAND = 9,
  MYCONF_MQTT_SERVER_COMMAND = 10,
  MYCONF_MQTT_PORT_COMMAND = 11,
  MYCONF_MQTT_USERNAME_COMMAND = 12,
  MYCONF_MQTT_PSWD_COMMAND = 13,
  MYCONF_HOSTNAME_COMMAND = 14,
  MYCONF_SSL_COMMAND = 15,
  MYCONF_SERIAL_NUMBER_COMMAND = 21,
  MYCONF_MODEL_COMMAND = 24,
  MYCONF_HTTP_URL_COMMAND = 45,
  MYCONF_SITE_ID_COMMAND = 46,
  MYCONF_DEVICE_ID_COMMAND = 47,
  MYCONF_HEADER_CFG_COMMAND = 48,
  MYCONF_CHIP_ID_COMMAND = 63,
  MYCONF_RFID_POWER_COMMAND = 64,
  MYCONF_RFID_WORK_MODE_COMMAND = 65,
  MYCONF_WIFI_LED_ENABLE_COMMAND = 66,
  MYCONF_READER_LED_ENABLE_COMMAND = 67,
  MYCONF_READER_BUZZER_ENABLE_COMMAND = 68,
    MYCONF_READER_TYPE_COMMAND = 69,
    MYCONF_RSSI_THRESHOLD_COMMAND = 70,
};

__packed typedef struct
{
  unsigned int E_CHIP_ID;
  char E_PANELNO[10];
  char E_SSID[20];
  char E_WPSWD[20];
  char E_DHCP;
  char E_MYIP[20];
  char E_GW[20];
  char E_NM[20];
  char E_DNS[20];
  char E_MYSSID[25];
  char E_MYPSWD[20];
  char E_MQTT_SERVER[30]; //"192.168.2.22"
  unsigned int E_MQTT_PORT;
  char E_MQTT_USER[20];
  char E_MQTT_PASS[20];
  char E_HOSTNAME[20];
  unsigned int E_SSL;
  char E_SERIAL_NUMBER[30];
  char E_MODEL[20];
  char E_HTTP_URL[128];
  char E_SITE_ID[10];
  char E_DEVICE_ID[10];
  char E_HEADER_CFG[128];
  unsigned int E_RFID_POWER;
  unsigned int E_RFID_WORK_MODE;
  unsigned int E_WIFI_LED_ENABLE;
  unsigned int E_READER_LED_ENABLE;
  unsigned int E_READER_BUZZER_ENABLE;
    unsigned int E_READER_TYPE;
    // Appended to preserve offsets of existing EEPROM configuration fields.
    unsigned int E_RSSI_THRESHOLD_DBM; // signed dBm value stored as 32-bit two's complement
} MYCONF_IP;

extern MYCONF_IP MyConf;

extern char d_c;
extern word d_w;
extern unsigned int d_i;
extern unsigned long d_l;
extern char d_st[5];
extern float d_f;

#define D_CHAR 'C'
#define D_WORD 'W'
#define D_LONG 'L'
#define D_INT 'I'
#define D_STR 'S'
#define D_BIN 'B'
#define D_FLOAT 'F'

__packed struct PROTOCOL_CMD_HNDL
{
  int command;
  char Type;
  char Len;
  char *VChar;
  __packed word *VWord;
  __packed unsigned int *VLong;
  char *VStr;
  __packed float *VFloat;
  char ParaName[32];
  char ParaCode[32];
  char Settable;
  char enable;
  bool devset;
};

#define MAX_OTHER_PARA 30

extern /*const*/ struct PROTOCOL_CMD_HNDL OtherSysPara[MAX_OTHER_PARA];

// extern "C" {

int writeEEPROM(int, int, char *);
int readEEPROM(int, int, char *);
char *getParameter(int, char *);
void get_parameter(int command, char *str);
char *setParameter(int, char *);
void writeDefaultValue(void);
void printMyConfigValue(void);
void Modify_settable(int command, char set);
void Modify_enable(int command, char en);
void set_parameter(int command, char *str);
// }

#endif
