#include "eeprom-conf.h"
#include "chip-info/chip-info.h"
#include "ver-mgmt/ver-mgmt.h"
#include <stdint.h>

#define MAX_EEPROM_BYTES 1024

static const char *TAG = "EEPROM";

MYCONF_IP MyConf;

char d_c;
word d_w;
unsigned int d_i;
unsigned long d_l;
char d_st[5];
float d_f = 0.0f;

// #define MAX_OTHER_PARA 33 - Moved to eeprom-conf.h
/*const*/ struct PROTOCOL_CMD_HNDL OtherSysPara[] = {
    {MYCONF_PANELNO_COMMAND, D_STR, 10, &d_c, &d_w, &d_i, MyConf.E_PANELNO, &d_f, "Panel Number", "PANELNO", 0, 0, false},
    {MYCONF_WIFI_SSID_COMMAND, D_STR, 20, &d_c, &d_w, &d_i, MyConf.E_SSID, &d_f, "WiFi SSID", "SSID", 1, 1, false},
    {MYCONF_WIFI_PSWD_COMMAND, D_STR, 20, &d_c, &d_w, &d_i, MyConf.E_WPSWD, &d_f, "WiFi PSWD", "WPSWD", 1, 1, false},
    {MYCONF_DHCP_COMMAND, D_CHAR, 3, &MyConf.E_DHCP, &d_w, &d_i, d_st, &d_f, "DHCP", "DHCP", 1, 1, false},
    {MYCONF_DEVICE_IP_COMMAND, D_STR, 20, &d_c, &d_w, &d_i, MyConf.E_MYIP, &d_f, "Device IP", "MYIP", 1, 1, false},
    {MYCONF_GATEWAY_COMMAND, D_STR, 20, &d_c, &d_w, &d_i, MyConf.E_GW, &d_f, "Gateway", "GW", 1, 1, false},
    {MYCONF_SUBNET_COMMAND, D_STR, 20, &d_c, &d_w, &d_i, MyConf.E_NM, &d_f, "Subnet", "NM", 1, 1, false},
    {MYCONF_DNS_COMMAND, D_STR, 20, &d_c, &d_w, &d_i, MyConf.E_DNS, &d_f, "DNS", "DNS", 1, 1, false},
    {MYCONF_APNAME_COMMAND, D_STR, 20, &d_c, &d_w, &d_i, MyConf.E_MYSSID, &d_f, "AP Name", "MY_SSID", 1, 1, false},
    {MYCONF_ASPSWD_COMMAND, D_STR, 20, &d_c, &d_w, &d_i, MyConf.E_MYPSWD, &d_f, "AP PSWD", "MY_PSWD", 1, 1, false},
    {MYCONF_MQTT_SERVER_COMMAND, D_STR, 30, &d_c, &d_w, &d_i, MyConf.E_MQTT_SERVER, &d_f, "MQTT Server", "MQTT_SERVER", 1, 0, false},
    {MYCONF_MQTT_PORT_COMMAND, D_INT, 10, &d_c, &d_w, &MyConf.E_MQTT_PORT, d_st, &d_f, "MQTT Port", "MQTT_PORT", 1, 0, false},
    {MYCONF_MQTT_USERNAME_COMMAND, D_STR, 20, &d_c, &d_w, &d_i, MyConf.E_MQTT_USER, &d_f, "MQTT Username", "MQTT_USER", 1, 0, false},
    {MYCONF_MQTT_PSWD_COMMAND, D_STR, 20, &d_c, &d_w, &d_i, MyConf.E_MQTT_PASS, &d_f, "MQTT PSWD", "MQTT_PASS", 1, 0, false},
    {MYCONF_HOSTNAME_COMMAND, D_STR, 20, &d_c, &d_w, &d_i, MyConf.E_HOSTNAME, &d_f, "HOSTNAME", "HOSTNAME", 1, 1, false},
    {MYCONF_SSL_COMMAND, D_INT, 10, &d_c, &d_w, &MyConf.E_SSL, d_st, &d_f, "MQTT SSL", "MQTT_SSL", 0, 0, true},
    {MYCONF_SERIAL_NUMBER_COMMAND, D_STR, 30, &d_c, &d_w, &d_i, MyConf.E_SERIAL_NUMBER, &d_f, "Serial Number", "SERIAL_NUMBER", 0, 0, true},
    {MYCONF_MODEL_COMMAND, D_STR, 20, &d_c, &d_w, &d_i, MyConf.E_MODEL, &d_f, "Model", "MODEL", 0, 0, true},
    {MYCONF_HTTP_URL_COMMAND, D_STR, 128, &d_c, &d_w, &d_i, MyConf.E_HTTP_URL, &d_f, "HTTP Push URL", "HTTP_URL", 1, 1, false},
    {MYCONF_SITE_ID_COMMAND, D_STR, 10, &d_c, &d_w, &d_i, MyConf.E_SITE_ID, &d_f, "Site ID", "SITE_ID", 0, 0, false},
    {MYCONF_DEVICE_ID_COMMAND, D_STR, 10, &d_c, &d_w, &d_i, MyConf.E_DEVICE_ID, &d_f, "Device ID", "DEVICE_ID", 1, 1, false},
    {MYCONF_HEADER_CFG_COMMAND, D_STR, 128, &d_c, &d_w, &d_i, MyConf.E_HEADER_CFG, &d_f, "Header Config", "HEADER_CFG", 1, 1, false},
    {MYCONF_RFID_POWER_COMMAND, D_INT, 10, &d_c, &d_w, &MyConf.E_RFID_POWER, d_st, &d_f, "RFID Power (0-30)", "RFID_POWER", 1, 1, false},
    {MYCONF_RFID_WORK_MODE_COMMAND, D_INT, 10, &d_c, &d_w, &MyConf.E_RFID_WORK_MODE, d_st, &d_f, "RFID Work Mode", "RFID_WORK_MODE", 1, 1, false},
    {MYCONF_WIFI_LED_ENABLE_COMMAND, D_INT, 3, &d_c, &d_w, &MyConf.E_WIFI_LED_ENABLE, d_st, &d_f, "WiFi LED Indicator", "WIFI_LED_ENABLE", 1, 1, false},
    {MYCONF_READER_LED_ENABLE_COMMAND, D_INT, 3, &d_c, &d_w, &MyConf.E_READER_LED_ENABLE, d_st, &d_f, "Reader LED", "READER_LED_ENABLE", 1, 1, false},
    {MYCONF_READER_BUZZER_ENABLE_COMMAND, D_INT, 3, &d_c, &d_w, &MyConf.E_READER_BUZZER_ENABLE, d_st, &d_f, "Reader Buzzer", "READER_BUZZER", 1, 1, false},
    {MYCONF_READER_TYPE_COMMAND, D_INT, 10, &d_c, &d_w, &MyConf.E_READER_TYPE, d_st, &d_f, "Reader Type", "READER_TYPE", 1, 1, false},
    {MYCONF_RSSI_THRESHOLD_COMMAND, D_INT, 10, &d_c, &d_w, &MyConf.E_RSSI_THRESHOLD_DBM, d_st, &d_f, "RSSI Threshold (dBm)", "RSSI_THRESHOLD_DBM", 1, 1, false},
    {MYCONF_CHIP_ID_COMMAND, D_INT, 20, &d_c, &d_w, &MyConf.E_CHIP_ID, d_st, &d_f, "Chip ID", "CHIP_ID", 0, 0, true}};

int writeEEPROM(int loc, int count, char *data)
{
    /**
     * @brief write parameter value to EEPROM at given location
     *
     * @param loc int location in the EEPROM to begin write
     * @param count int  size of MYCONF_IP MyConf
     * @param data char *  data to be written to the EEPROM
     *
     * @return count int
     *
     * @note  This function call when any changes in EEPROM parameter value. Used EEPROM.commit() to save changes.
     *
     */
    int i;
    if (loc + count > MAX_EEPROM_BYTES)
        return (-1);
    for (i = 0; i < count; i++)
    {
        EEPROM.write(i + loc, data[i]);
        delay(10);
        yield(); // Watchdog to avoid restart....
    }
    EEPROM.commit();
    return (count);
}

int readEEPROM(int loc, int count, char *data)
{
    /**
     * @brief Read data from EEPROM at specified location
     *
     * @param loc int location in the EEPROM from where data to be read
     * @param count int  size of MYCONF_IP MyConf
     * @param data char *   where the read data will be stored
     *
     * @return count int
     *
     * @note  This function call when read EEPROM parameter value.
     *
     */
    int i;
    char x;
    if (loc + count > MAX_EEPROM_BYTES)
        return (-1);
    for (i = 0; i < count; i++)
    {
        x = EEPROM.read(i + loc);
        data[i] = x;
    }
    return (count);
}

char *getParameter(int pos, char *str)
{
    /**
     * @brief Retrieves a parameter value from the 'OtherSysPara' structure
     *
     * @param pos int index of parameter value from the 'OtherSysPara'
     * @param str char * a pointer containig parameter value
     *
     * @return str  parametr value
     *
     * @note handle 'OtherSysPara' structure including binery, integer, long, and string
     *
     */
    switch (OtherSysPara[pos].Type)
    {
    case D_BIN:
    case D_CHAR:
        sprintf(str, "%d", *OtherSysPara[pos].VChar);
        break;
    case D_WORD:
        sprintf(str, "%d", *OtherSysPara[pos].VWord);
        break;
    case D_LONG:
    case D_INT:
        if (OtherSysPara[pos].command == MYCONF_RSSI_THRESHOLD_COMMAND) {
            sprintf(str, "%ld", (long)*OtherSysPara[pos].VLong);
        } else {
            sprintf(str, "%d", (int)*OtherSysPara[pos].VLong);
        }
        break;
    case D_FLOAT:
        sprintf(str, "%f", *OtherSysPara[pos].VFloat);
        break;
    case D_STR:
        sprintf(str, "%s", OtherSysPara[pos].VStr);
        break;
    }
    return (str);
}

/**
 * @brief Retrieves the parameter value corresponding to the given command and stores it in the provided string.
 *
 * @param command The command associated with the parameter to retrieve.
 * @param str A pointer to the string where the parameter value will be stored.
 */
void get_parameter(int command, char *str)
{
    for (int i = 0; i < MAX_OTHER_PARA; i++)
    {
        if (OtherSysPara[i].command == command)
        {
            switch (OtherSysPara[i].Type)
            {
            case D_BIN:
            case D_CHAR:
                sprintf(str, "%d", *OtherSysPara[i].VChar);
                break;
            case D_WORD:
                sprintf(str, "%d", *OtherSysPara[i].VWord);
                break;
            case D_LONG:
            case D_INT:
                if (OtherSysPara[i].command == MYCONF_RSSI_THRESHOLD_COMMAND) {
                    sprintf(str, "%ld", (long)*OtherSysPara[i].VLong);
                } else {
                    sprintf(str, "%d", (int)*OtherSysPara[i].VLong);
                }
                break;
            case D_FLOAT:
                sprintf(str, "%f", *OtherSysPara[i].VFloat);
                break;
            case D_STR:
                sprintf(str, "%s", OtherSysPara[i].VStr);
                break;
            }
        }
    }
}

char *setParameter(int pos, char *str)
{
    /**
     * @brief set parameter value in 'OtherSysPara' structure
     *
     * @param pos int index value in the 'OtherSysPara' structure
     * @param str char *  containing the value to be set
     *
     * @return str parameter value
     *
     * @note function handle different data type `D_BIN`, `D_WORD`, `D_LONG`, `D_STR`
     *
     */
    switch (OtherSysPara[pos].Type)
    {
    case D_BIN:
    case D_CHAR:
        *OtherSysPara[pos].VChar = (char)atoi(str);
        break;
    case D_WORD:
        *OtherSysPara[pos].VWord = (word)atoi(str);
        break;
    case D_LONG:
    case D_INT:
        if (OtherSysPara[pos].command == MYCONF_RSSI_THRESHOLD_COMMAND) {
            *OtherSysPara[pos].VLong = (unsigned int)(int32_t)atoi(str);
        } else {
            *OtherSysPara[pos].VLong = (int)atoi(str);
        }
        break;
    case D_FLOAT:
        *OtherSysPara[pos].VFloat = (float)atof(str);
        break;
    case D_STR:
        strncpy(OtherSysPara[pos].VStr, str, OtherSysPara[pos].Len);
        break;
    }
    return (str);
}

void set_parameter(int command, char *str)
{
    for (int i = 0; i < MAX_OTHER_PARA; i++)
    {
        if (OtherSysPara[i].command == command)
        {
            switch (OtherSysPara[i].Type)
            {
            case D_BIN:
            case D_CHAR:
                *OtherSysPara[i].VChar = (char)atoi(str);
                break;
            case D_WORD:
                *OtherSysPara[i].VWord = (word)atoi(str);
                break;
            case D_LONG:
            case D_INT:
                if (OtherSysPara[i].command == MYCONF_RSSI_THRESHOLD_COMMAND) {
                    *OtherSysPara[i].VLong = (unsigned int)(int32_t)atoi(str);
                } else {
                    *OtherSysPara[i].VLong = (int)atoi(str);
                }
                break;
            case D_FLOAT:
                *OtherSysPara[i].VFloat = (float)atof(str);
                break;
            case D_STR:
                strncpy(OtherSysPara[i].VStr, str, OtherSysPara[i].Len);
                break;
            }
        }
    }
}

/*--------------------------------------------------------------------------*/

// https://tinkerman.cat/post/eeprom-rotation-for-esp8266-and-esp32/

void writeDefaultValue(void)
{
    /**
     * @brief Writes default configuration values to `MyConf` and saves them to EEPROM.
     *
     * @param
     *
     * @return void/null
     *
     * @note this function doest return any value, and  used to save configuration data to EEPROM
     *
     */
    strncpy(MyConf.E_PANELNO, "111111", 10);
    strncpy(MyConf.E_SSID, "iAM-RnD", 20);
    strncpy(MyConf.E_WPSWD, "1234567890", 20);
    MyConf.E_DHCP = 1;
    strncpy(MyConf.E_MYIP, " ", 20);
    strncpy(MyConf.E_NM, "255.255.255.0", 20);
    strncpy(MyConf.E_GW, "10.129.2.1", 20);
    strncpy(MyConf.E_DNS, "192.168.1.139", 20);
    snprintf(MyConf.E_MYSSID, 25, "IES-%s", C_MAC_str);
    strncpy(MyConf.E_MYPSWD, "12345678", 20);
    strncpy(MyConf.E_MQTT_SERVER, "mqtt.vidyutt.io", 30);
    MyConf.E_MQTT_PORT = 8883;
    strncpy(MyConf.E_MQTT_USER, "admin", 20);
    strncpy(MyConf.E_MQTT_PASS, "admin123", 20);
    strncpy(MyConf.E_HOSTNAME, "CO2-TH-Controller", 20);
    MyConf.E_CHIP_ID = C_Chip;
    MyConf.E_SSL = 1;
    snprintf(MyConf.E_SERIAL_NUMBER, sizeof(MyConf.E_SERIAL_NUMBER), MAC_16by2_lcd); // Default serial number
    snprintf(MyConf.E_MODEL, sizeof(MyConf.E_MODEL), "%s", Model);
    strncpy(MyConf.E_HTTP_URL, "", 128);
    strncpy(MyConf.E_SITE_ID, "", 10);
    strncpy(MyConf.E_DEVICE_ID, "", 10);
    strncpy(MyConf.E_HEADER_CFG, "", 128);
    MyConf.E_RFID_POWER = 15;
    MyConf.E_RFID_WORK_MODE = 0;
    MyConf.E_WIFI_LED_ENABLE = 1;
    MyConf.E_READER_LED_ENABLE = 1;
    MyConf.E_READER_BUZZER_ENABLE = 1;
    MyConf.E_READER_TYPE = 0; // 0 = STR-02
    MyConf.E_RSSI_THRESHOLD_DBM = (unsigned int)-60; // reject STR-02 RSSI stronger than -60 dBm
    writeEEPROM(0, sizeof(MyConf), (char *)&MyConf);

} // end of WriteDefaultValue  loop

void printMyConfigValue(void)
{
    /**
     * @brief Prints the configuration values
     *
     * @param
     *
     * @return void
     *
     */
    char tstr[256];
    for (int i = 0; i < MAX_OTHER_PARA; i++)
    {
        // Skip printing Panel Number and Site ID
        if (OtherSysPara[i].command == MYCONF_PANELNO_COMMAND || OtherSysPara[i].command == MYCONF_SITE_ID_COMMAND)
        {
            continue;
        }

        switch (OtherSysPara[i].Type)
        {
        case D_BIN:
        case D_CHAR:
            sprintf(tstr, "%d", *OtherSysPara[i].VChar);
            ESP_LOGI("CONFIG-PARAM", "%s: %c", OtherSysPara[i].ParaName, (char)atoi(tstr));
            break;
        case D_WORD:
            sprintf(tstr, "%d", *OtherSysPara[i].VWord);
            ESP_LOGI("CONFIG-PARAM", "%s: %c", OtherSysPara[i].ParaName, (word)atoi(tstr));
            break;
        case D_LONG:
        case D_INT:
            sprintf(tstr, "%d", *OtherSysPara[i].VLong);
            ESP_LOGI("CONFIG-PARAM", "%s: %d", OtherSysPara[i].ParaName, (int)atoi(tstr));
            break;
        case D_STR:
            sprintf(tstr, "%s", OtherSysPara[i].VStr);
            if (strstr(OtherSysPara[i].ParaName, "PSWD") != NULL ||
                strstr(OtherSysPara[i].ParaName, "Password") != NULL ||
                strcmp(OtherSysPara[i].ParaName, "MQTT Username") == 0) {
                ESP_LOGI("CONFIG-PARAM", "%s: <redacted>", OtherSysPara[i].ParaName);
            } else {
                ESP_LOGI("CONFIG-PARAM", "%s: %s", OtherSysPara[i].ParaName, tstr);
            }
            break;
        }
    }
}

void Modify_settable(int command, char set)
{
    for (int i = 0; i < MAX_OTHER_PARA; i++)
    {
        if (OtherSysPara[i].command == command)
        {
            OtherSysPara[i].Settable = set;
        }
    }
}

void Modify_enable(int command, char en)
{
    for (int i = 0; i < MAX_OTHER_PARA; i++)
    {
        if (OtherSysPara[i].command == command)
        {
            OtherSysPara[i].enable = en;
        }
    }
}