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
#include "nvs_flash.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_wifi.h"
#include "esp_sntp.h"
#include "led.h"
#include "lcd.h"
#include "touch.h"
#include "lvgl.h"
#include "ui.h"
#include "esp_brookesia.hpp"
#include "settings_app.hpp"
#include "calculator_app.hpp"

// ===== WiFi 配置（请修改为您的 WiFi 信息）=====
#define WIFI_SSID     "your_wifi_ssid"
#define WIFI_PASSWORD "your_wifi_password"
// ==============================================

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        // 断线后每 10 秒重连一次
        vTaskDelay(pdMS_TO_TICKS(10000));
        esp_wifi_connect();
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        printf("WiFi connected, starting SNTP sync...\n");
        // 配置 SNTP 服务器（中国 NTP 池）
        esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
        esp_sntp_setservername(0, "cn.pool.ntp.org");
        esp_sntp_setservername(1, "ntp.aliyun.com");
        esp_sntp_setservername(2, "pool.ntp.org");
        esp_sntp_init();
    }
}

static void wifi_sntp_init(void)
{
    // 先配置北京时区（CST = UTC+8）
    setenv("TZ", "CST-8", 1);
    tzset();

    nvs_flash_init();
    esp_netif_init();
    esp_event_loop_create_default();
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&cfg);
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                        &wifi_event_handler, NULL, NULL);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                        &wifi_event_handler, NULL, NULL);

    wifi_config_t wifi_config = {};
    strlcpy((char *)wifi_config.sta.ssid, WIFI_SSID, sizeof(wifi_config.sta.ssid));
    strlcpy((char *)wifi_config.sta.password, WIFI_PASSWORD,
            sizeof(wifi_config.sta.password));
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    esp_wifi_start();
    printf("WiFi init done, connecting to: %s\n", WIFI_SSID);
}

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
static lv_indev_t *lvgl_touch_indev = NULL;

// 当前时钟状态
static int current_hour = 10;
static int current_min = 30;

// 性能监控标签
static lv_obj_t *perf_label = NULL;
static uint32_t g_cpu_usage = 0; // CPU 使用率全局变量

// 触摸指示圆点
static lv_obj_t *touch_indicator = NULL;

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

    // 直接从系统时钟读取北京时间（SNTP 同步后自动准确）
    time_t now;
    struct tm timeinfo;
    time(&now);
    localtime_r(&now, &timeinfo);

    // 仅当分钟发生变化时才刷新（避免无意义重绘）
    if (timeinfo.tm_hour != current_hour || timeinfo.tm_min != current_min) {
        current_hour = timeinfo.tm_hour;
        current_min  = timeinfo.tm_min;
        status_bar->setClock(current_hour, current_min);
    }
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
    
    // 帧计数（使用临时变量避免 volatile 警告）
    uint32_t temp = g_frame_count;
    g_frame_count = temp + 1;
    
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
        
        // 显示触摸指示圆点
        if (touch_indicator != NULL) {
            lv_obj_set_pos(touch_indicator, touch_point.x - 10, touch_point.y - 10);  // 圆点半径 10，居中对齐
            lv_obj_clear_flag(touch_indicator, LV_OBJ_FLAG_HIDDEN);
        }
    } else {
        // 触摸释放
        data->state = LV_INDEV_STATE_RELEASED;
        
        // 隐藏触摸指示圆点
        if (touch_indicator != NULL) {
            lv_obj_add_flag(touch_indicator, LV_OBJ_FLAG_HIDDEN);
        }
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

    // 从默认深色样式表开始，只修改必要的字段
    // 注意：绝对不能替换整个 status_bar.data！
    // beginWifi()/beginBattery() 无论 enable 标志如何都会被调用，并访问 icon_data 中的图片指针。
    // 若 icon_data = {} (image_num=0)，则 image_objs[0] 越界崩溃。
    // 因此必须保留默认样式表中有效的 WiFi/Battery icon_data。
    ESP_Brookesia_PhoneStylesheet_t *custom_stylesheet = new ESP_Brookesia_PhoneStylesheet_t(ESP_BROOKESIA_PHONE_DEFAULT_DARK_STYLESHEET());
    {
        auto &sb = custom_stylesheet->home.status_bar.data;
        // 状态栏尺寸：高度 12% 约 43px，禁用 min/max 约束
        sb.main.size = ESP_BROOKESIA_STYLE_SIZE_RECT_PERCENT(100, 12);
        sb.flags.enable_main_size_min = 0;
        sb.flags.enable_main_size_max = 0;
        sb.main.background_color = ESP_BROOKESIA_STYLE_COLOR(0x38393A);
        sb.main.text_font = ESP_BROOKESIA_STYLE_FONT_HEIGHT_PERCENT(60);
        sb.main.text_color = ESP_BROOKESIA_STYLE_COLOR(0xFFFFFF);
        // 将 area 改为单区域、居中对齐，使时钟显示在正中间
        // icon_data/wifi/battery 字段保持默认值（不动），否则会崩溃
        sb.area.num = 1;
        sb.area.data[0].size = ESP_BROOKESIA_STYLE_SIZE_RECT_PERCENT(100, 100);
        sb.area.data[0].layout_column_align = ESP_BROOKESIA_STATUS_BAR_AREA_ALIGN_CENTER;
        sb.area.data[0].layout_column_start_offset = 0;
        sb.area.data[0].layout_column_pad = 0;
        // 时钟在 area 0（唯一区域），battery/wifi 也指向 area 0 但被禁用
        sb.clock.area_index = 0;
        sb.battery.area_index = 0;
        sb.wifi.area_index = 0;
        // 禁用 Battery 和 WiFi 图标，只显示时钟
        sb.flags.enable_battery_icon = 0;
        sb.flags.enable_battery_icon_common_size = 0;
        sb.flags.enable_battery_label = 0;
        sb.flags.enable_wifi_icon = 0;
        sb.flags.enable_wifi_icon_common_size = 0;
        sb.flags.enable_clock = 1;
    }
    phone->addStylesheet(custom_stylesheet);
    phone->activateStylesheet(custom_stylesheet);  // 必须激活才能生效

    // 绑定触摸设备（必须在 begin() 前调用，否则 Gesture 无法工作，主界面应用图标不响应）
    phone->setTouchDevice(lvgl_touch_indev);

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

    // 3. 设置 APP（WiFi 连接 + 屏幕亮度）
    SettingsApp *settings_app = new SettingsApp();
    if (!phone->installApp(settings_app)) {
        printf("Failed to install Settings APP\n");
        delete settings_app;
    } else {
        printf("Settings APP installed successfully\n");
    }

    // 4. 计算器 APP
    CalculatorApp *calc_app = new CalculatorApp();
    if (!phone->installApp(calc_app)) {
        printf("Failed to install Calculator APP\n");
        delete calc_app;
    } else {
        printf("Calculator APP installed successfully\n");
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

        // 读取系统时间（SNTP 同步后即为真实北京时间，未同步前显示 8:00，等待同步）
        time_t now;
        struct tm timeinfo;
        time(&now);
        localtime_r(&now, &timeinfo);
        current_hour = timeinfo.tm_hour;
        current_min  = timeinfo.tm_min;
        ret = status_bar->setClock(current_hour, current_min);
        printf("setClock(%02d:%02d) returned: %d\n", current_hour, current_min, ret);
        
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
    lv_obj_align(perf_label, LV_ALIGN_TOP_MID, 0, 70);  // 顶部居中，y=70 避开圆形屏幕边缘裁切区域
    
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
    
    // 创建触摸指示圆点（使用 layer_top，始终在最顶层）
    touch_indicator = lv_obj_create(lv_layer_top());
    lv_obj_set_size(touch_indicator, 20, 20);  // 圆点直径 20px
    lv_obj_set_style_radius(touch_indicator, LV_RADIUS_CIRCLE, 0);  // 圆形
    lv_obj_set_style_bg_color(touch_indicator, lv_color_hex(0xFF0000), 0);  // 红色
    lv_obj_set_style_bg_opa(touch_indicator, LV_OPA_70, 0);  // 70% 透明度
    lv_obj_set_style_border_width(touch_indicator, 2, 0);  // 2px 边框
    lv_obj_set_style_border_color(touch_indicator, lv_color_hex(0xFFFFFF), 0);  // 白色边框
    lv_obj_set_style_border_opa(touch_indicator, LV_OPA_COVER, 0);
    lv_obj_add_flag(touch_indicator, LV_OBJ_FLAG_HIDDEN);  // 初始隐藏
    lv_obj_add_flag(touch_indicator, LV_OBJ_FLAG_FLOATING);  // 浮动层
    lv_obj_add_flag(touch_indicator, LV_OBJ_FLAG_CLICKABLE);  // 不可点击，避免阻挡触摸
    lv_obj_clear_flag(touch_indicator, LV_OBJ_FLAG_CLICKABLE);
    printf("Touch indicator created on layer_top\n");

    // 强制首帧渲染：确保 Brookesia home screen 立即绘制到屏幕
    lv_obj_invalidate(lv_scr_act());
    lv_refr_now(lvgl_display);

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

    // 初始化 WiFi 并启动 SNTP 时间同步（北京时间 CST+8）
    wifi_sntp_init();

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
    lvgl_touch_indev = lv_indev_create();
    lv_indev_set_type(lvgl_touch_indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(lvgl_touch_indev, lvgl_touch_read_cb);
    lv_indev_set_user_data(lvgl_touch_indev, touch_handle);
    lv_indev_set_display(lvgl_touch_indev, lvgl_display);
    printf("Touch input device registered\n");

    // 创建 LVGL tick 任务（优先级降低到 2 避免卡死 IDLE 任务）
    xTaskCreate(lvgl_tick_task, "LVGL_tick", 2048, NULL, 2, NULL);

    // 创建 LVGL 主任务
    xTaskCreate(lvgl_task, "LVGL_main", EXAMPLE_LVGL_TASK_STACK_SIZE, NULL, EXAMPLE_LVGL_TASK_PRIORITY, NULL);
    
    printf("LVGL tasks created, initialization complete\n");
}
