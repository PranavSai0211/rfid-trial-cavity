/*

    Make all Global var declarations, #defines and version info in this header file

*/
#ifndef VER_MGMT
#define VER_MGMT


/*

    Release Notes:

    _4_SEQAC:
        Version:
            
        Version:

        Version: 

        Version: 

    _16_SEQAC:
        Version: 1.01 (Initial)
        Version: 1.02 (Future updates)

*/

/******************************************************************************************************/
#include "eeprom-conf/eeprom-conf.h"
#define _4_CO2 1
#define _16_CO2 2

#define PRODUCT_CODE _16_CO2

// #define ENABLE_REMOTE_LOG


/******************************************************************************************************/

#ifdef PRODUCT_CODE 

    #if PRODUCT_CODE == _4_CO2
        
      const char Version[] = "1.0";
        const char Model[] = "Trial_Room";
       
        
        #define ENABLE_MODBUS
        #define ENABLE_OTA
        #define ENABLE_REMOTE_LOG
        // #define ENABLE_MQTT

       #elif PRODUCT_CODE == _16_CO2

       const char Version[] = "1.0";
        const char Model[] = "Trial_Room";
       
        
        #define ENABLE_MODBUS
        #define ENABLE_OTA
        #define ENABLE_REMOTE_LOG
        // #define ENABLE_MQTT
    
    #endif


#endif

/******************************************************************************************************/

/* Custom Logging Definitions */

// #define LOGI(tag, format, ...) esp_log_write(ESP_LOG_INFO, tag, LOG_FORMAT(I, format), esp_log_timestamp(), tag __VA_OPT__(, ) __VA_ARGS__)
// #define LOGE(tag, format, ...) esp_log_write(ESP_LOG_ERROR, tag, LOG_FORMAT(E, format), esp_log_timestamp(), tag __VA_OPT__(, ) __VA_ARGS__)
// #define LOGW(tag, format, ...) esp_log_write(ESP_LOG_WARN, tag, LOG_FORMAT(W, format), esp_log_timestamp(), tag __VA_OPT__(, ) __VA_ARGS__)
// #define LOGD(tag, format, ...) esp_log_write(ESP_LOG_DEBUG, tag, LOG_FORMAT(D, format), esp_log_timestamp(), tag __VA_OPT__(, ) __VA_ARGS__)
// #define LOGV(tag, format, ...) esp_log_write(ESP_LOG_VERBOSE, tag, LOG_FORMAT(V, format), esp_log_timestamp(), tag __VA_OPT__(, ) __VA_ARGS__)

#endif