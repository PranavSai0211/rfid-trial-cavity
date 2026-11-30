#ifndef MATRIX_LED_H
#define MATRIX_LED_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void matrix_led_init(void);
void matrix_led_notify_tag_seen(void);
void matrix_led_notify_tag_scanned(void);
void matrix_led_notify_batch_pushed(uint32_t count);

#ifdef __cplusplus
}
#endif

#endif
