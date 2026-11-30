#ifndef NETWORK_CONFIG
#define NETWORK_CONFIG

#include "input-config/input-config.h"

#define NW_AP 1
#define NW_STA 2
#define NW_AP_STA 3

extern byte NetworkMode;
extern byte C_WiFi_STAOn;
extern byte C_WiFi_APOn;
extern int wifiSTAStatus;
extern int No_Of_Channel;
extern byte C_MAC[6];
extern String C_MACStr;
extern int32_t rssi_network_strenght_dBm;
extern uint32_t duty;

// extern "C" {

    void SetupStaticIP_AP_STA();
    void SetupWiFi_AP_STA();
    void ShowWiFiStatus(int);
    void PollWiFi_STA(void);
    bool enableConfigHotspot();
    void on_connect_callback();
    void on_disconnect_callback();
    void on_client_connected();
    
// }
#endif