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
#include "esp_lcd_co5300.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LCD_HOST  SPI2_HOST

#define EXAMPLE_LCD_PIXEL_CLOCK_HZ     (80 * 1000 * 1000)  // QSPI 80 MHz

// CO5300 QSPI 引脚
#define EXAMPLE_PIN_NUM_SCLK           1    // SCL
#define EXAMPLE_PIN_NUM_LCD_DATA0      40   // D0
#define EXAMPLE_PIN_NUM_LCD_DATA1      13   // D1
#define EXAMPLE_PIN_NUM_LCD_DATA2      11   // D2
#define EXAMPLE_PIN_NUM_LCD_DATA3      12   // D3
#define EXAMPLE_PIN_NUM_LCD_CS         14   // CS
#define EXAMPLE_PIN_NUM_LCD_RST        2    // RST
#define EXAMPLE_PIN_NUM_LCD_TE         10   // TE (Tearing Effect)

// 背光（LEDA=GPIO42 高电平常亮，LEDK=GPIO20 LEDC 调光）
#define EXAMPLE_PIN_NUM_BK_LEDA        42

#define EXAMPLE_PIN_NUM_BK_LIGHT       20

#define EXAMPLE_LCD_BIT_PER_PIXEL      16   // RGB565

// 466×466 AMOLED
#define EXAMPLE_LCD_H_RES              466
#define EXAMPLE_LCD_V_RES              466

#define EXAMPLE_LCD_CMD_BITS           8
#define EXAMPLE_LCD_PARAM_BITS         8

/* ---- LVGL 渲染缓冲行数 ----
 * 行数越大，每帧 flush 次数越少，滑动越流畅；但占用内部 DMA RAM。
 * WiFi 驱动需要约 30 KB 内部堆维持连接；LVGL DMA 缓冲越大 WiFi 越难运行。
 * 10 行 × 466 × 2 字节 × 2 buf ≈ 18 KB，留 ~47 KB 给 WiFi/I2S DMA。
 * 每帧 flush 次数约 47 次，单次 DMA 耗时 <1ms，总影响可接受。
 * 如果不需要 WiFi，可调大到 30 提升渲染性能。                       */
#define EXAMPLE_LVGL_DRAW_BUF_LINES    10
/* tick 5ms → 触摸/动画采样率 200 Hz，滑动更跟手 */
#define EXAMPLE_LVGL_TICK_PERIOD_MS    5
#define EXAMPLE_LVGL_TASK_MAX_DELAY_MS 500
#define EXAMPLE_LVGL_TASK_MIN_DELAY_MS (1000 / CONFIG_FREERTOS_HZ)
#define EXAMPLE_LVGL_TASK_STACK_SIZE   (48 * 1024)
/* 优先级 5：高于 WiFi/BT 默认 4，保证 UI 帧率稳定 */
#define EXAMPLE_LVGL_TASK_PRIORITY     5

typedef void (*lcd_flush_done_cb_t)(void *ctx);

void LCD_Init(esp_lcd_panel_handle_t *panel_handle);
void LCD_SetBacklight(uint8_t percent);          // 0–100 %
void LCD_SetPanelBrightness(uint8_t percent);    // 0–100 %
void LCD_WaitTE(void);                           // 等待 TE 上升沿（最多 20ms）
void LCD_SetFlushDoneCallback(lcd_flush_done_cb_t cb, void *ctx); // DMA完成回调

#ifdef __cplusplus
}
#endif

#endif // LCD_H
