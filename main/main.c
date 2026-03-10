/*
 * SPDX-FileCopyrightText: 2010-2022 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

#include <stdio.h>
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led.h"
void app_main(void)
{
    printf("Hello world!\n");
    led_init();
    //设置LED灯闪烁
    while (1) {
        gpio_set_level(LED_PIN, 0); //点亮LED灯
        vTaskDelay(500 / portTICK_PERIOD_MS); //延时500毫秒
        gpio_set_level(LED_PIN, 1); //熄灭LED灯
        vTaskDelay(500 / portTICK_PERIOD_MS); //延时500毫秒 
    }

}
