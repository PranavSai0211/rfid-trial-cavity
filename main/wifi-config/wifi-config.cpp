#include "wifi-config.h"
#include "esp_log.h"
#include "WiFi.h"
#include "ESPmDNS.h"
#include "wifi-config.h"
#include "timer-config/timer-config.h"
#include "http-config/http-config.h"

#define MATCH_RECOUNT 5

static bool g_network_connected_with_ip = false;
static constexpr uint32_t WIFI_RECONNECT_DELAY_MS = 5000;

// Configuration strings originate in fixed-size EEPROM fields.  Copying them
// with strncpy(..., destination_size) can read beyond a non-terminated field.
static void copy_config_string(char *destination, size_t destination_size,
                               const char *source, size_t source_size)
{
    if (destination == nullptr || destination_size == 0)
    {
        return;
    }

    size_t length = 0;
    while (source != nullptr && length < source_size && source[length] != '\0')
    {
        ++length;
    }

    if (length >= destination_size)
    {
        length = destination_size - 1;
    }

    if (source != nullptr && length > 0)
    {
        memcpy(destination, source, length);
    }
    destination[length] = '\0';
}

bool configurations_ok = true; // If any of the configuration fails, this will be set to false
IPAddress wifi_ip;             // Object to store IP Address
IPAddress wifi_gw;             // Object to store Gateway Address
IPAddress wifi_subnet;         // Object to store subnet
IPAddress wifi_dns1;           // Object to store DNS1 Address
IPAddress wifi_dns2;           // Object to store DNS2 Address

uint8_t network_mode = 0; // Variable to store Network Mode

uint8_t dhcp_status; // Variable to store DHCP status

char *wifi_ssid; // Variable to store STA SSID
char *wifi_pass; // Variable to store STA Password

char *ap_ssid; // Variable to store AP SSID
char *ap_pass; // Variable to store AP Password

const char *set_dns2 = "8.8.8.8"; // Default DNS

char *mdns_name; // Variable to store mDNS name

bool wifi_init = false; // Variable to store wifi init status
static const char *TAG = "WIFI";

/*****************************/

/* Function Declarations */

/**
 * @brief Initialize WiFi settings and allocate memory for SSID and password.
 *
 * This function sets up the WiFi component by initializing the log levels
 * for WiFi related logs. It also allocates memory for storing the SSID
 * and password for both the STA and AP modes, if they have not been allocated
 * yet. After successful initialization and memory allocation, it sets the
 * wifi_init flag to true.
 *
 * @note The allocated memory for SSID and password is 30 bytes each.
 * @note Initialise wifi related pointer variables in this function.
 * @note Call this function in any entry point functions such as connect_to_wifi_dynamic, connect_to_wifi_static, etc.
 */
void init_wifi();

/**
 * @brief Attempt to connect to the specified WiFi network.
 *
 * This function disconnects any existing WiFi connection, then
 * attempts to connect to the specified network using the provided
 * SSID and password.
 *
 * @param ssid The SSID of the network to connect to.
 * @param pass The password of the network to connect to.
 **********************/

void init_wifi()
{
    ESP_LOGI(TAG, "Initialising WiFi");
    esp_log_level_set("wifi", ESP_LOG_NONE);
    esp_log_level_set("wifi_init", ESP_LOG_NONE);

    if (wifi_ssid == nullptr)
    {
        wifi_ssid = (char *)malloc(30);
        ESP_LOGD(TAG, "[%s: %s: %d] Allocated memory to wifi_ssid", __FILE__, __ASSERT_FUNC, __LINE__);
    }

    if (wifi_pass == nullptr)
    {
        wifi_pass = (char *)malloc(30);
        ESP_LOGD(TAG, "[%s: %s: %d] Allocated memory to wifi_pass", __FILE__, __ASSERT_FUNC, __LINE__);
    }

    if (ap_ssid == nullptr)
    {
        ap_ssid = (char *)malloc(30);
        ESP_LOGD(TAG, "[%s: %s: %d] Allocated memory to ap_ssid", __FILE__, __ASSERT_FUNC, __LINE__);
    }

    if (ap_pass == nullptr)
    {
        ap_pass = (char *)malloc(30);
        ESP_LOGD(TAG, "[%s: %s: %d] Allocated memory to ap_pass", __FILE__, __ASSERT_FUNC, __LINE__);
    }

    wifi_init = true;
}

bool configure_network_details(char *set_ip, char *set_gw, char *set_subnet, char *set_dns)
{

    if (wifi_ip.fromString(set_ip))
    {
        ESP_LOGI(TAG, "Setting IP: %s", (wifi_ip.toString()).c_str());
    }
    else
    {
        ESP_LOGE(TAG, "Failed to parse IP Address");
        configurations_ok = false;
    }

    if (wifi_gw.fromString(set_gw))
    {
        ESP_LOGI(TAG, "Setting Gateway: %s", (wifi_gw.toString()).c_str());
    }
    else
    {
        ESP_LOGE(TAG, "Failed to parse Gateway");
        configurations_ok = false;
    }

    if (wifi_subnet.fromString(set_subnet))
    {
        ESP_LOGI(TAG, "Setting Subnet: %s", (wifi_subnet.toString()).c_str());
    }
    else
    {
        ESP_LOGE(TAG, "Failed to parse Subnet");
        configurations_ok = false;
    }

    if (wifi_dns1.fromString(set_dns))
    {
        ESP_LOGI(TAG, "Setting DNS: %s", (wifi_dns1.toString()).c_str());
    }
    else
    {
        ESP_LOGE(TAG, "Failed to parse DNS");
        configurations_ok = false;
    }

    if (wifi_dns2.fromString(set_dns2))
    {
        ESP_LOGI(TAG, "Configured DNS2: %s", (wifi_dns2.toString()).c_str());
    }
    else
    {
        ESP_LOGE(TAG, "Failed to parse DNS2");
        configurations_ok = false;
    }
    return configurations_ok;
}

void connect_to_wifi(char *ssid, char *pass)
{

    if (wifi_ssid != nullptr)
    {
        strncpy(wifi_ssid, ssid, strlen(ssid) + 1);
    }
    else
    {
        ESP_LOGE(TAG, "Failed to configure SSID");
        return;
    }

    if (wifi_pass != nullptr)
    {
        strncpy(wifi_pass, pass, strlen(pass) + 1);
    }
    else
    {
        ESP_LOGE(TAG, "Failed to configure Password");
        return;
    }

    network_mode = WIFI_MODE_STA;
    if (WiFi.getMode() != WIFI_MODE_NULL && WiFi.status() == WL_CONNECTED)
    {
        WiFi.disconnect();
    }
    WiFi.mode(WIFI_MODE_APSTA);
    WiFi.setAutoReconnect(true);
    WiFi.begin(wifi_ssid, wifi_pass);
    ESP_LOGI(TAG, "Station connection started for %s", wifi_ssid);
}

void connect_to_wifi_dynamic(char *ssid, char *pass)
{
    if (!wifi_init)
        init_wifi();

    ESP_LOGI(TAG, "Attempting Connection to %s on DHCP", ssid);

    dhcp_status = 1;

    connect_to_wifi(ssid, pass);
}

void connect_to_wifi_static(char *ssid, char *pass, char *set_ip, char *set_gw, char *set_subnet, char *set_dns)
{
    if (!wifi_init)
        init_wifi();

    ESP_LOGI(TAG, "Attempting Connection to %s using Network Details", ssid);

    dhcp_status = 0;

    if (!configure_network_details(set_ip, set_gw, set_subnet, set_dns))
    {
        ESP_LOGE(TAG, "Failed to parse network details");
        ESP_LOGE(TAG, "Failed to configure Network Details");
        connect_to_wifi_dynamic(ssid, pass);
        return;
    }
    else
    {
        WiFi.config(wifi_ip, wifi_gw, wifi_subnet, wifi_dns1, wifi_dns2);
        IPAddress ip = WiFi.localIP();
        ESP_LOGI(TAG, "Configured IP: %s", ip.toString().c_str());
        connect_to_wifi(ssid, pass);
    }
}

String get_ip_address()
{
    return WiFi.localIP().toString();
}

String get_connection_status()
{
    String status;
    switch (WiFi.status())
    {
    case WL_CONNECTED:
        status = "CONNECTED";
        break;
    case WL_NO_SSID_AVAIL:
        status = "NO SSID";
        break;
    case WL_CONNECT_FAILED:
        status = "CONNECTION FAILED";
        break;
    case WL_DISCONNECTED:
        status = "DISCONNECTED";
        break;
    case WL_CONNECTION_LOST:
        status = "CONNECTION LOST";
        break;
    default:
        status = "UNKNOWN";
    }
    return status;
}

int get_connection_status_raw()
{
    return WiFi.status();
}

String get_connection_strength()
{
    int rssi = WiFi.RSSI();
    String strength;
    if (rssi >= -60)
    {
        strength = "STRONG";
    }
    else if (rssi < -60 && rssi >= -80)
    {
        strength = "FAIR";
    }
    else
    {
        strength = "WEAK";
    }
    return strength;
}

int get_connection_strength_raw()
{
    return WiFi.RSSI();
}

void reconnect_to_wifi()
{

    if (network_mode != WIFI_MODE_STA) // network_mode = 1
    {
        return;
    }

    int status = get_connection_status_raw();

    ESP_LOGI(TAG, "WiFi Connection Status: %d | %s", get_connection_status_raw(), get_connection_status().c_str());
    ESP_LOGI(TAG, "WiFi Connection Strength: %d | %s", get_connection_strength_raw(), get_connection_strength().c_str());

    if (status != WL_CONNECTED)
    {
        if (dhcp_status == 1)
        {
            connect_to_wifi_dynamic(wifi_ssid, wifi_pass);
        }
        if (dhcp_status == 0)
        {
            connect_to_wifi_static(wifi_ssid, wifi_pass, (char *)wifi_ip.toString().c_str(), (char *)wifi_gw.toString().c_str(), (char *)wifi_subnet.toString().c_str(), (char *)wifi_dns1.toString().c_str());
        }
    }
}

void enable_hotspot(char *hotspot_ssid, char *hotspot_pass)
{
    if (!wifi_init)
        init_wifi();

    if (ap_ssid != nullptr)
    {
        strncpy(ap_ssid, hotspot_ssid, strlen(hotspot_ssid) + 1);
    }
    else
    {
        ESP_LOGE(TAG, "Failed to configure SSID");
        return;
    }

    if (ap_pass != nullptr)
    {
        strncpy(ap_pass, hotspot_pass, strlen(hotspot_pass) + 1);
    }
    else
    {
        ESP_LOGE(TAG, "Failed to configure Password");
        return;
    }

    ESP_LOGI(TAG, "Enabling Hotspot: %s", ap_ssid);

    network_mode = WIFI_MODE_AP; // network_mode = 2
    if (WiFi.getMode() != WIFI_MODE_NULL && WiFi.status() == WL_CONNECTED)
    {
        WiFi.disconnect();
    }
    WiFi.mode(WIFI_MODE_AP);

    const char *pass_to_use = ap_pass;
    if (strlen(ap_pass) > 0 && strlen(ap_pass) < 8)
    {
        ESP_LOGE(TAG, "AP password is too short (<8 chars); using the configured fallback password");
        pass_to_use = "12345678";
    }
    WiFi.softAP(ap_ssid, pass_to_use);
}

uint get_connected_clients()
{
    return WiFi.softAPgetStationNum();
}

int get_network_mode()
{
    return network_mode;
}

void disconnect_wifi()
{
    ESP_LOGI(TAG, "Disconnecting from %s", wifi_ssid);
    network_mode = 0;
    WiFi.disconnect();
}

void set_mdns(char *set_mdns_name)
{

    if (mdns_name == nullptr)
    {
        mdns_name = (char *)malloc(strlen(set_mdns_name) + 1);
    }
    if (!(mdns_name == nullptr))
    {
        strncpy(mdns_name, set_mdns_name, strlen(set_mdns_name) + 1);
    }
    if (MDNS.begin(mdns_name))
    {
        ESP_LOGI(TAG, "Set up mDNS as %s", mdns_name);
    }
    else
    {
        ESP_LOGE(TAG, "Failed to setup mDNS");
    }
}

String get_ap_ip()
{
    if (network_mode == 2)
    {
        return ((WiFi.softAPIP()).toString());
    }
    return "0.0.0.0";
}

Wifi_config::Wifi_config()
{
    ESP_LOGI(TAG, "Initialising WiFi");
}

void Wifi_config::initialize(char *ssid, char *pass, bool dhcp, const char *set_ip, const char *set_gw, const char *set_subnet, const char *set_dns, const char *AP_ssid, const char *AP_pass)
{
    // set the esp level t none
    esp_log_level_set("wifi", ESP_LOG_NONE);
    esp_log_level_set("wifi_init", ESP_LOG_NONE);
    WiFi.persistent(false);
    WiFi.setAutoReconnect(true);
    // Avoid modem-sleep timing problems during association and keep reconnects
    // responsive. This device is mains-powered.
    WiFi.setSleep(false);

    this->Static_config_ok = true;

    // set dhcp status
    this->dhcp_status = dhcp;
    ESP_LOGI(TAG, "DHCP INPUT FROM USER: %d", dhcp_status);

    // disconnected reason
    this->setupWiFiEventHandler();

    // copy ssid variable to wifi_ssid and print it
    copy_config_string(this->wifi_ssid, sizeof(this->wifi_ssid), ssid, 20);
    if (strcmp(this->wifi_ssid, "") == 0)
    {
        ESP_LOGE(TAG, " SSID is not initialized.....(ssid value not received)");
        this->wifi_init = false;
    }

    else
    {

        ESP_LOGD(TAG, "[%s: %s: %d] SSID initialized: %s", __FILE__, __ASSERT_FUNC, __LINE__, this->wifi_ssid);
    }

    // copy pass variable to wifi_pass and print it
    copy_config_string(this->wifi_pass, sizeof(this->wifi_pass), pass, 20);
    if (strcmp(this->wifi_pass, "") == 0)
    {
        ESP_LOGE(TAG, " Password is not initialized.....(password value not received)");
        this->wifi_init = false;
    }

    else
    {

        ESP_LOGD(TAG, "Station password configured");
    }

    // copy AP_ssid variable to ap_ssid and print it
    copy_config_string(this->ap_ssid, sizeof(this->ap_ssid), AP_ssid, 25);

    if (strcmp(this->ap_ssid, "") == 0)
    {
        ESP_LOGE(TAG, " AP SSID is not initialized.....(ap ssid value not received)");
    }

    else
    {

        ESP_LOGD(TAG, "[%s: %s: %d] AP SSID initialized: %s", __FILE__, __ASSERT_FUNC, __LINE__, this->ap_ssid);
    }

    // copy AP_pass variable to ap_pass and print it
    copy_config_string(this->ap_pass, sizeof(this->ap_pass), AP_pass, 20);
    if (strcmp(this->ap_pass, "") == 0)
    {
        ESP_LOGE(TAG, " AP Password is not initialized.....(ap password not received)");
    }

    else
    {

        ESP_LOGD(TAG, "Access-point password configured");
    }

    // call configure_network_details function to configure network details
    configure_network_details(set_ip, set_gw, set_subnet, set_dns);

    wifi_init = true; // Variable to store wifi init status
}

void Wifi_config::configure_network_details(const char *set_ip, const char *set_gw, const char *set_subnet, const char *set_dns)
{
    // copy set_ip variable to wifi_ip and print it
    this->wifi_ip.fromString(set_ip);
    if (strcmp(set_ip, "") == 0 || strcmp(set_ip, " ") == 0)
    {
        if (!this->dhcp_status)
        {
            ESP_LOGE(TAG, " ip is not initialized.....(wifi_ip not received)");
        }
        else
        {
            ESP_LOGD(TAG, " Static IP not provided (DHCP enabled)");
        }
        this->Static_config_ok = false;
    }
    else
    {
        ESP_LOGD(TAG, "[%s: %s: %d] ip  initialized: %s", __FILE__, __ASSERT_FUNC, __LINE__, (this->wifi_ip.toString()).c_str());
    }

    // copy set_gw variable to wifi_gw and print it
    this->wifi_gw.fromString(set_gw);

    if (strcmp(set_gw, "") == 0 || strcmp(set_gw, " ") == 0)
    {
        if (!this->dhcp_status)
        {
            ESP_LOGE(TAG, " gate way is not initialized.....(wifi gateway not received)");
        }
        else
        {
            ESP_LOGD(TAG, " Static Gateway not provided (DHCP enabled)");
        }
        this->Static_config_ok = false;
    }
    else
    {
        ESP_LOGD(TAG, "[%s: %s: %d] gate way is  initialized: %s", __FILE__, __ASSERT_FUNC, __LINE__, (this->wifi_gw.toString()).c_str());
    }

    // copy set_subnet variable to wifi_subnet and print it
    this->wifi_subnet.fromString(set_subnet);

    if (strcmp(set_subnet, "") == 0 || strcmp(set_subnet, " ") == 0)
    {
        if (!this->dhcp_status)
        {
            ESP_LOGE(TAG, " subnet is not initialized.....(wifi subnet not received)");
        }
        this->Static_config_ok = false;
    }
    else
    {
        ESP_LOGD(TAG, "[%s: %s: %d] subnet  initialized: %s", __FILE__, __ASSERT_FUNC, __LINE__, (this->wifi_subnet.toString()).c_str());
    }

    // copy set_dns variable to wifi_dns1 and print it
    this->wifi_dns1.fromString(set_dns);
    if (strcmp(set_dns, "") == 0 || strcmp(set_dns, " ") == 0)
    {
        if (!this->dhcp_status)
        {
            ESP_LOGE(TAG, " dns1 is not initialized.....(wifi dns1 not received)");
        }
        this->Static_config_ok = false;
    }
    else
    {
        ESP_LOGD(TAG, "[%s: %s: %d] dns1  initialized: %s", __FILE__, __ASSERT_FUNC, __LINE__, (this->wifi_dns1.toString()).c_str());
    }

    this->wifi_dns2.fromString(set_dns2);
    if (strcmp(set_dns2, "") == 0 || strcmp(set_dns2, " ") == 0)
    {
        if (!this->dhcp_status)
        {
            ESP_LOGE(TAG, " dns2 is not initialized.....(wifi dns2 not received)");
        }
        this->Static_config_ok = false;
    }
    else
    {
        ESP_LOGD(TAG, "[%s: %s: %d] dns2  initialized: %s", __FILE__, __ASSERT_FUNC, __LINE__, (this->wifi_dns2.toString()).c_str());
    }

    if (this->Static_config_ok == false)
    {
        this->dhcp_status = true;
        ESP_LOGI(TAG, "static configuration status to false, enabling DHCP.");
    }
}

void Wifi_config::connect_to_WiFi(char *ssid, char *pass)
{
    ESP_LOGI(TAG, "Connecting to WiFi Station Mode");
    this->network_mode = WIFI_MODE_APSTA;
    WiFi.mode(WIFI_MODE_APSTA);
    WiFi.setSleep(false);
    WiFi.softAPConfig(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1), IPAddress(255, 255, 255, 0));
    const char *pass_to_use = this->ap_pass;
    if (strlen(this->ap_pass) > 0 && strlen(this->ap_pass) < 8)
    {
        pass_to_use = "12345678";
    }
    WiFi.softAP(this->ap_ssid, pass_to_use, 1, 0, 4);
    WiFi.setAutoReconnect(false);
    WiFi.begin(ssid, pass);
    this->next_reconnect_at_ms = millis() + WIFI_RECONNECT_DELAY_MS;
    ESP_LOGI(TAG, "Station connection started for %s", ssid);
}

#include <esp_netif.h>

void Wifi_config::connect_to_WiFi_Dynamic(char *ssid, char *pass)
{
    dhcp_status = true;
    ESP_LOGI(TAG, "Attempting Connection to %s on DHCP", ssid);
    connect_to_WiFi(ssid, pass);
}

void Wifi_config::connect_to_WiFi_Static(char *ssid, char *pass)
{

    ESP_LOGI(TAG, "Attempting Connection to %s using Static Network Details", ssid);
    dhcp_status = false;
    WiFi.config(this->wifi_ip, this->wifi_gw, this->wifi_subnet, this->wifi_dns1, this->wifi_dns2);
    IPAddress ip = WiFi.localIP();
    ESP_LOGI(TAG, "Configured IP: %s", ip.toString().c_str());
    connect_to_WiFi(ssid, pass);
}

void Wifi_config::force_connect(const char *ssid, const char *pass, int use_dhcp)
{
    this->force_reconnect_requested = true;
    ESP_LOGI(TAG, "Force Wi-Fi connection requested");

    if (ssid != nullptr && strlen(ssid) > 0)
    {
        strncpy(this->wifi_ssid, ssid, sizeof(this->wifi_ssid) - 1);
        this->wifi_ssid[sizeof(this->wifi_ssid) - 1] = '\0';
    }
    if (pass != nullptr)
    {
        strncpy(this->wifi_pass, pass, sizeof(this->wifi_pass) - 1);
        this->wifi_pass[sizeof(this->wifi_pass) - 1] = '\0';
    }
    if (use_dhcp >= 0)
    {
        this->dhcp_status = (use_dhcp != 0);
    }

    WiFi.disconnect(false);
    vTaskDelay(pdMS_TO_TICKS(100));

    this->network_mode = WIFI_MODE_APSTA;
    WiFi.mode(WIFI_MODE_APSTA);
    WiFi.setSleep(false);
    WiFi.softAPConfig(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1), IPAddress(255, 255, 255, 0));
    const char *pass_to_use = this->ap_pass;
    if (strlen(this->ap_pass) > 0 && strlen(this->ap_pass) < 8)
    {
        pass_to_use = "12345678";
    }
    WiFi.softAP(this->ap_ssid, pass_to_use, 1, 0, 4);

    WiFi.setAutoReconnect(false);
    if (this->dhcp_status)
    {
        ESP_LOGI(TAG, "Force connecting to %s on DHCP", this->wifi_ssid);
        WiFi.config(INADDR_NONE, INADDR_NONE, INADDR_NONE);
    }
    else
    {
        ESP_LOGI(TAG, "Force connecting to %s using Static Network", this->wifi_ssid);
        WiFi.config(this->wifi_ip, this->wifi_gw, this->wifi_subnet, this->wifi_dns1, this->wifi_dns2);
    }

    WiFi.begin(this->wifi_ssid, this->wifi_pass);
    this->next_reconnect_at_ms = millis() + WIFI_RECONNECT_DELAY_MS;
    ESP_LOGI(TAG, "Force connection started for %s", this->wifi_ssid);
}

void Wifi_config::enable_hotspot(char *AP_ssid, char *AP_pass)
{

    ESP_LOGI(TAG, "Enabling Hotspot: %s", this->ap_ssid);
    // Enabling Hotspot
    this->network_mode = WIFI_MODE_AP; // network_mode = 2
    if (WiFi.getMode() != WIFI_MODE_NULL && WiFi.status() == WL_CONNECTED)
    {
        WiFi.disconnect();
    }
    WiFi.mode(WIFI_MODE_AP);

    const char *pass_to_use = AP_pass;
    if (AP_pass != nullptr && strlen(AP_pass) > 0 && strlen(AP_pass) < 8)
    {
        ESP_LOGE(TAG, "AP password is too short (<8 chars); using the configured fallback password");
        pass_to_use = "12345678";
    }
    WiFi.softAP(AP_ssid, pass_to_use);
    this->hotspot_on_at = (millis() / 1000); // this variable store the value of time in ms
    ESP_LOGI(TAG, "hotspot on at %d s", (this->hotspot_on_at));
}

uint Wifi_config::get_connected_clients()
{
    return WiFi.softAPgetStationNum();
}

bool Wifi_config::Enable_config_hotspot()
{
    // in this function we are enabling hotspot
    this->enable_hotspot(this->ap_ssid, this->ap_pass);

    /* in this for loop we are checking the clients are connected
     *or not if not connect any device to hotspot during hotspot_config_time
     *then it will return false*/
    for (uint8_t i = 0; i < this->hotspot_config_time; i++)
    {

        uint clients_connected = this->get_connected_clients();
        delay(1000);

        if (clients_connected > 0)
        {
            ESP_LOGI(TAG, "Clients are connected");
            return true;
        }

        if (i == this->hotspot_config_time)
        {
            ESP_LOGI(TAG, "Clients are not connected");
            return false;
        }
    }
    return false;
}

void Wifi_config::WiFi_loop()
{

    // in this function we are checking the network mode if netowrk mode is station then we are checking the connection status
    if (this->network_mode == WIFI_MODE_STA)
    {
        // connection status variable is store the wifi status.
        uint8_t connection_status = this->get_connection_status_raw();

        // in this function we are checking connection status if connection status is not connected then we are checking the dhcp status
        if (connection_status != WL_CONNECTED &&
            (WiFi.softAPgetStationNum() == 0 || this->force_reconnect_requested) &&
            static_cast<int32_t>(millis() - this->next_reconnect_at_ms) >= 0)
        {
            this->reconnect_count += 1;
            this->next_reconnect_at_ms = millis() + WIFI_RECONNECT_DELAY_MS;
            ESP_LOGI(TAG, "Trying to reconnect to Wi-Fi...");
            WiFi.reconnect();
        }
        // in this function we are checking connection status if connection status is connected then we are checking the reconnect count
        if (this->reconnect_count >= this->match_reconnect_count)
        {
            // Reconnect-count log suppressed.
            if (this->callback_reconnect_time_out != nullptr)
            {
                this->callback_reconnect_time_out();
            }
        }
    }

    // in this function we are checking the network mode if netowrk mode is hotspot then we are checking the connected clients
    else if (this->network_mode == WIFI_MODE_AP)
    {
        // current_time_in_ms store the current time in seconds from burned program in esp
        unsigned long current_time_in_ms = (millis() / 1000);

        // clients_connected store the AP point connected clients.
        uint clients_connected = this->get_connected_clients();

        // in this function we are checking the connected clients if connected clients are greater than 0 then we are log the number of connected clients
        if (clients_connected > 0)
        {

            if (this->clients != clients_connected)
            {
                if (this->on_hotspot_client_call_back != nullptr)
                {
                    this->on_hotspot_client_call_back();
                }
                this->clients = clients_connected;
                clients_connected = 0;
                ESP_LOGI(TAG, "Clients are connected: %d", this->clients);
            }
        }
        // in this function we are checking the connected clients if connected clients are less than 0 then we are checking the time

        else
        {
            // in this function we are checking the time if time is greater than hotspot_config_time then we are connecting to wifi station mode

            if ((current_time_in_ms - this->hotspot_on_at) > this->hotspot_config_time)
            {
                ESP_LOGI(TAG, "Clients are not connected and time is up to connect to wifi station mode");

                if (this->dhcp_status == true)
                {
                    ESP_LOGI(TAG, "Connecting to WiFi over dhcp");
                    this->connect_to_WiFi_Dynamic(this->wifi_ssid, this->wifi_pass);
                }
                else
                {

                    ESP_LOGI(TAG, "Connecting to WiFi using Static Network");
                    this->connect_to_WiFi_Static(this->wifi_ssid, this->wifi_pass);
                }
            }
        }
    }
}

int Wifi_config::get_connection_status_raw()
{
    return WiFi.status();
}

void Wifi_config::Start_wifi_process(uint8_t hotspot_config_time, void (*on_connect)(), void (*on_disconnect)(), void (*on_client_hotspot)(), void (*reconnect_time_out)(), uint8_t match_reconnect_count)
{

    this->match_reconnect_count = match_reconnect_count;

    // if wifi_init is false then we are returning and  logging the error "wifi is not initialized"
    if (wifi_init == false)
    {
        ESP_LOGE(TAG, "WiFi is not initialized");
        return;
    }

    // if user input fuction null then call back fuction =  default function which define in class
    // else assign it user input.
    // taking input from user and passing it to class variable on_connect
    if (on_connect == NULL)
    {
        this->on_connect_call_back = Wifi_config::on_connect;
    }
    else
    {
        this->on_connect_call_back = on_connect;
    }

    // taking input from user and passing it to class variable on_disconnect
    if (on_disconnect == NULL)
    {
        this->on_disconnect_call_back = Wifi_config::on_disconnect;
    }
    else
    {
        this->on_disconnect_call_back = on_disconnect;
    }

    // taking input from user and passing it to class variable on_client_hotspot
    if (on_client_hotspot == NULL)
    {
        this->on_hotspot_client_call_back = Wifi_config::on_hotspot_client;
    }
    else
    {
        this->on_hotspot_client_call_back = on_client_hotspot;
    }

    if (reconnect_time_out == NULL)
    {
        this->callback_reconnect_time_out = Wifi_config::reconnect_limit_reached;
    }
    else
    {
        this->callback_reconnect_time_out = reconnect_time_out;
    }

    this->hotspot_config_time = hotspot_config_time;

    // Start in dual AP+STA mode so Hotspot is ALWAYS accessible for configuration
    WiFi.mode(WIFI_MODE_APSTA);
    WiFi.setSleep(false);
    WiFi.softAPConfig(IPAddress(192, 168, 4, 1), IPAddress(192, 168, 4, 1), IPAddress(255, 255, 255, 0));
    const char *pass_to_use = this->ap_pass;
    if (strlen(this->ap_pass) > 0 && strlen(this->ap_pass) < 8)
    {
        pass_to_use = "12345678";
    }
    WiFi.softAP(this->ap_ssid, pass_to_use, 1, 0, 4);
    this->network_mode = WIFI_MODE_APSTA;
    ESP_LOGI(TAG, "Hotspot active: SSID=%s, IP=%s", this->ap_ssid, WiFi.softAPIP().toString().c_str());

    // Connect station in background if SSID is configured
    if (strlen(this->wifi_ssid) > 0 && strcmp(this->wifi_ssid, "") != 0)
    {
        if (this->dhcp_status == true)
        {
            ESP_LOGI(TAG, "Connecting to WiFi over DHCP: %s", this->wifi_ssid);
            connect_to_WiFi_Dynamic(this->wifi_ssid, this->wifi_pass);
        }
        else
        {
            ESP_LOGI(TAG, "Connecting to WiFi using Static Network: %s", this->wifi_ssid);
            connect_to_WiFi_Static(this->wifi_ssid, this->wifi_pass);
        }
    }
    else
    {
        ESP_LOGI(TAG, "No Station SSID configured; running in standalone Hotspot mode");
    }
}

void Wifi_config::on_connect()
{
    ESP_LOGD(TAG, "[%s: %s: %d] on_connect callback is not initialized", __FILE__, __ASSERT_FUNC, __LINE__);
}

void Wifi_config::on_disconnect()
{
    ESP_LOGD(TAG, "[%s: %s: %d] on_disconnect callback is not initialized", __FILE__, __ASSERT_FUNC, __LINE__);
}

void Wifi_config::on_hotspot_client()
{
    ESP_LOGD(TAG, "[%s: %s: %d] on_hotspot_client callback is not initialized", __FILE__, __ASSERT_FUNC, __LINE__);
}

void Wifi_config::reconnect_limit_reached()
{
    // Reconnect callback warning suppressed.
}

void Wifi_config::onWiFiEvent(WiFiEvent_t event, WiFiEventInfo_t info)
{
    // to store the disconnection reason
    const char *disconnected_reason = NULL;

    // when connect to WiFi then call the on call back function
    if (event == ARDUINO_EVENT_WIFI_STA_CONNECTED)
    {
        ESP_LOGI("NETWORK", "Wi-Fi connected");
        if (this->on_connect_call_back != nullptr)
        {
            this->on_connect_call_back();
        }
        // Reset the reconnect count
        this->reconnect_count = 0;
    }

    if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP)
    {
        ESP_LOGI(TAG, "STA received IP address");
        
        IPAddress localIP = WiFi.localIP();
        IPAddress gatewayIP = WiFi.gatewayIP();
        IPAddress subnetIP = WiFi.subnetMask();
        IPAddress dnsIP = WiFi.dnsIP(0);
        int rssi = WiFi.RSSI();

        ESP_LOGI("NETWORK", "IP = %s", localIP.toString().c_str());
        ESP_LOGI("NETWORK", "Gateway = %s", gatewayIP.toString().c_str());
        ESP_LOGI("NETWORK", "Subnet = %s", subnetIP.toString().c_str());
        ESP_LOGI("NETWORK", "DNS = %s", dnsIP.toString().c_str());
        ESP_LOGI("NETWORK", "RSSI = %d dBm", rssi);

        if (!g_network_connected_with_ip)
        {
            g_network_connected_with_ip = true;
            http_push_notify_reconnect();
        }
        this->force_reconnect_requested = false;
        this->next_reconnect_at_ms = 0;
        
        bool perform_override = (!this->dhcp_status && this->wifi_dns1 != IPAddress(0,0,0,0));
        
        if (perform_override)
        {
            ESP_LOGI(TAG, "Overriding DNS server to: %s", (this->wifi_dns1.toString()).c_str());
            esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
            if (netif)
            {
                esp_netif_dns_info_t dns;
                dns.ip.type = ESP_IPADDR_TYPE_V4;
                dns.ip.u_addr.ip4.addr = (uint32_t)this->wifi_dns1;
                esp_netif_set_dns_info(netif, ESP_NETIF_DNS_MAIN, &dns);
                
                if (this->wifi_dns2 != IPAddress(0,0,0,0))
                {
                    dns.ip.u_addr.ip4.addr = (uint32_t)this->wifi_dns2;
                    esp_netif_set_dns_info(netif, ESP_NETIF_DNS_BACKUP, &dns);
                }
            }
        }
        trigger_ntp_sync_event();
    }

    if (event == ARDUINO_EVENT_WIFI_AP_STACONNECTED)
    {
        if (!this->force_reconnect_requested)
        {
            ESP_LOGI(TAG, "Hotspot client connected! Halting station scanning to keep Hotspot connection 100%% stable.");
            WiFi.setAutoReconnect(false);
            WiFi.disconnect(false);
        }
        else
        {
            ESP_LOGI(TAG, "Hotspot client connected, but force reconnect in progress - keeping station connecting.");
        }
    }

    if (event == ARDUINO_EVENT_WIFI_AP_STADISCONNECTED)
    {
        ESP_LOGI(TAG, "Hotspot client disconnected.");
    }

    // when disconnect WiFi then call the disconnect call back function and also store the this string in to class variable disconnect_reason.
    if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED)
    {
        bool was_connected = g_network_connected_with_ip;
        g_network_connected_with_ip = false;
        wifi_err_reason_t reason = static_cast<wifi_err_reason_t>(info.wifi_sta_disconnected.reason);
        disconnected_reason = WiFi.disconnectReasonName(reason);
        this->last_disconnected_reason = disconnected_reason;

        if (reason == WIFI_REASON_NO_AP_FOUND)
        {
            this->force_reconnect_requested = false;
            WiFi.setAutoReconnect(false);
            WiFi.disconnect(false);
        }
        this->next_reconnect_at_ms = millis() + WIFI_RECONNECT_DELAY_MS;

        // Only trigger disconnect callback if we were actually previously connected
        if (was_connected && this->on_disconnect_call_back != nullptr)
        {
            this->on_disconnect_call_back();
        }

        // Rate-limit the log message: only log if we were connected, or once every 60 seconds
        static uint32_t last_disconnect_log_ms = 0;
        uint32_t now_ms = millis();
        if (was_connected || (now_ms - last_disconnect_log_ms >= 60000) || last_disconnect_log_ms == 0)
        {
            last_disconnect_log_ms = now_ms;
            ESP_LOGW(TAG, "WiFi station disconnected/searching (reason: %s). Next log in 60s.", disconnected_reason);
        }
        if (reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
            reason == WIFI_REASON_AUTH_EXPIRE ||
            reason == WIFI_REASON_ASSOC_FAIL)
        {
            ESP_LOGW(TAG, "Check the station password and AP settings: use a 2.4 GHz WPA2-Personal/WPA2-WPA3 transition SSID.");
        }
        switch (reason)
        {
            case WIFI_REASON_UNSPECIFIED:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: UNSPECIFIED - No specific reason given", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_AUTH_EXPIRE:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: AUTH_EXPIRE - Authentication expired", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_AUTH_LEAVE:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: AUTH_LEAVE - Left AP voluntarily", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_ASSOC_EXPIRE:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: ASSOC_EXPIRE - Association expired", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_ASSOC_TOOMANY:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: ASSOC_TOOMANY - Too many stations associated", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_NOT_AUTHED:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: NOT_AUTHED - Station not authenticated", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_NOT_ASSOCED:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: NOT_ASSOCED - Station not associated", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_ASSOC_LEAVE:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: ASSOC_LEAVE - Disconnected due to station leaving", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_ASSOC_NOT_AUTHED:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: ASSOC_NOT_AUTHED - Associated but not authenticated", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_DISASSOC_PWRCAP_BAD:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: DISASSOC_PWRCAP_BAD - Power capabilities mismatch", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_DISASSOC_SUPCHAN_BAD:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: DISASSOC_SUPCHAN_BAD - Unsupported channel", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_MIC_FAILURE:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: MIC_FAILURE - Message Integrity Check failure", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: 4WAY_HANDSHAKE_TIMEOUT - WPA 4-way handshake timeout", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_GROUP_KEY_UPDATE_TIMEOUT:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: GROUP_KEY_UPDATE_TIMEOUT - Group key update timed out", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_IE_IN_4WAY_DIFFERS:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: IE_IN_4WAY_DIFFERS - IE mismatch in handshake", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_GROUP_CIPHER_INVALID:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: GROUP_CIPHER_INVALID - Invalid group cipher", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_PAIRWISE_CIPHER_INVALID:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: PAIRWISE_CIPHER_INVALID - Invalid pairwise cipher", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_AKMP_INVALID:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: AKMP_INVALID - Invalid AKMP (authentication method)", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_UNSUPP_RSN_IE_VERSION:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: UNSUPP_RSN_IE_VERSION - Unsupported RSN IE version", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_INVALID_RSN_IE_CAP:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: INVALID_RSN_IE_CAP - Invalid RSN capabilities", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_802_1X_AUTH_FAILED:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: 802_1X_AUTH_FAILED - 802.1X authentication failed", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_CIPHER_SUITE_REJECTED:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: CIPHER_SUITE_REJECTED - Cipher suite rejected", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_NO_AP_FOUND:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: NO_AP_FOUND - No AP found in scan", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_BEACON_TIMEOUT:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: BEACON_TIMEOUT - Beacon not received in time", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            case WIFI_REASON_ROAMING:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: ROAMING - Roaming event triggered disconnect", __FILE__, __ASSERT_FUNC, __LINE__);
                break;
            // Add more known reasons here if needed
            default:
                ESP_LOGD(TAG, "%s: %s: %d] Reason: UNKNOWN (%d) - Unhandled disconnect reason", __FILE__, __ASSERT_FUNC, __LINE__, reason);
                break;
        }
    }
}

void Wifi_config::setupWiFiEventHandler()
{
    WiFi.onEvent([this](WiFiEvent_t event, WiFiEventInfo_t info)
                 { this->onWiFiEvent(event, info); });
}
