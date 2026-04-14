#ifndef LCD_H
#define LCD_H

#include <stdio.h>
#include <unistd.h>
#include <sys/lock.h>
#include <sys/param.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "driver/ledc.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_lcd_st77916.h"

#ifdef __cplusplus
extern "C" {
#endif

// #if CONFIG_EXAMPLE_LCD_TOUCH_CONTROLLER_STMPE610
// #include "esp_lcd_touch_stmpe610.h"
// #elif CONFIG_EXAMPLE_LCD_TOUCH_CONTROLLER_XPT2046
// #include "esp_lcd_touch_xpt2046.h"
// #endif

// Using SPI2 in the example
#define LCD_HOST  SPI2_HOST


#if CONFIG_EXAMPLE_LCD_CONTROLLER_ILI9341
#define EXAMPLE_LCD_BK_LIGHT_ON_LEVEL  1
#elif CONFIG_EXAMPLE_LCD_CONTROLLER_GC9A01
#define EXAMPLE_LCD_BK_LIGHT_ON_LEVEL  1
#elif CONFIG_EXAMPLE_LCD_CONTROLLER_ST77916
#define EXAMPLE_LCD_BK_LIGHT_ON_LEVEL  0 
#endif

#define EXAMPLE_LCD_PIXEL_CLOCK_HZ     (40 * 1000 * 1000)  // QSPI 40MHz
#define EXAMPLE_LCD_BK_LIGHT_OFF_LEVEL !EXAMPLE_LCD_BK_LIGHT_ON_LEVEL

// QSPI 屏幕引脚定义
#define EXAMPLE_PIN_NUM_SCLK           18   // SCL
#define EXAMPLE_PIN_NUM_LCD_DATA0      46   // D0
#define EXAMPLE_PIN_NUM_LCD_DATA1      13   // D1
#define EXAMPLE_PIN_NUM_LCD_DATA2      11   // D2
#define EXAMPLE_PIN_NUM_LCD_DATA3      12   // D3
#define EXAMPLE_PIN_NUM_LCD_CS         14   // CS
#define EXAMPLE_PIN_NUM_LCD_RST        47   // RST

// 协议选择引脚（GPIO10=H, GPIO9=L → QSPI 模式）
#define EXAMPLE_PIN_NUM_LCD_MODE_H     10
#define EXAMPLE_PIN_NUM_LCD_MODE_L     9

// 背光引脚（LEDA=GPIO42 正极常高，LEDK=GPIO20 负极低电平亮）
#define EXAMPLE_PIN_NUM_BK_LEDA        42
#define EXAMPLE_PIN_NUM_BK_LIGHT       20

#define EXAMPLE_LCD_BIT_PER_PIXEL       16  // RGB565

// The pixel number in horizontal and vertical
#define EXAMPLE_LCD_H_RES              360
#define EXAMPLE_LCD_V_RES              360
// Bit number used to represent command and parameter
#define EXAMPLE_LCD_CMD_BITS           8
#define EXAMPLE_LCD_PARAM_BITS         8

#define EXAMPLE_LVGL_DRAW_BUF_LINES    40  // 40 行双缓冲区，平衡内存和性能 // number of display lines in each draw buffer
#define EXAMPLE_LVGL_TICK_PERIOD_MS    60  // LVGL tick 周期，平衡流畅度和稳定性
#define EXAMPLE_LVGL_TASK_MAX_DELAY_MS 500
#define EXAMPLE_LVGL_TASK_MIN_DELAY_MS 1000 / CONFIG_FREERTOS_HZ
#define EXAMPLE_LVGL_TASK_STACK_SIZE   (32 * 1024)  // 增加到 32KB 以支持 Brookesia
#define EXAMPLE_LVGL_TASK_PRIORITY     2


void LCD_Init(esp_lcd_panel_handle_t *panel_handle);
void LCD_SetBacklight(uint8_t percent);  // 设置背光亮度 0-100%

#ifdef __cplusplus
}
#endif

#endif // LCD_H