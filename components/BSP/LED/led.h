#ifndef LED_H
#define LED_H

#include "driver/gpio.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LED_PIN GPIO_NUM_2

void led_init(void);

#ifdef __cplusplus
}
#endif

#endif // LED_H