#include <stdio.h>
#include <inttypes.h>
#include "Arduino.h"
#include "chip-info.h"
#include "WiFi.h"
#include "esp_log.h"
#include "ver-mgmt/ver-mgmt.h"
#include "esp_mac.h"

const char VerDate[20] = __DATE__;
const char VerTime[20] = __TIME__;

String sVerDate = "";
String sVerTime = "";

static const char *TAG = "CHIP-INFO";

char C_ChipStr[20] = {};
uint16_t C_Chip = NULL;
char C_MAC_str[20];
char MAC_16by2_lcd[30];

void getChipInfo(void)
{
        /**
     * @brief Chip-specific information
     * 
     * @param 
     * 
     * @return void/null
     * 
     * @note This function used ESP-IDF to print following chip information:
     * Version: Product software version,
     * Model: ESP model, 
     * Date: Compilation date, 
     * Time: Compilation time.
     * 
     */
    // esp_log_level_set(TAG, ESP_LOG_INFO);
    uint64_t C_ChipID;
    C_ChipID = ESP.getEfuseMac(); // The chip ID is essentially its MAC address(length: 6 bytes).
    C_Chip = (uint16_t)(C_ChipID >> 32);
    snprintf(C_ChipStr, 20, "IES-%04X%08" PRIX32, C_Chip, (uint32_t)C_ChipID);
    ESP_LOGI(TAG, "CHIP = %s", C_ChipStr);
    ESP_LOGI(TAG, "Version %s | Model %s |  Date %s | Time %s \n", Version, Model, VerDate, VerTime);
    int i;
    for (i = 0; i < 20; i++)
    {
        if (String(VerDate[i]) == " ") sVerDate += "-";
        else sVerDate += String(VerDate[i]);
        sVerTime += String(VerTime[i]);
    }
}

/**
 * @brief Retrieves and logs the MAC address of the device.
 *
 * This function calls `esp_efuse_mac_get_default()` to retrieve the MAC address
 * and stores it in the global variable `C_MAC_str`. It then logs the MAC
 * address.
 */
void get_mac_id()
{
    uint8_t mac[6];
    esp_efuse_mac_get_default(mac);
    snprintf(C_MAC_str, 20, "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

        // MAC without colons
    snprintf(MAC_16by2_lcd, sizeof(MAC_16by2_lcd),
             "%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);       

    
    ESP_LOGI(TAG, "MAC = %s", C_MAC_str);
    ESP_LOGI(TAG, "MAC (without colons) = %s", MAC_16by2_lcd);
}