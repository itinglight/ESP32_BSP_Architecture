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
#include "esp_brookesia.hpp"

// Brookesia 示例应用
#include "systems/phone/app_examples/simple_conf/src/phone_app_simple_conf.hpp"
#include "systems/phone/app_examples/complex_conf/src/phone_app_complex_conf.hpp"

static lv_display_t *lvgl_display = NULL;
static ESP_Brookesia_Phone *phone = NULL;
static bool eez_ui_active = false;

// testAPP 类：启动 EEZ Studio UI
class TestApp: public ESP_Brookesia_PhoneApp {
public:
    TestApp(): ESP_Brookesia_PhoneApp("testAPP", nullptr, true, false, false) {}  // 全屏显示，不显示状态栏和导航栏
    ~TestApp() = default;

protected:
    bool run(void) override {
        printf("[TestApp] Launching EEZ Studio UI\n");
        
        if (!eez_ui_active) {
            // 初始化 EEZ UI
            ui_init();
            eez_ui_active = true;
            printf("[TestApp] EEZ UI initialized\n");
        }
        
        return true;
    }

    bool back(void) override {
        printf("[TestApp] Back pressed, returning to Brookesia\n");
        eez_ui_active = false;
        notifyCoreClosed();
        return true;
    }
};

static void lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    esp_lcd_panel_handle_t panel_handle = (esp_lcd_panel_handle_t)lv_display_get_user_data(disp);
    int offsetx1 = area->x1;
    int offsetx2 = area->x2;
    int offsety1 = area->y1;
    int offsety2 = area->y2;
    
    // 字节交换以模拟 RGB565_SWAPPED（修复 Brookesia 颜色问题）
    int w = offsetx2 - offsetx1 + 1;
    int h = offsety2 - offsety1 + 1;
    uint16_t *px16 = (uint16_t *)px_map;
    for (int i = 0; i < w * h; i++) {
        px16[i] = (px16[i] >> 8) | (px16[i] << 8);  // 交换高低字节
    }
    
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
    
    // 初始化 Brookesia Phone UI
    printf("Initializing Brookesia Phone UI...\n");
    phone = new ESP_Brookesia_Phone(lvgl_display);
    if (phone == NULL) {
        printf("Failed to create Brookesia Phone instance\n");
        vTaskDelete(NULL);
        return;
    }
    
    if (!phone->begin()) {
        printf("Failed to initialize Brookesia Phone\n");
        delete phone;
        vTaskDelete(NULL);
        return;
    }
    printf("Brookesia Phone UI initialized successfully\n");
    
    // 创建并安装 testAPP
    TestApp *testapp = new TestApp();
    if (!phone->installApp(testapp)) {
        printf("Failed to install testAPP\n");
        delete testapp;
    } else {
        printf("testAPP installed successfully\n");
    }
    
    // 安装 Brookesia 示例应用
    printf("Installing Brookesia demo apps...\n");
    
    // 1. Simple Conf（简单设置）
    PhoneAppSimpleConf *simple_conf = new PhoneAppSimpleConf();
    if (phone->installApp(simple_conf)) {
        printf("Simple Conf app installed\n");
    } else {
        printf("Failed to install Simple Conf app\n");
        delete simple_conf;
    }
    
    // 2. Complex Conf（复杂设置）
    PhoneAppComplexConf *complex_conf = new PhoneAppComplexConf();
    if (phone->installApp(complex_conf)) {
        printf("Complex Conf app installed\n");
    } else {
        printf("Failed to install Complex Conf app\n");
        delete complex_conf;
    }
    
    printf("All apps installed successfully\n");
    
    // LVGL 主循环
    while (1) {
        // 如果 EEZ UI 激活，驱动 flow 引擎
        if (eez_ui_active) {
            ui_tick();
        }
        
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
    lv_display_set_color_format(lvgl_display, LV_COLOR_FORMAT_RGB565);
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
