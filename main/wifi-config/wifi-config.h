#ifndef WIFI_CONFIG
#define WIFI_CONFIG

#include "Arduino.h"
#include "WiFi.h"
#include "IPAddress.h"
#define MAX_bytes_to_store_string 30

extern "C"
{
    /**
     * @brief Configures the network details for the device.
     *
     * This function attempts to set the IP address, gateway, subnet mask, and DNS
     * addresses for the device using the provided string representations.
     *
     * @param set_ip A string representing the IP address to be set.
     * @param set_gw A string representing the gateway address to be set.
     * @param set_subnet A string representing the subnet mask to be set.
     * @param set_dns A string representing the primary DNS address to be set.
     * @return true if all configurations are successful; false if any configuration fails.
     *
     * The function logs the result of each configuration attempt and returns false
     * if any of the configurations are not successful.
     */
    bool configure_network_details(char *, char *, char *, char *);

    /**
     * @brief Attempt to connect to the specified WiFi network using DHCP.
     *
     * This function disconnects any existing WiFi connection, then
     * attempts to connect to the specified network using the provided
     * SSID and password. The device will obtain an IP address from the
     * network's DHCP server.
     *
     * @param ssid The SSID of the network to connect to.
     * @param pass The password of the network to connect to.
     */
    void connect_to_wifi_dynamic(char *, char *);

    /**
     * @brief Attempt to connect to the specified WiFi network using static IP configuration.
     *
     * This function disconnects any existing WiFi connection, then
     * attempts to connect to the specified network using the provided
     * SSID, password, IP address, gateway, subnet, and DNS server.
     *
     * @param ssid The SSID of the network to connect to.
     * @param pass The password of the network to connect to.
     * @param set_ip The IP address to set for the device.
     * @param set_gw The gateway IP address to set for the device.
     * @param set_subnet The subnet mask to set for the device.
     * @param set_dns The DNS server IP address to set for the device.
     */
    void connect_to_wifi_static(char *, char *, char *, char *, char *, char *);

    /**
     * @brief Get the IP address of the device.
     *
     * This function returns the current IP address assigned to the device
     * by the network. The IP address is returned as a string representation.
     *
     * @return A string representing the device's current IP address.
     */
    String get_ip_address();

    /**
     * @brief Get the current connection status.
     *
     * @return A string indicating the current connection status of the device.
     *         The possible values are:
     *         - "CONNECTED"
     *         - "NO SSID"
     *         - "CONNECTION FAILED"
     *         - "DISCONNECTED"
     *         - "UNKNOWN"
     */
    String get_connection_status();

    /**
     * @brief Retrieves the raw connection status value from the WiFi module.
     *
     * @return The connection status as an integer corresponding to the
     *         wl_status_t enum, which can indicate various states such as
     *         connected, disconnected, etc.
     */
    int get_connection_status_raw();

    /**
     * @brief Returns a string describing the strength of the current connection
     *
     * Returns a string describing the strength of the current connection.
     * The strength is determined by the RSSI (Received Signal Strength Indication)
     * value of the current connection:
     * - STRONG if the RSSI is greater than or equal to -60.
     * - FAIR if the RSSI is less than -60 but greater than or equal to -80.
     * - WEAK if the RSSI is less than -80.
     *
     * @return A string describing the strength of the current connection.
     */

    String get_connection_strength();

    /**
     * @brief Returns the raw RSSI value of the current connection
     *
     * @return The RSSI value, which is a negative number (in decibels).
     */
    int get_connection_strength_raw();

    /**
     * @note Call this function in loop to reconnect to WiFi on disconnection.
     *
     * @brief Reconnects to WiFi using the last used WiFi configuration.
     *
     * If the WiFi connection is not active, this function will attempt to
     * reconnect to the last used WiFi network. If the last used configuration
     * was DHCP, it will call connect_to_wifi_dynamic. If the last used
     * configuration was static, it will call connect_to_wifi_static.
     *
     * @note If the current network mode is AP mode, this function will do nothing.
     */
    void reconnect_to_wifi();

    /**
     * @brief Enables a WiFi hotspot with the given SSID and password.
     *
     * This function sets up the device to operate in Access Point (AP) mode,
     * using the provided SSID and password for the hotspot. It first allocates
     * memory for and stores the SSID and password, then it changes the WiFi
     * mode to AP and starts the hotspot.
     *
     * @param hotspot_ssid The SSID for the hotspot.
     * @param hotspot_pass The password for the hotspot.
     *
     * @note If the memory allocation for SSID or password fails, or if the WiFi
     *       mode change fails, it logs an error and returns without setting up
     *       the hotspot.
     */
    void enable_hotspot(char *, char *);

    /**
     * @brief Retrieves the number of connected clients to the SoftAP.
     *
     * @return uint Number of connected clients.
     */
    uint get_connected_clients();

    /**
     * @brief Retrieves the current network mode.
     *
     * This function returns the current network mode of the device.
     * The possible values are:
     * - WIFI_MODE_STA (1): Station mode
     * - WIFI_MODE_AP (2): Access Point mode
     *
     * @return The current network mode as an integer.
     */
    int get_network_mode();

    /**
     * @brief Disconnects from the currently connected WiFi network.
     *
     * This function logs the SSID of the network being disconnected from
     * and then performs the disconnection operation. It uses the global
     * variable `wifi_ssid` to identify the current network.
     */
    void disconnect_wifi();

    /**
     * @brief Sets the mDNS hostname for the device.
     *
     * This function allocates memory for and assigns the given mDNS name
     * to the global variable `mdns_name`. It then initializes the mDNS
     * service with this name. If the mDNS setup is successful, it logs
     * the configured hostname; otherwise, it logs an error message.
     *
     * @param set_mdns_name The desired mDNS hostname to set.
     *
     * @note If memory allocation for `mdns_name` fails, the function
     *       does not proceed with setting up mDNS.
     */
    void set_mdns(char *);

    /**
     * @brief Gets the IP address of the device in AP mode.
     *
     * This function returns the IP address of the device when it is in AP mode.
     * If the device is not in AP mode, the function returns "0.0.0.0".
     *
     * @return The IP address of the device in AP mode, or "0.0.0.0" if not in AP mode.
     */
    String get_ap_ip();
}

class Wifi_config
{

private:
    bool wifi_init = false;           // Variable to store wifi init status
    bool Static_config_ok = true;     // If any of the configuration fails, this will be set to false
    const char *set_dns2 = "8.8.8.8"; // Default DNS
    uint8_t network_mode = 0;         // Variable to store Network Mode
    bool dhcp_status = true;          // Variable to store DHCP status
    uint8_t hotspot_config_time = 0;  // Configuration-AP timeout in seconds
    int hotspot_on_at = 0;            // Time at which the hotspot was enabled
    uint8_t clients = 0;
    uint8_t last_connection_status = WL_DISCONNECTED;
    const char *last_disconnected_reason = nullptr;
    uint8_t reconnect_count = 0;
    uint8_t match_reconnect_count = 5;
    uint32_t next_reconnect_at_ms = 0;
    bool force_reconnect_requested = false;

    // Declare a function pointer
    void (*on_connect_call_back)() = nullptr;

    void (*on_disconnect_call_back)() = nullptr;

    void (*on_hotspot_client_call_back)() = nullptr;

    void (*callback_reconnect_time_out)() = nullptr;

    /**
     * @brief Enables the configuration hotspot and waits for clients to connect.
     *
     * This function attempts to enable the device as a hotspot using the stored
     * SSID and password. It then waits for a specified amount of time (determined
     * by `hotspot_config_time`) to check if any clients connect to the hotspot.
     * If clients connect within this time, it logs the event and returns true.
     * If no clients connect within the given time, it logs the event and returns false.
     *
     * @return true if clients connect within the specified time; false otherwise.
     */
    bool Enable_config_hotspot();
    /**
     * @brief Returns the raw connection status value from the WiFi module.
     *
     * @return The connection status as an integer corresponding to the
     *         wl_status_t enum, which can indicate various states such as
     *         connected, disconnected, etc.
     */
    int get_connection_status_raw();
    /**
     * @brief Retrieves the number of connected clients to the SoftAP.
     *
     * @return uint Number of connected clients.
     */
    uint get_connected_clients();
    /**
     * @brief Configures the network settings for the WiFi connection.
     *
     * This function sets the IP address, gateway, subnet mask, and DNS server
     * addresses for the device using the provided string parameters. It converts
     * each string representation to an IPAddress object and logs the result.
     * If any of the parameters are empty or invalid, the configuration will be
     * marked as unsuccessful, and the device will use DHCP instead.
     *
     * @param set_ip A string representing the IP address to be set.
     * @param set_gw A string representing the gateway address to be set.
     * @param set_subnet A string representing the subnet mask to be set.
     * @param set_dns A string representing the primary DNS address to be set.
     *
     * @note If any parameter is not initialized, the function logs an error message
     *       and sets the static configuration status to false, enabling DHCP.
     */
    void configure_network_details(const char *set_ip = "", const char *set_gw = "", const char *set_subnet = "", const char *set_dns = "");

    /**
     * @brief Connects to a specified WiFi network in Station mode.
     *
     * This function sets the device to WiFi Station mode, disconnects any existing
     * WiFi connections, and attempts to connect to the network using the provided
     * SSID and password. It waits for a successful connection and logs the result.
     *
     * @param ssid The SSID of the WiFi network to connect to.
     * @param pass The password for the WiFi network.
     */
    void connect_to_WiFi(char *ssid, char *pass);

    /**
     * @brief Connects to the specified WiFi network using DHCP.
     *
     * This method sets the DHCP status to true and attempts to connect
     * to the specified network using the provided SSID and password.
     * It logs the attempt to connect using DHCP and makes use of the
     * connect_to_WiFi method for the actual connection process.
     *
     * @param ssid The SSID of the network to connect to.
     * @param pass The password of the network to connect to.
     */
    void connect_to_WiFi_Dynamic(char *ssid, char *pass);

    /**
     * @brief Connects to the specified WiFi network using static IP configuration.
     *
     * This function disconnects any existing WiFi connection, then
     * attempts to connect to the specified network using the provided
     * SSID and password. The device will use the static IP address,
     * gateway, subnet, and DNS server addresses that were previously
     * configured using wifi__init.
     *
     * @param ssid The SSID of the network to connect to.
     * @param pass The password of the network to connect to.
     */
    void connect_to_WiFi_Static(char *ssid, char *pass);
    /**
     * @brief Callback function triggered when a client connects to the hotspot.
     *
     * This function is called whenever a new client connects to the device's
     * WiFi hotspot. It logs a message indicating that the callback is not
     * yet initialized. Users can override this function to implement custom
     * behavior upon client connection to the hotspot.
     */
    static void on_hotspot_client();
    /**
     * @brief Default callback for WiFi disconnection events.
     *
     * This function is called when the WiFi module disconnects from a network.
     * By default, it logs an informational message indicating that the
     * on_disconnect callback is not initialized. This function can be overridden
     * by the user to provide custom behavior on WiFi disconnection.
     */
    static void on_disconnect();
    /**
     * @brief Default callback for when a connection to WiFi is established
     *
     * This callback is called when the ESP32 connects to a WiFi network.
     * If the user does not provide a callback, this default callback is used.
     * The user can provide a custom callback by passing a function pointer to
     * the set_on_connect method.
     *
     */
    static void on_connect();

public:
    IPAddress wifi_ip;     // Object to store IP Address
    IPAddress wifi_gw;     // Object to store Gateway Address
    IPAddress wifi_subnet; // Object to store subnet
    IPAddress wifi_dns1;   // Object to store DNS1 Address
    IPAddress wifi_dns2;   // Object to store DNS2 Address

    char wifi_ssid[MAX_bytes_to_store_string]; // Make room for null terminator
    char wifi_pass[MAX_bytes_to_store_string]; // Same here

    char ap_ssid[MAX_bytes_to_store_string];   // Variable to store AP SSID
    char ap_pass[MAX_bytes_to_store_string];   // Variable to store AP Password
    const char *disconnect_reason_description; // this variable store the description of disconnection reason

    /**
     * @brief Initialises the WiFi library.
     *
     * This constructor sets up the WiFi library and logs a message to
     * indicate that the WiFi library has been initialised.
     *
     * @note This constructor is only called once, when the Wifi_config
     * object is created.
     */

    Wifi_config();
    /**
     * @brief Initializes the WiFi configuration.
     *
     * This function sets up the WiFi configuration variables and attempts to
     * configure the network details using the provided parameters. The
     * function does not attempt to connect to the network immediately.
     *
     * @param ssid The SSID of the network to connect to.
     * @param pass The password of the network to connect to.
     * @param dhcp Whether to use DHCP (true) or static IP (false).
     * @param set_ip The IP address to set for the device.
     * @param set_gw The gateway IP address to set for the device.
     * @param set_subnet The subnet mask to set for the device.
     * @param set_dns The DNS server IP address to set for the device.
     * @param AP_ssid The SSID of the access point to create.
     * @param AP_pass The password of the access point to create.
     */
    void initialize(char *ssid, char *pass, bool dhcp, const char *set_ip = "", const char *set_gw = "", const char *set_subnet = "", const char *set_dns = "", const char *AP_ssid = "iESG-Device", const char *AP_pass = "12345678");
    /**
     * @brief Starts the WiFi process by enabling a hotspot or connecting to a WiFi network.
     *
     * This function first sets the hotspot configuration time based on the user's input.
     * It then checks if WiFi has been initialized. If not, it logs an error and returns.
     * If WiFi has been initialized, it attempts to enable a configuration hotspot.
     * If the hotspot configuration fails, it attempts to connect to a WiFi network.
     * The connection method (dynamic or static) is determined by the DHCP status.
     * If the hotspot configuration is successful, it logs that the device is connected as an access point.
     *
     * @param hotspot_config_time The time, in seconds, to configure the hotspot.
     */
    void Start_wifi_process(uint8_t hotspot_config_time = 30, void (*on_connect)() = NULL, void (*on_disconnect)() = NULL, void (*on_client_hotspot)() = NULL, void(*reconnect_time_out)() = NULL, uint8_t match_reconnect_count = 5);

    /**
     * @brief Enables the WiFi hotspot mode for the device.
     *
     * This function sets up the device to operate in Access Point (AP) mode using the provided SSID and password.
     * It first disconnects any existing WiFi connections, then sets the WiFi mode to AP, and starts the hotspot
     * with the specified SSID and password. The time at which the hotspot is enabled is recorded.
     *
     * @param AP_ssid The SSID for the hotspot.                         
     * @param AP_pass The password for the hotspot.                     
     *
     * @note This function logs the enabling of the hotspot and records the time in seconds since the device started.
     *       The network mode is set to AP mode, and existing WiFi connections are terminated.
     */
    void enable_hotspot(char *AP_ssid, char *AP_pass);
    /**
     * @brief Runs the WiFi loop to connect to the network.
     *
     * This function is an infinite loop that checks the WiFi connection
     * status and attempts to reconnect if the connection is lost.
     *
     * If the current network mode is STA, it will check if the connection
     * is active and if not, it will attempt to connect using the last
     * used configuration.
     *
     * If the current network mode is AP, it will check if any clients are
     * connected and if not, it will attempt to connect to WiFi station
     * mode after a timeout.
     */
    void WiFi_loop();
    /**
     * @brief Called when a WiFi event occurs.
     *
     * This function is called by the Arduino WiFi library when a WiFi event
     * occurs. It is responsible for handling the event and taking appropriate
     * action. For example, if the event is a disconnection from a WiFi network,
     * it will call the on_disconnect() callback function.
     *
     * @param event The WiFi event that occurred.
     * @param info Information about the event.
     */
    void onWiFiEvent(WiFiEvent_t event, WiFiEventInfo_t info);
    /**
     * @brief Sets up the WiFi event handler.
     *
     * This function registers an event handler for WiFi events using a lambda function.
     * The registered handler calls the `onWiFiEvent` method with the event and info
     * parameters whenever a WiFi event occurs.
     */
    void setupWiFiEventHandler();

    static void reconnect_limit_reached();

    void force_connect(const char *ssid = nullptr, const char *pass = nullptr, int use_dhcp = -1);
    bool is_force_reconnect_requested() const { return force_reconnect_requested; }
    void clear_force_reconnect() { force_reconnect_requested = false; }
};

extern Wifi_config wifi_obj;

#endif
