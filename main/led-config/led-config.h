#ifndef LED_CONFIG
#define LED_CONFIG

#define PIN_LED_POWER 18 // GPIO4 reserved for external WS2812 matrix   // Power LED
#define PIN_LED_RED 2     //LD5 / Reader status
#define PIN_LED_GREEN 42  // Onboard GRN_LED / WiFi status
#define PIN_LED_WHITE 41  // Onboard WHT_LED / queue status
#define PIN_LED_ORANGE 40 // Onboard ORNG_LED / backend push success

#include "Arduino.h"

// extern "C"
// {
    class Led
    {
    public:
        byte pin;
        byte ltime;
        byte OnTime;
        bool cstate;
        byte OffTime;
        bool invert;
        String inname;
        Led(byte pin, bool invert);                       // Constructor
        void init();                                      // method
        void on();                                        // method
        void off();                                       // method
        void Blink(byte ontime, byte offtime, byte cont); // method
        void BlinkLoop();                                 // method
    };
// }

extern Led POWER_LED; // Power LED class object
extern Led RED;      //led class object
extern Led GREEN;   //led class object
extern Led WHITE;  // Backend sync success
extern Led ORANGE; // Pending queue / push failure

// Status LED helpers. GPIOs remain fixed by the board design.
void led_apply_wifi_enable(bool enabled);
void led_apply_reader_enable(bool enabled);
void led_update_queue_indicator(bool pending, bool failed);
void led_flash_sync_success();

#endif

