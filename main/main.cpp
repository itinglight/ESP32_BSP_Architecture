/*
 * SPDX-FileCopyrightText: 2010-2022 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

#include <assert.h>
#include <stdio.h>
#include <time.h>
#include <sys/time.h>
#include "esp_timer.h"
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

// Brookesia StatusBar
#include "systems/phone/widgets/status_bar/esp_brookesia_status_bar.hpp"

// Default Stylesheet Definitions
#include "systems/phone/stylesheets/default/dark/stylesheet.hpp"

// 360x360 屏幕自定义样式表
#include "brookesia_stylesheet_360x360.hpp"

static volatile uint32_t g_frame_count=0; extern "C" void lv_draw_sw_rgb565_swap(void*,uint32_t); static lv_display_t *lvgl_display = NULL;
static ESP_Brookesia_Phone *phone = NULL;
static bool eez_ui_active = false;

// 当前时钟状态
static int current_hour = 10;
static int current_min = 30;

// 性能监控标签
static lv_obj_t *perf_label = NULL;
static uint32_t g_cpu_usage = 0; // CPU 使用率全局变量

// 性能监控定时器回调
static void perf_monitor_timer_cb(lv_timer_t *timer)
{
    if (perf_label == nullptr) {
        return;
    }
    
    // 计算 FPS（通过记录刷新次数）
    static uint32_t last_frame_count = 0;
    static TickType_t last_tick = 0;
    
    //
    TickType_t current_tick = xTaskGetTickCount();
    uint32_t tick_diff = current_tick - last_tick;
    
    // 每秒更新一次统计
    if (tick_diff >= configTICK_RATE_HZ) {
        uint32_t fps = ((g_frame_count - last_frame_count) * configTICK_RATE_HZ) / tick_diff;
        
        // 更新标签，显示 FPS 和 CPU 使用率
        char buf[64];
        snprintf(buf, sizeof(buf), "FPS:%lu CPU:%lu%%", fps, (unsigned long)g_cpu_usage);
        lv_label_set_text(perf_label, buf);
        
        last_frame_count = g_frame_count;
        last_tick = current_tick;
    }
}

// StatusBar 时钟更新定时器回调（参考 Waveshare 示例）
static void status_bar_clock_timer_cb(lv_timer_t *timer)
{
    ESP_Brookesia_StatusBar *status_bar = (ESP_Brookesia_StatusBar *)timer->user_data;
    if (status_bar == nullptr) {
        return;
    }
    
    // 手动累加时间（每 60 秒调用一次）
    current_min++;
    if (current_min >= 60) {
        current_min = 0;
        current_hour++;
        if (current_hour >= 24) {
            current_hour = 0;
        }
    }
    
    // 更新状态栏时钟
    status_bar->setClock(current_hour, current_min);
}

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

// LVGL Widgets Demo APP：展示 LVGL 官方控件示例
class LVGLWidgetsApp: public ESP_Brookesia_PhoneApp {
public:
    LVGLWidgetsApp(): ESP_Brookesia_PhoneApp("LVGL Demo", nullptr, true, false, false) {}
    ~LVGLWidgetsApp() = default;

private:
    lv_obj_t *demo_screen = nullptr;
    lv_obj_t *slider_label = nullptr;

    static void slider_event_cb(lv_event_t *e) {
        lv_obj_t *slider = (lv_obj_t *)lv_event_get_target(e);
        LVGLWidgetsApp *app = (LVGLWidgetsApp *)lv_event_get_user_data(e);
        
        if (app && app->slider_label) {
            int32_t value = lv_slider_get_value(slider);
            lv_label_set_text_fmt(app->slider_label, "Value: %d", (int)value);
        }
    }

    static void btn_event_cb(lv_event_t *e) {
        lv_event_code_t code = lv_event_get_code(e);
        if (code == LV_EVENT_CLICKED) {
            printf("[LVGL Demo] Button clicked!\n");
        }
    }

protected:
    bool run(void) override {
        printf("[LVGL Demo] Creating widgets demo screen\n");
        
        // 创建演示屏幕
        demo_screen = lv_obj_create(NULL);
        lv_obj_set_style_bg_color(demo_screen, lv_color_hex(0x003a57), 0);
        
        // 标题
        lv_obj_t *title = lv_label_create(demo_screen);
        lv_label_set_text(title, "LVGL Widgets Demo");
        lv_obj_set_style_text_color(title, lv_color_white(), 0);
        lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 20);
        
        // 按钮
        lv_obj_t *btn = lv_button_create(demo_screen);
        lv_obj_set_size(btn, 120, 50);
        lv_obj_align(btn, LV_ALIGN_CENTER, 0, -80);
        lv_obj_add_event_cb(btn, btn_event_cb, LV_EVENT_CLICKED, NULL);
        
        lv_obj_t *btn_label = lv_label_create(btn);
        lv_label_set_text(btn_label, "Click Me!");
        lv_obj_center(btn_label);
        
        // 滑块
        lv_obj_t *slider = lv_slider_create(demo_screen);
        lv_obj_set_width(slider, 200);
        lv_obj_align(slider, LV_ALIGN_CENTER, 0, 0);
        lv_slider_set_range(slider, 0, 100);
        lv_slider_set_value(slider, 50, LV_ANIM_OFF);
        lv_obj_add_event_cb(slider, slider_event_cb, LV_EVENT_VALUE_CHANGED, this);
        
        slider_label = lv_label_create(demo_screen);
        lv_label_set_text(slider_label, "Value: 50");
        lv_obj_set_style_text_color(slider_label, lv_color_white(), 0);
        lv_obj_align(slider_label, LV_ALIGN_CENTER, 0, -30);
        
        // 开关
        lv_obj_t *sw = lv_switch_create(demo_screen);
        lv_obj_align(sw, LV_ALIGN_CENTER, 0, 60);
        
        lv_obj_t *sw_label = lv_label_create(demo_screen);
        lv_label_set_text(sw_label, "Switch");
        lv_obj_set_style_text_color(sw_label, lv_color_white(), 0);
        lv_obj_align(sw_label, LV_ALIGN_CENTER, -60, 60);
        
        // 进度条
        lv_obj_t *bar = lv_bar_create(demo_screen);
        lv_obj_set_size(bar, 200, 20);
        lv_obj_align(bar, LV_ALIGN_CENTER, 0, 120);
        lv_bar_set_value(bar, 70, LV_ANIM_ON);
        
        // 加载屏幕
        lv_screen_load(demo_screen);
        
        printf("[LVGL Demo] Widgets demo screen created\n");
        return true;
    }

    bool back(void) override {
        printf("[LVGL Demo] Back pressed, cleaning up\n");
        if (demo_screen) {
            lv_obj_delete(demo_screen);
            demo_screen = nullptr;
            slider_label = nullptr;
        }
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
    g_frame_count++;
    lv_draw_sw_rgb565_swap(px_map, w*h);
    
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

    // 添加自定义样式表（并在其中启用 360x360 优化配置和电池百分比）
    // 注意：需要使用 new 分配，因为 phone 会接管指针
    // 如果找不到默认宏，请检查头文件包含
    ESP_Brookesia_PhoneStylesheet_t *custom_stylesheet = new ESP_Brookesia_PhoneStylesheet_t(ESP_BROOKESIA_PHONE_DEFAULT_DARK_STYLESHEET());
    custom_stylesheet->home.status_bar.data = CUSTOM_360_STATUS_BAR_DATA();
    phone->addStylesheet(custom_stylesheet);
    
    if (!phone->begin()) {
        printf("Failed to initialize Brookesia Phone\n");
        delete phone;
        vTaskDelete(NULL);
        return;
    }
    printf("Brookesia Phone UI initialized successfully\n");
    
    // 安装所有应用
    // 创建并安装 testAPP
    TestApp *testapp = new TestApp();
    if (!phone->installApp(testapp)) {
        printf("Failed to install testAPP\n");
        delete testapp;
    } else {
        printf("testAPP installed successfully\n");
    }
    
    // 创建并安装 LVGL Widgets Demo APP
    LVGLWidgetsApp *lvgl_demo = new LVGLWidgetsApp();
    if (!phone->installApp(lvgl_demo)) {
        printf("Failed to install LVGL Demo APP\n");
        delete lvgl_demo;
    } else {
        printf("LVGL Demo APP installed successfully\n");
    }
    
    // 安装 Brookesia 示例应用
    printf("Installing Brookesia demo apps...\n");
    
    // 1. Simple Conf（简单设置）- 全屏显示
    PhoneAppSimpleConf *simple_conf = new PhoneAppSimpleConf(false, false);
    if (phone->installApp(simple_conf)) {
        printf("Simple Conf app installed (fullscreen)\n");
    } else {
        printf("Failed to install Simple Conf app\n");
        delete simple_conf;
    }
    
    // 2. Complex Conf（复杂设置）- 全屏显示
    PhoneAppComplexConf *complex_conf = new PhoneAppComplexConf(false, false);
    if (phone->installApp(complex_conf)) {
        printf("Complex Conf app installed (fullscreen)\n");
    } else {
        printf("Failed to install Complex Conf app\n");
        delete complex_conf;
    }
    
    printf("All apps installed successfully\n");
    
    // 配置状态栏：参考 Waveshare 示例代码
    ESP_Brookesia_PhoneHome &home = phone->getHome();
    
    // 检查主界面是否初始化
    printf("Home initialized: %d\n", home.checkInitialized());
    
    ESP_Brookesia_StatusBar *status_bar = home.getStatusBar();
    
    if (status_bar != nullptr) {
        printf("StatusBar pointer: %p\n", status_bar);
        
        // 检查状态栏可见性
        bool visible = status_bar->checkVisible();
        printf("StatusBar visible before config: %d\n", visible);
        
        // 设置时钟为 24 小时格式
        bool ret = status_bar->setClockFormat(ESP_Brookesia_StatusBar::ClockFormat::FORMAT_24H);
        printf("setClockFormat returned: %d\n", ret);
        
        // 设置初始时间
        time_t now = 10 * 3600 + 30 * 60;  // 设置为 10:30
        struct tm timeinfo;
        localtime_r(&now, &timeinfo);
        ret = status_bar->setClock(timeinfo.tm_hour, timeinfo.tm_min);
        printf("setClock(%02d:%02d) returned: %d\n", timeinfo.tm_hour, timeinfo.tm_min, ret);
        current_hour = timeinfo.tm_hour;
        current_min = timeinfo.tm_min;
        
        // 注意：360x360 自定义样式表已禁用电池和 WiFi 图标（屏幕太小）
        // 如果需要显示，可以在样式表中启用
        
        // 再次检查可见性
        visible = status_bar->checkVisible();
        printf("StatusBar visible after config: %d\n", visible);
        
        printf("StatusBar configured: Time %02d:%02d\n", current_hour, current_min);
        
        // 创建定时器更新时钟（改为 1 秒更新一次，便于观察）
        lv_timer_create(status_bar_clock_timer_cb, 1000, status_bar);
        printf("Clock timer created (1s interval)\n");
    } else {
        printf("Warning: StatusBar is nullptr\n");
    }
    
    // 创建性能监控标签（使用 LVGL layer_top，始终在最顶层）
    // layer_top 是显示器的顶层，不受屏幕切换影响，始终可见
    perf_label = lv_label_create(lv_layer_top());
    lv_label_set_text(perf_label, "FPS:-- CPU:--");
    lv_obj_set_style_text_color(perf_label, lv_color_hex(0x00FF00), 0);  // 绿色
    lv_obj_set_style_text_font(perf_label, &lv_font_montserrat_14, 0);
    lv_obj_align(perf_label, LV_ALIGN_TOP_MID, 0, 45);  // 顶部居中，避开 Status Bar（通常高度为 30-40px）
    
    // 添加半透明背景以保证可读性
    lv_obj_set_style_bg_opa(perf_label, LV_OPA_50, 0);
    lv_obj_set_style_bg_color(perf_label, lv_color_black(), 0);
    
    // 设置为浮动层，避免被其他控件影响
    lv_obj_add_flag(perf_label, LV_OBJ_FLAG_FLOATING);
    lv_obj_move_foreground(perf_label);
    
    printf("Performance monitor label created on layer_top\n");
    
    // 创建性能监控定时器（每 100ms 更新一次统计）
    lv_timer_create(perf_monitor_timer_cb, 100, NULL);
    printf("Performance monitor timer created\n");
    
    // LVGL 主循环
    while (1) {
        int64_t start_time = esp_timer_get_time();

        // 如果 EEZ UI 激活，驱动 flow 引擎
        if (eez_ui_active) {
            ui_tick();
        }
        
        uint32_t task_delay_ms = lv_timer_handler();
        
        int64_t end_time = esp_timer_get_time();
        uint32_t busy_time_us = (uint32_t)(end_time - start_time);

        if (task_delay_ms > 100) {
            task_delay_ms = 100;
        } else if (task_delay_ms < 1) {
            task_delay_ms = 1;
        }
        
        // 简单计算当前任务 CPU 占用率 = 工作时间 / (工作时间 + 睡眠时间)
        uint32_t total_time_us = busy_time_us + (task_delay_ms * 1000);
        if (total_time_us > 0) {
            uint32_t current_cpu = (busy_time_us * 100) / total_time_us;
            // 简单平滑处理
            static uint32_t cpu_avg = 0;
            if (cpu_avg == 0) cpu_avg = current_cpu;
            cpu_avg = (cpu_avg * 9 + current_cpu) / 10;
            g_cpu_usage = cpu_avg;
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

    // 分配绘图缓冲区（双缓冲区模式，提高并行性能）
    size_t buffer_size = EXAMPLE_LCD_H_RES * EXAMPLE_LVGL_DRAW_BUF_LINES * sizeof(lv_color_t);
    void *buf1 = heap_caps_malloc(buffer_size, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    assert(buf1);
    void *buf2 = heap_caps_malloc(buffer_size, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    assert(buf2);
   
    lv_display_set_buffers(lvgl_display, buf1, buf2, buffer_size, LV_DISPLAY_RENDER_MODE_PARTIAL);
 
    printf("Display buffers allocated (dual-buffer mode, %d lines each)\n", EXAMPLE_LVGL_DRAW_BUF_LINES);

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
