#ifndef TOUCH_H
#define TOUCH_H

#include "esp_lcd_touch.h"

#ifdef __cplusplus
extern "C" {
#endif

// CST9217 I2C 引脚
// TP_SCL=GPIO38, TP_SDA=GPIO39, TP_INT=GPIO8, TP_RESET=GPIO17
#define TOUCH_I2C_SCL           GPIO_NUM_38
#define TOUCH_I2C_SDA           GPIO_NUM_39
#define TOUCH_I2C_INT           GPIO_NUM_8
#define TOUCH_I2C_RST           GPIO_NUM_17

#define TOUCH_I2C_CLK_SPEED_HZ  400000

void Touch_Init(esp_lcd_touch_handle_t *touch_handle);

#ifdef __cplusplus
}
#endif

#endif // TOUCH_H
