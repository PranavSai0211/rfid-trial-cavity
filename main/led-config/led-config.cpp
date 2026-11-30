#include <stdio.h>
#include "led-config.h"
#include "ver-mgmt/ver-mgmt.h"
  
Led POWER_LED(PIN_LED_POWER, 0);
Led RED(PIN_LED_RED, 0);
Led GREEN(PIN_LED_GREEN, 0);
Led WHITE(PIN_LED_WHITE, 0);
Led ORANGE(PIN_LED_ORANGE, 0);


/**
 * @brief Manage LED states and blinking behavior
 * 
 * @param pin  byte pin number for the LED
 * @param invert bool If true invert LED behavior
 * 
 */

Led::Led(byte pin, bool invert) {
  ltime = 0;
  OnTime = 0;
  OffTime = 0;
  cstate = 0;
  this->invert = invert;
  this->pin = pin;
}
void Led::init() {
  pinMode(pin, OUTPUT);
  off();
}
void Led::on() {
  cstate = 1;
  if (invert)
    digitalWrite(pin, LOW);
  else
    digitalWrite(pin, HIGH);
}

void Led::off() {
  cstate = 0;
  if (invert)
    digitalWrite(pin, HIGH);
  else
    digitalWrite(pin, LOW);
}

void Led::Blink(byte ontime, byte offtime, byte cont) {
  if ((ontime == 0) && (offtime == 0)) {
    ltime = 0;
  } else {
    if (cont == 0) {
      on();
      ltime = 0;
      OnTime = ontime;
      OffTime = offtime;
    } else {
      OnTime = ontime;
      OffTime = offtime;
    }
  }
}

void Led::BlinkLoop() {
  if ((OnTime == 0) && (OffTime == 0)) {
    ltime = 0;
  } else {
    ltime++;
    if ((ltime >= OnTime) && (cstate == 1)) {
      ltime = 0;
      off();
    } else if ((ltime >= OffTime) && (cstate == 0)) {
      ltime = 0;
      on();
    }
  }
}



void led_apply_wifi_enable(bool enabled)
{
  if (!enabled) {
    GREEN.off();
    GREEN.OnTime = 0;
    GREEN.OffTime = 0;
  }
}

void led_apply_reader_enable(bool enabled)
{
  if (!enabled) {
    RED.off();
    RED.OnTime = 0;
    RED.OffTime = 0;
  }
}


// White: solid ON while records are pending, blinking on push failure.
void led_update_queue_indicator(bool pending, bool failed)
{
    if (!pending) {
        WHITE.off();
        WHITE.OnTime = 0;
        WHITE.OffTime = 0;
    } else if (failed) {
        WHITE.Blink(5, 5, 1);
    } else {
        WHITE.on();
        WHITE.OnTime = 0;
        WHITE.OffTime = 0;
    }
}

// Orange flashes three times after a successful HTTP push (~1.5 seconds).
void led_flash_sync_success()
{
    ORANGE.OnTime = 0;
    ORANGE.OffTime = 0;

    for (int i = 0; i < 3; ++i) {
        ORANGE.on();
        delay(300);
        ORANGE.off();

        if (i < 2) {
            delay(300);
        }
    }
}
