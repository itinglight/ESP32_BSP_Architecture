/*
 * SPDX-FileCopyrightText: 2010-2022 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

#include <assert.h>
#include <stdio.h>
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "led.h"
#include "lcd.h"
#include "touch.h"
#include "lvgl.h"
#include "ui.h"

static lv_display_t *lvgl_display = NULL;

static void lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    esp_lcd_panel_handle_t panel_handle = (esp_lcd_panel_handle_t)lv_display_get_user_data(disp);
    int offsetx1 = area->x1;
    int offsetx2 = area->x2;
    int offsety1 = area->y1;
    int offsety2 = area->y2;
    // 将缓冲区的内容拷贝到显示器的特定区域
    esp_lcd_panel_draw_bitmap(panel_handle, offsetx1, offsety1, offsetx2 + 1, offsety2 + 1, px_map);
    lv_display_flush_ready(disp);
}

static void lvgl_touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    esp_lcd_touch_handle_t touch_handle = (esp_lcd_touch_handle_t)lv_indev_get_user_data(indev);
    
    esp_lcd_touch_point_data_t touch_point;
    uint8_t touch_cnt = 0;
    
    // 读取触摸数据（使用新 API）
    esp_lcd_touch_read_data(touch_handle);
    esp_err_t ret = esp_lcd_touch_get_data(touch_handle, &touch_point, &touch_cnt, 1);
    
    if (ret == ESP_OK && touch_cnt > 0) {
        // 持续上报触摸坐标，支持滑动
        data->point.x = touch_point.x;
        data->point.y = touch_point.y;
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        // 触摸释放
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

static void lvgl_tick_task(void *arg)
{
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(EXAMPLE_LVGL_TICK_PERIOD_MS));
        lv_tick_inc(EXAMPLE_LVGL_TICK_PERIOD_MS);
    }
}

static void lvgl_task(void *arg)
{
    printf("LVGL task started\n");
    
    // 初始化 UI
    printf("Initializing UI...\n");
    ui_init();
    printf("UI initialized successfully\n");
    
    // LVGL 主循环
    while (1) {
        // 驱动 EEZ flow 引擎
        ui_tick();
        
        uint32_t task_delay_ms = lv_timer_handler();
        if (task_delay_ms > 100) {
            task_delay_ms = 100;
        } else if (task_delay_ms < 1) {
            task_delay_ms = 1;
        }
        vTaskDelay(pdMS_TO_TICKS(task_delay_ms));
    }
}

extern "C" void app_main(void)
{
    printf("Hello world!\n");
    led_init();

    // 初始化 LCD
    esp_lcd_panel_handle_t panel_handle = NULL;
    LCD_Init(&panel_handle);
    printf("LCD initialized\n");

    // 初始化 LVGL
    lv_init();
    printf("LVGL initialized\n");

    // 创建 LVGL 显示器
    lvgl_display = lv_display_create(EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES);
    lv_display_set_color_format(lvgl_display, LV_COLOR_FORMAT_RGB565_SWAPPED);// 字节序交换
    lv_display_set_flush_cb(lvgl_display, lvgl_flush_cb);
    lv_display_set_user_data(lvgl_display, panel_handle);
    printf("Display created\n");

    // 分配绘图缓冲区
    size_t buffer_size = EXAMPLE_LCD_H_RES * EXAMPLE_LVGL_DRAW_BUF_LINES * sizeof(lv_color_t);
    void *buf1 = heap_caps_malloc(buffer_size, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    assert(buf1);
    void *buf2 = heap_caps_malloc(buffer_size, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    assert(buf2);
   
    lv_display_set_buffers(lvgl_display, buf1, buf2, buffer_size, LV_DISPLAY_RENDER_MODE_PARTIAL);
 
    printf("Display buffers allocated\n");

    // 初始化触摸驱动
    esp_lcd_touch_handle_t touch_handle = NULL;
    Touch_Init(&touch_handle);
    printf("Touch initialized\n");

    // 注册 LVGL 输入设备（触摸）
    lv_indev_t *touch_indev = lv_indev_create();
    lv_indev_set_type(touch_indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(touch_indev, lvgl_touch_read_cb);
    lv_indev_set_user_data(touch_indev, touch_handle);
    printf("Touch input device registered\n");

    // 创建 LVGL tick 任务（优先级降低到 2 避免卡死 IDLE 任务）
    xTaskCreate(lvgl_tick_task, "LVGL_tick", 2048, NULL, 2, NULL);

    // 创建 LVGL 主任务
    xTaskCreate(lvgl_task, "LVGL_main", EXAMPLE_LVGL_TASK_STACK_SIZE, NULL, EXAMPLE_LVGL_TASK_PRIORITY, NULL);
    
    printf("LVGL tasks created, initialization complete\n");
}
