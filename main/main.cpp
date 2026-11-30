#include "Arduino.h"
#include "esp_log.h"
#include "eeprom-conf/eeprom-conf.h"
#include "chip-info/chip-info.h"
#include "ver-mgmt/ver-mgmt.h"
#include "wifi-config/wifi-config.h"
#include <WiFi.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "network-config/network-config.h"
#include "timer-config/timer-config.h"
#include "led-config/led-config.h"
#include "led-config/matrix-led.h"
#include "async-webserver/async-webserver.h"
// #include "mqtt-config/mqtt-config.h"
#include "ota-server/ota-server.h"
#include "rfid_reader/rfid_reader.h"
#include "http-config/http-config.h"
#include "esp_timer.h"

static const char *TAG = "MAIN";

void callEEPROM(bool writedefault);
void initialization_wifi_server(void *pvParameters);

static esp_timer_handle_t application_tick_timer = nullptr;

static void application_tick_callback(void * /*arg*/)
{
    onTime();
}

void rfid_startup_task(void *pvParameters)
{
    /*
     * Reader is selected by MyConf.E_READER_TYPE:
     * 0 = STR-02 USB
     * 1 = DR90X USB CDC
     * 2 = IDT88 (reserved)
     */
    rfid_reader_config_t rfid_cfg = rfid_reader_get_default_config();

    rfid_cfg.uart_port = UART_NUM_2;
    rfid_cfg.tx_gpio = 17;
    rfid_cfg.rx_gpio = 16;
    rfid_cfg.rs485_direction_gpio = 4;
    rfid_cfg.baud_rate = 115200;
    // Migrate the old 14 dBm project default to the requested 15 dBm default.
    if (MyConf.E_RFID_POWER > 30 || MyConf.E_RFID_POWER == 14) {
        MyConf.E_RFID_POWER = 15;
        writeEEPROM(0, sizeof(MyConf), (char *)&MyConf);
    }

    rfid_cfg.default_power_dbm = static_cast<uint8_t>(MyConf.E_RFID_POWER);

    esp_err_t rfid_err = rfid_reader_init(&rfid_cfg);

    if (rfid_err == ESP_OK)
    {
        ESP_LOGI(TAG, "RFID Reader initialized successfully (type=%u)", MyConf.E_READER_TYPE);

        // Apply the persisted reader setup before accepting tag reports.
        // These settings were previously stored in EEPROM but never sent to
        // the STR-02 module.
        rfid_err = rfid_reader_set_power(rfid_cfg.default_power_dbm);
        if (rfid_err == ESP_OK)
        {
            rfid_err = rfid_reader_set_antenna(rfid_cfg.ant_mask);
        }
        if (rfid_err == ESP_OK)
        {
            uint8_t work_mode = MyConf.E_RFID_WORK_MODE <= 1
                                    ? static_cast<uint8_t>(MyConf.E_RFID_WORK_MODE)
                                    : 0;
            rfid_err = rfid_reader_set_work_mode(work_mode);
        }

        if (rfid_err != ESP_OK)
        {
            ESP_LOGE(TAG, "RFID reader configuration command failed: 0x%X", rfid_err);
        }

        esp_err_t start_err = rfid_reader_start();

        if (start_err != ESP_OK)
        {
            ESP_LOGE(
                TAG,
                "RFID Reader start failed: 0x%X",
                start_err
            );
        }
    }
    else
    {
        ESP_LOGE(
            TAG,
            "RFID Reader init failed: 0x%X",
            rfid_err
        );
    }

    vTaskDelete(NULL);
}

Wifi_config wifi_obj;

void setup()
{
    initArduino();

    // Initialize all indicator GPIOs after Arduino startup.
    POWER_LED.init();
    RED.init();
    GREEN.init();
    WHITE.init();
    ORANGE.init();

    // Keep the power indicator on while the firmware runs.
    POWER_LED.on();

    Serial.begin(115200);

    while (!Serial)
    {
        delay(1);
    }

    esp_log_level_set("*", ESP_LOG_INFO);
    esp_log_level_set("wifi", ESP_LOG_NONE);
    esp_log_level_set("wifi_init", ESP_LOG_NONE);

    getChipInfo();
    get_mac_id();

    callEEPROM(false);

    xTaskCreate(
        initialization_wifi_server,
        "initialization_wifi_server",
        4096,
        NULL,
        4,
        NULL
    );

    http_push_init();
    matrix_led_init();

#ifdef ENABLE_MQTT
    MQTTSetup();
#endif

    configTime(
        gmtOffset_sec,
        daylightOffset_sec,
        ntpServer
    );

    ESP_LOGI(TAG, "Waiting for Wi-Fi");

    xTaskCreatePinnedToCore(
        rfid_startup_task,
        "rfid_startup_task",
        4096,
        NULL,
        3,
        NULL,
        1
    );

    // A task-dispatch ESP timer avoids the GPTimer ISR allocation failure and
    // permits the UI/input work performed by onTime().
    const esp_timer_create_args_t timer_args = {
        .callback = &application_tick_callback,
        .arg = nullptr,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "application_tick",
        .skip_unhandled_events = false,
    };
    esp_err_t timer_err = esp_timer_create(&timer_args, &application_tick_timer);
    if (timer_err == ESP_OK)
    {
        timer_err = esp_timer_start_periodic(application_tick_timer, 100000);
    }
    if (timer_err != ESP_OK)
    {
        ESP_LOGE(TAG, "Application timer failed to start: 0x%X", timer_err);
    }

#ifdef ENABLE_REMOTE_LOG
    init_custom_logging();
#endif
}

void loop()
{
    wifi_obj.WiFi_loop();

    if (F_OneSec)
    {
        F_OneSec = 0;

        check_ntp_status();

        if (!(T_OneSec % 30))
        {
            if (NetworkMode & NW_STA)
            {
                PollWiFi_STA();
            }

            // Hotspot stays permanently active so user can connect and configure at any time.

            ShowWiFiStatus(NetworkMode);

#ifdef ENABLE_MQTT
            MQTTReconnect();
#endif
        }

        if (C_SaveConfigHTTP)
        {
            ESP_LOGI(TAG, "Writing to EEPROM");

            writeEEPROM(
                0,
                sizeof(MyConf),
                (char *)&MyConf
            );

            if (C_SaveConfigHTTP == 1)
            {
                printMyConfigValue();
            }

            C_SaveConfigHTTP = 0;
        }

        if ((F_ResetDevice != 0) && (C_SaveConfigHTTP == 0))
        {
            if (F_ResetDevice == 2)
            {
                ESP_LOGI(TAG, "Reader Type EEPROM save complete. Restarting Device");
            }
            else
            {
                ESP_LOGI(TAG, "Restarting Device");
            }

            F_ResetDevice = 0;

            delay(1000);

            ESP.restart();
        }
    }

    if (F_OneMin)
    {
        F_OneMin = 0;

        if (!(T_OneSec % 5))
        {
            // Reserved for future use.
        }
        else
        {
            // Reserved for future use.
        }

#ifdef ENABLE_MQTT
        MQTTSendMetrics();
#endif
    }

    if (T_OneMin == 15)
    {
#ifdef ENABLE_MQTT
        MQTTSentHB();
#endif

        T_OneMin = 0;
    }

#ifdef ENABLE_MQTT
    MQTTLoop();
#endif

    if (F_canDownload)
    {
#ifdef ENABLE_OTA
        ESP_LOGI(TAG, "Downloading Firmware Updates");
        ota_update_from_server(server_url.c_str());
#endif

        F_canDownload = false;
    }

    delay(1000);
}

void callEEPROM(bool writedefault)
{
    /**
     * @brief Initializes and checks the EEPROM, loads configuration,
     *        and optionally writes default values.
     *
     * @param writedefault If true, default values are written to EEPROM.
     */

    if (!EEPROM.begin(1024))
    {
        ESP_LOGE(TAG, "Failed to initialize EEPROM");
        return;
    }

    char tStr[256];

    readEEPROM(
        0,
        sizeof(MyConf),
        (char *)&MyConf
    );

    // Sanitize E_HTTP_URL to prevent crash if it contains
    // uninitialized flash values (0xFF)
    bool is_garbage = false;

    for (int i = 0; i < 128; i++)
    {
        unsigned char c =
            (unsigned char)MyConf.E_HTTP_URL[i];

        if (c == 0xFF ||
            (c < 32 && c != '\0') ||
            c >= 127)
        {
            is_garbage = true;
            break;
        }
    }

    if (is_garbage)
    {
        memset(
            MyConf.E_HTTP_URL,
            0,
            sizeof(MyConf.E_HTTP_URL)
        );
    }

    // Sanitize E_SITE_ID
    bool site_garbage = false;

    for (int i = 0; i < 10; i++)
    {
        unsigned char c =
            (unsigned char)MyConf.E_SITE_ID[i];

        if (c == 0xFF ||
            (c < 32 && c != '\0') ||
            c >= 127)
        {
            site_garbage = true;
            break;
        }
    }

    if (site_garbage || MyConf.E_SITE_ID[0] == '\0')
    {
        strncpy(
            MyConf.E_SITE_ID,
            "",
            sizeof(MyConf.E_SITE_ID)
        );
    }

    // Sanitize E_DEVICE_ID
    bool device_garbage = false;

    for (int i = 0; i < 10; i++)
    {
        unsigned char c =
            (unsigned char)MyConf.E_DEVICE_ID[i];

        if (c == 0xFF ||
            (c < 32 && c != '\0') ||
            c >= 127)
        {
            device_garbage = true;
            break;
        }
    }

    if (device_garbage ||
        MyConf.E_DEVICE_ID[0] == '\0')
    {
        strncpy(
            MyConf.E_DEVICE_ID,
            "",
            sizeof(MyConf.E_DEVICE_ID)
        );
    }

    // Sanitize E_HEADER_CFG
    bool header_garbage = false;

    for (int i = 0; i < 128; i++)
    {
        unsigned char c =
            (unsigned char)MyConf.E_HEADER_CFG[i];

        if (c == 0xFF ||
            (c < 32 && c != '\0') ||
            c >= 127)
        {
            header_garbage = true;
            break;
        }
    }

    if (header_garbage)
    {
        memset(
            MyConf.E_HEADER_CFG,
            0,
            sizeof(MyConf.E_HEADER_CFG)
        );
    }

    // LED settings were appended to the persistent configuration.
    // Older devices therefore read 0xFF here; treat any invalid value as enabled.
    if (MyConf.E_WIFI_LED_ENABLE > 1)
    {
        MyConf.E_WIFI_LED_ENABLE = 1;
    }
    if (MyConf.E_READER_LED_ENABLE > 1)
    {
        MyConf.E_READER_LED_ENABLE = 1;
    }
    if (MyConf.E_READER_BUZZER_ENABLE > 1)
    {
        MyConf.E_READER_BUZZER_ENABLE = 1;
    }
    if (MyConf.E_READER_TYPE > 1)
    {
        MyConf.E_READER_TYPE = 0; // Default to STR-02 USB
    }

    const int saved_rssi_threshold = (int32_t)MyConf.E_RSSI_THRESHOLD_DBM;
    if (saved_rssi_threshold < -100 || saved_rssi_threshold > -10) {
        ESP_LOGW(TAG, "Invalid RSSI threshold %d dBm; restoring default -60 dBm", saved_rssi_threshold);
        MyConf.E_RSSI_THRESHOLD_DBM = (unsigned int)-60;
        writeEEPROM(0, sizeof(MyConf), (char *)&MyConf);
    }

    ESP_LOGI(TAG, "Checking for Unique Key");

    get_parameter(63, tStr);

    if ((MyConf.E_CHIP_ID != (uint)C_Chip) ||
        (MyConf.E_CHIP_ID == NULL) ||
        (MyConf.E_CHIP_ID == -1))
    {
        delay(1000);

        ESP_LOGI(TAG, "Writing Defaults");

        writeDefaultValue();

        ESP_LOGI(
            TAG,
            "************* RESET IN PROCESS ***************"
        );

        delay(2000);

        ESP.restart();
    }
    else
    {
        ESP_LOGI(TAG, "Unique Key Found");
    }

    for (int i = 0; i < MAX_OTHER_PARA; i++)
    {
        if (OtherSysPara[i].enable)
        {
            get_parameter(
                OtherSysPara[i].command,
                tStr
            );

            bool sensitive =
                OtherSysPara[i].command == MYCONF_WIFI_PSWD_COMMAND ||
                OtherSysPara[i].command == MYCONF_ASPSWD_COMMAND ||
                OtherSysPara[i].command == MYCONF_MQTT_PSWD_COMMAND;

            ESP_LOGI(TAG, "%s = %s", OtherSysPara[i].ParaName,
                     sensitive ? "[redacted]" : tStr);
        }
    }

    if (writedefault)
    {
        ESP_LOGI(TAG, "Writing Defaults");
        writeDefaultValue();
    }
}

void initialization_wifi_server(void *pvParameters)
{
    NetworkMode = NW_STA | NW_AP;

    wifi_obj.initialize(
        MyConf.E_SSID,
        MyConf.E_WPSWD,
        MyConf.E_DHCP,
        MyConf.E_MYIP,
        MyConf.E_GW,
        MyConf.E_NM,
        MyConf.E_DNS,
        MyConf.E_MYSSID,
        MyConf.E_MYPSWD
    );

    if (MyConf.E_WIFI_LED_ENABLE)
        GREEN.Blink(5, 5, 1);
    else
        GREEN.off();

    wifi_obj.Start_wifi_process(
        15,
        on_connect_callback,
        on_disconnect_callback,
        on_client_connected
    );

    SetupHTTPServer();
    setupDevSetServer();

#ifdef ENABLE_OTA
    setupOTAServer();
#endif

    vTaskDelete(NULL);
}

extern "C" void app_main(void)
{
    setup();

    while (true)
    {
        loop();
    }
}
