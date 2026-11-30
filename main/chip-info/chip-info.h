#ifndef CHIP_INFO
#define CHIP_INFO

#include "Arduino.h"

extern char C_ChipStr[20];
extern uint16_t C_Chip;

extern String sVerDate;
extern String sVerTime;
extern char C_MAC_str[20];
extern char MAC_16by2_lcd[30];
// extern "C" {
    void getChipInfo(void);
    void get_mac_id();
// }
#endif