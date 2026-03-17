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

#define EXAMPLE_LCD_PIXEL_CLOCK_HZ     (80 * 1000 * 1000)  // 提升到 80MHz 以提高 FPS
#define EXAMPLE_LCD_BK_LIGHT_OFF_LEVEL !EXAMPLE_LCD_BK_LIGHT_ON_LEVEL

#define EXAMPLE_PIN_NUM_SCLK           4
#define EXAMPLE_PIN_NUM_MOSI           5
#define EXAMPLE_PIN_NUM_MISO           -1
#define EXAMPLE_PIN_NUM_LCD_DC         7
#define EXAMPLE_PIN_NUM_LCD_RST        6
#define EXAMPLE_PIN_NUM_LCD_CS         15

#define EXAMPLE_PIN_NUM_BK_LIGHT       16   //低电平背光亮，高电平背光灭

#define EXAMPLE_LCD_BIT_PER_PIXEL       16 // RGB565 color format, 16 bits per pixel

#define EXAMPLE_PIN_NUM_TOUCH_CS       11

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
#define EXAMPLE_LVGL_TASK_STACK_SIZE   (16 * 1024)  // 增加到 16KB 以支持图像绘制
#define EXAMPLE_LVGL_TASK_PRIORITY     2


void LCD_Init(esp_lcd_panel_handle_t *panel_handle);
void LCD_SetBacklight(uint8_t percent);  // 设置背光亮度 0-100%

#ifdef __cplusplus
}
#endif

#endif // LCD_H