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
#if LV_USE_SYSMON
#include "others/sysmon/lv_sysmon.h"
#endif
#if LV_USE_DEMO_BENCHMARK
#include "demos/benchmark/lv_demo_benchmark.h"
#endif
#include "ui.h"
#include "esp_brookesia.hpp"
#include "settings_app.hpp"
#include "calculator_app.hpp"
#include "bluetooth_app.hpp"
#include "audio_app.hpp"
#include "hearing_aid_app.hpp"
#include "decibel_app.hpp"
#include "mic_test_app.hpp"
#include "flip_clock_app.hpp"
#include "analog_clock_app.hpp"
#include "led_color_app.hpp"
#include "rgb_music_clock_app.hpp"
#include "touch_gpio9_app.hpp"
#include "app_icons.hpp"
#include "system_api.hpp"

// ===== WiFi 配置（请修改为您的 WiFi 信息）=====
#define WIFI_SSID     "Rayku"
#define WIFI_PASSWORD "rayku19161916"
#define WIFI_MAX_RETRY 5
// ==============================================
static int s_wifi_retry_count = 0;

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        s_wifi_retry_count = 0;
        sys_set_wifi_status("WiFi: Connecting Rayku");
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_CONNECTED) {
        s_wifi_retry_count = 0;
        sys_set_wifi_status("WiFi: Authenticating Rayku");
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *disc = (wifi_event_sta_disconnected_t *)event_data;
        char buf[64];
        s_wifi_retry_count++;
        snprintf(buf, sizeof(buf), "WiFi: Reconnecting Rayku (%d,%d/%d)",
                 disc ? disc->reason : -1, s_wifi_retry_count, WIFI_MAX_RETRY);
        sys_set_wifi_status(buf);
        if (s_wifi_retry_count <= WIFI_MAX_RETRY) {
            esp_wifi_disconnect();
            esp_wifi_connect();
        } else {
            sys_set_wifi_status("WiFi: Disconnected (tap to retry)");
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        s_wifi_retry_count = 0;
        sys_set_wifi_status("WiFi: Connected Rayku");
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
    esp_log_level_set("wifi", ESP_LOG_ERROR);
    sys_set_wifi_status("WiFi: Connecting Rayku");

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
    wifi_config.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wifi_config.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    wifi_config.sta.pmf_cfg.capable = true;
    wifi_config.sta.pmf_cfg.required = false;
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    esp_wifi_start();
    printf("WiFi init done, connecting to: %s\n", WIFI_SSID);
}

// Brookesia 示例应用
// Brookesia StatusBar
#include "systems/phone/widgets/status_bar/esp_brookesia_status_bar.hpp"

// Default Stylesheet Definitions
#include "systems/phone/stylesheets/default/dark/stylesheet.hpp"

// 360x360 屏幕自定义样式表
#include "brookesia_stylesheet_360x360.hpp"

/* RGB565 字节序：CO5300 SPI 期望大端（MSB先），LVGL 输出小端。
 * 字节交换在 lvgl_flush_cb() 中通过 lv_draw_sw_rgb565_swap() 手动完成。
 * CONFIG_LV_COLOR_16_SWAP 在 LVGL v9 中不是有效的 Kconfig 选项，不可依赖。 */

/* ---- Queued DMA 优化：DMA 传输与 LVGL 渲染并行 ----
 * s_dma_sem：计数信号量（max=1, init=1），用于限流 DMA 事务队列。
 *   flush_cb  : 入队前 Take（等待上一笔 DMA 完成），入队成功后立即 flush_ready
 *   DMA 回调  : Give（释放槽位，允许下一笔入队）
 * 效果：LVGL 在等 flush_ready 时已可立即 render 另一缓冲区，与当前 DMA 并行执行。 */
static SemaphoreHandle_t s_dma_sem = NULL;

static lv_display_t *lvgl_display = NULL;
static void *g_lvgl_buf1 = NULL;
static void *g_lvgl_buf2 = NULL;
static size_t g_lvgl_buf_size = 0;
static size_t g_lvgl_buf_lines = 0;
static void *g_benchmark_buf1 = NULL;
static void *g_benchmark_buf2 = NULL;
static size_t g_benchmark_buf_size = 0;
static size_t g_benchmark_buf_lines = 0;
static ESP_Brookesia_Phone *phone = NULL;
static bool eez_ui_active = false;
static lv_indev_t *lvgl_touch_indev = NULL;

#define BENCHMARK_LVGL_DRAW_BUF_LINES 16

static bool benchmark_enable_display_double_buffer(void)
{
    if (!lvgl_display || !g_lvgl_buf1 || !g_lvgl_buf2 || g_lvgl_buf_size == 0) {
        return false;
    }
    if (g_benchmark_buf1 && g_benchmark_buf2) {
        lv_display_set_buffers(lvgl_display, g_benchmark_buf1, g_benchmark_buf2,
                               g_benchmark_buf_size, LV_DISPLAY_RENDER_MODE_PARTIAL);
        return true;
    }

    size_t lines = BENCHMARK_LVGL_DRAW_BUF_LINES;
    if (lines <= g_lvgl_buf_lines) {
        return true;
    }

    while (lines > g_lvgl_buf_lines) {
        size_t size = EXAMPLE_LCD_H_RES * lines * sizeof(lv_color_t);
        void *buf1 = heap_caps_malloc(size, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        void *buf2 = heap_caps_malloc(size, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (buf1 && buf2) {
            g_benchmark_buf1 = buf1;
            g_benchmark_buf2 = buf2;
            g_benchmark_buf_size = size;
            g_benchmark_buf_lines = lines;
            lv_display_set_buffers(lvgl_display, g_benchmark_buf1, g_benchmark_buf2,
                                   g_benchmark_buf_size, LV_DISPLAY_RENDER_MODE_PARTIAL);
            printf("[Benchmark] Display double buffer: %u lines x2 = %u KB\n",
                   (unsigned)lines, (unsigned)(size * 2 / 1024));
            return true;
        }
        free(buf1);
        free(buf2);
        lines -= 2;
    }

    printf("[Benchmark] Double buffer fallback: keep %u lines x2, internal=%u KB\n",
           (unsigned)g_lvgl_buf_lines,
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL) / 1024));
    return false;
}

static void benchmark_restore_display_buffers(void)
{
    if (!lvgl_display || !g_lvgl_buf1 || !g_lvgl_buf2 || g_lvgl_buf_size == 0) {
        return;
    }
    lv_display_set_buffers(lvgl_display, g_lvgl_buf1, g_lvgl_buf2,
                           g_lvgl_buf_size, LV_DISPLAY_RENDER_MODE_PARTIAL);
    if (g_benchmark_buf1 || g_benchmark_buf2) {
        free(g_benchmark_buf1);
        free(g_benchmark_buf2);
        g_benchmark_buf1 = NULL;
        g_benchmark_buf2 = NULL;
        g_benchmark_buf_size = 0;
        g_benchmark_buf_lines = 0;
    }
    printf("[Benchmark] Display buffers restored: %u lines x2\n",
           (unsigned)g_lvgl_buf_lines);
}

// 当前时钟状态
static int current_hour = 10;
static int current_min = 30;

// 触摸指示圆点
static lv_obj_t *touch_indicator = NULL;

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
    TestApp(): ESP_Brookesia_PhoneApp("Test", &app_icon_test, true, false, false) {}  // 全屏显示，不显示状态栏和导航栏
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
    LVGLWidgetsApp(): ESP_Brookesia_PhoneApp("LVGL Demo", &app_icon_lvgl, true, false, false) {}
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

// LVGL 官方 Benchmark APP
class BenchmarkApp : public ESP_Brookesia_PhoneApp {
public:
    BenchmarkApp() : ESP_Brookesia_PhoneApp("Benchmark", &app_icon_benchmark, true, false, false) {}
    ~BenchmarkApp() = default;

protected:
    lv_obj_t *root = nullptr;
    lv_obj_t *card = nullptr;
    lv_obj_t *fps_label = nullptr;
    lv_obj_t *bar = nullptr;
    lv_timer_t *timer = nullptr;
    uint32_t frames = 0;
    uint32_t last_ms = 0;
    int phase = 0;
    bool bench_buffers_on = false;

    static void tick_cb(lv_timer_t *t) {
        BenchmarkApp *self = (BenchmarkApp *)lv_timer_get_user_data(t);
        if (!self || !self->root) return;
        self->phase = (self->phase + 5) % 360;
        int x = (int)(sinf(self->phase * 3.1415926f / 180.0f) * 96.0f);
        int y = (int)(cosf(self->phase * 3.1415926f / 180.0f) * 42.0f);
        if (self->card) {
            lv_obj_align(self->card, LV_ALIGN_CENTER, x, y);
            lv_obj_set_style_bg_color(self->card, lv_color_hsv_to_rgb((uint16_t)((self->phase * 2) % 360), 74, 92), 0);
        }
        if (self->bar) {
            lv_bar_set_value(self->bar, (self->phase * 100) / 359, LV_ANIM_OFF);
        }
        self->frames++;
        uint32_t now = lv_tick_get();
        if (now - self->last_ms >= 1000) {
            uint32_t fps = self->frames * 1000 / (now - self->last_ms);
            self->frames = 0;
            self->last_ms = now;
            if (self->fps_label) {
                lv_label_set_text_fmt(self->fps_label,
                                      "Safe Bench\nDBuf %u lines\nFPS %lu\nInternal %lu KB",
                                      (unsigned)(self->bench_buffers_on ? g_benchmark_buf_lines : g_lvgl_buf_lines),
                                      (unsigned long)fps,
                                      (unsigned long)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
            }
        }
    }

    void cleanup(void) {
        if (timer) {
            lv_timer_del(timer);
            timer = nullptr;
        }
        if (root) {
            lv_obj_delete(root);
            root = nullptr;
        }
        card = nullptr;
        fps_label = nullptr;
        bar = nullptr;
        if (bench_buffers_on) {
            benchmark_restore_display_buffers();
            bench_buffers_on = false;
        }
    }

    bool run(void) override {
        printf("[Benchmark] Starting safe benchmark with double buffer...\n");
        cleanup();
        bench_buffers_on = benchmark_enable_display_double_buffer();
        root = lv_obj_create(lv_scr_act());
        lv_obj_set_size(root, 466, 466);
        lv_obj_center(root);
        lv_obj_set_style_bg_color(root, lv_color_hex(0x101820), 0);
        lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(root, 0, 0);
        lv_obj_set_style_pad_all(root, 0, 0);
        lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *halo = lv_obj_create(root);
        lv_obj_set_size(halo, 330, 330);
        lv_obj_center(halo);
        lv_obj_set_style_radius(halo, 165, 0);
        lv_obj_set_style_bg_color(halo, lv_color_hex(0x172A38), 0);
        lv_obj_set_style_bg_opa(halo, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(halo, 0, 0);
        lv_obj_clear_flag(halo, LV_OBJ_FLAG_SCROLLABLE);

        card = lv_obj_create(root);
        lv_obj_set_size(card, 88, 88);
        lv_obj_center(card);
        lv_obj_set_style_radius(card, 26, 0);
        lv_obj_set_style_bg_color(card, lv_color_hex(0x2F8CFF), 0);
        lv_obj_set_style_shadow_width(card, 18, 0);
        lv_obj_set_style_shadow_opa(card, LV_OPA_40, 0);
        lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

        fps_label = lv_label_create(root);
        lv_obj_set_style_text_color(fps_label, lv_color_white(), 0);
        lv_obj_set_style_text_font(fps_label, &lv_font_montserrat_18, 0);
        lv_obj_set_style_text_align(fps_label, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(fps_label, LV_ALIGN_CENTER, 0, -126);
        lv_label_set_text_fmt(fps_label, "Safe Bench\nDBuf %u lines\nFPS --\nInternal -- KB",
                              (unsigned)(bench_buffers_on ? g_benchmark_buf_lines : g_lvgl_buf_lines));

        bar = lv_bar_create(root);
        lv_obj_set_size(bar, 240, 12);
        lv_obj_align(bar, LV_ALIGN_CENTER, 0, 140);
        lv_bar_set_range(bar, 0, 100);
        lv_obj_set_style_bg_color(bar, lv_color_hex(0x223443), LV_PART_MAIN);
        lv_obj_set_style_bg_color(bar, lv_color_hex(0xF8C14A), LV_PART_INDICATOR);

        frames = 0;
        last_ms = lv_tick_get();
        phase = 0;
        timer = lv_timer_create(tick_cb, 33, this);
        return true;
    }

    bool back(void) override {
        printf("[Benchmark] Exiting\n");
        cleanup();
        notifyCoreClosed();
        return true;
    }

    bool pause(void) override {
        printf("[Benchmark] Pause\n");
        cleanup();
        return true;
    }

    bool resume(void) override {
        printf("[Benchmark] Resume\n");
        return run();
    }

    bool close(void) override {
        printf("[Benchmark] Close\n");
        cleanup();
        return true;
    }
};

/* Align dirty areas to even pixel boundaries */
static void lvgl_rounder_cb(lv_event_t *e)
{
    lv_area_t *area = (lv_area_t *)lv_event_get_param(e);
    area->x1 &= ~1;
    area->y1 &= ~1;
    area->x2 |=  1;
    area->y2 |=  1;
}

/* ✅ 优化3: TE 等待阈值提高到全屏 90%。
 * - 原来 80%（4/5），大多数滚动帧都会等 TE，引入 ~8ms/帧延迟。
 * - 改为 90%（9/10），只有真正的全屏刷新才同步 TE，消除大部分等待。
 * - 如果完全不在意撕裂，可改为 ULONG_MAX（永不等 TE）。             */
#define TE_WAIT_AREA_THRESHOLD    (EXAMPLE_LCD_H_RES * EXAMPLE_LCD_V_RES * 9 / 10)

static void lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    esp_lcd_panel_handle_t panel_handle = (esp_lcd_panel_handle_t)lv_display_get_user_data(disp);

    int w = area->x2 - area->x1 + 1;
    int h = area->y2 - area->y1 + 1;
    uint32_t pixels = (uint32_t)(w * h);

    /* CO5300 SPI 期望大端字节序（MSB先），LVGL 渲染输出小端 RGB565。
     * 在 flush 阶段手动做字节交换，确保颜色正确显示。
     * CONFIG_LV_COLOR_16_SWAP 在 LVGL v9 中不是有效的 Kconfig 选项，必须手动交换。 */
    lv_draw_sw_rgb565_swap(px_map, pixels);

    bool is_last_flush = lv_display_flush_is_last(disp);

    /* 仅在最后一片且本次刷新面积 ≥ 90% 屏幕时等 TE：
     * - 小/中区域更新（标签/图标/局部动画）不等，消除额外延迟
     * - 几乎全屏刷新才等 TE，保留必要的撕裂保护 */
    if (is_last_flush && pixels >= TE_WAIT_AREA_THRESHOLD) {
        LCD_WaitTE();
    }

    /* ✅ 优化: Queued DMA overlap
     * Take 信号量：等待上一笔 DMA 事务完成，确保 px_map 对应的缓冲区不再被 SPI DMA 读取。
     * 超时 50ms（正常情况 << 5ms），防止 DMA 回调丢失时死锁。 */
    if (s_dma_sem) {
        xSemaphoreTake(s_dma_sem, pdMS_TO_TICKS(50));
    }

    esp_err_t err = esp_lcd_panel_draw_bitmap(panel_handle,
                                               area->x1, area->y1,
                                               area->x2 + 1, area->y2 + 1,
                                               px_map);
    if (err != ESP_OK) {
        /* 入队失败：还原信号量槽位，直接通知 LVGL */
        if (s_dma_sem) xSemaphoreGive(s_dma_sem);
        lv_display_flush_ready(disp);
        return;
    }

    /* DMA 已成功入队：立即通知 LVGL 该缓冲区可供下一帧渲染。
     * LVGL 将使用另一块缓冲区开始渲染，与此同时 DMA 并行传输当前缓冲区。
     * 下一次 flush_cb 调用会在 Take 处阻塞，直到本笔 DMA 完成（回调 Give）。 */
    lv_display_flush_ready(disp);
}

/* DMA 完成回调（ISR 上下文）：释放信号量槽位，允许 flush_cb 入队下一笔事务。
 * 注意：flush_ready 已移至 flush_cb 中 DMA 入队成功后立即调用，此处不再调用。 */
static void lvgl_flush_done_cb(void *ctx)
{
    BaseType_t woken = pdFALSE;
    if (s_dma_sem) {
        xSemaphoreGiveFromISR(s_dma_sem, &woken);
    }
    if (woken) portYIELD_FROM_ISR();
}

/* 触摸防抖：连续 TOUCH_DEBOUNCE_RELEASE 次无触点才上报释放，避免短暂断触引起滑动中断 */
#define TOUCH_DEBOUNCE_RELEASE  2

static void lvgl_touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    esp_lcd_touch_handle_t touch_handle = (esp_lcd_touch_handle_t)lv_indev_get_user_data(indev);

    /* 保存上一帧坐标，抬手时仍返回最后有效点，让 LVGL 完成 fling 计算 */
    static lv_point_t s_last_point = {0, 0};
    static uint8_t    s_release_cnt = 0;

    esp_lcd_touch_point_data_t touch_point;
    uint8_t touch_cnt = 0;

    esp_lcd_touch_read_data(touch_handle);
    esp_err_t ret = esp_lcd_touch_get_data(touch_handle, &touch_point, &touch_cnt, 1);

    if (ret == ESP_OK && touch_cnt > 0) {
        s_last_point.x = touch_point.x;
        s_last_point.y = touch_point.y;
        s_release_cnt  = 0;
        data->point    = s_last_point;
        data->state    = LV_INDEV_STATE_PRESSED;

        /* 触摸指示圆点：仅在坐标真正改变时才移动，减少无效重绘 */
        if (touch_indicator != NULL) {
            lv_obj_set_pos(touch_indicator, touch_point.x - 10, touch_point.y - 10);
            lv_obj_clear_flag(touch_indicator, LV_OBJ_FLAG_HIDDEN);
        }
    } else {
        s_release_cnt++;
        if (s_release_cnt >= TOUCH_DEBOUNCE_RELEASE) {
            data->point = s_last_point;   /* 抬手时返回最后坐标 */
            data->state = LV_INDEV_STATE_RELEASED;
            if (touch_indicator != NULL) {
                lv_obj_add_flag(touch_indicator, LV_OBJ_FLAG_HIDDEN);
            }
        } else {
            /* 防抖窗口内仍上报按下，维持手势连续性 */
            data->point = s_last_point;
            data->state = LV_INDEV_STATE_PRESSED;
        }
    }
}

static void lvgl_tick_task(void *arg)
{
    const TickType_t delay_ticks = pdMS_TO_TICKS(EXAMPLE_LVGL_TICK_PERIOD_MS) > 0
                                     ? pdMS_TO_TICKS(EXAMPLE_LVGL_TICK_PERIOD_MS)
                                     : 1;
    const uint32_t tick_inc_ms = delay_ticks * portTICK_PERIOD_MS;
    while (1) {
        vTaskDelay(delay_ticks);
        lv_tick_inc(tick_inc_ms);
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
    custom_stylesheet->core.manager.flags.enable_app_save_snapshot = 0;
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
    /* ---- 图标网格布局：4 个/页（2 列 × 2 行）----
     *
     * 实际尺寸链（修正版）：
     *   屏幕 466px，状态栏 12% = 56px → app_launcher 可用高度 = 410px
     *   table.size = 100% × 85% of 410 = 466 × 348 px  ← 关键：从 70% 改为 85%
     *   icon.main = 160×160 px
     *   每页列数 = floor(466 / 160) = 2  ✓
     *   每页行数 = floor(348 / 160) = 2  ✓  （70% 时 = floor(287/160) = 1，只有 2 个！）
     *   → 2 × 2 = 4 个/页  ✓
     *
     * 指示点区域剩余：410 - 348 = 62px，indicator 高度 20px + offset 30px = 50px，够用。 */
    {
        auto &al = custom_stylesheet->home.app_launcher.data;
        /* table 高度从默认 70% 提高到 85%，为 2 行 160px 图标留足空间 */
        al.table.size = ESP_BROOKESIA_STYLE_SIZE_RECT_PERCENT(100, 85);
        /* 图标格子：160×160 px */
        al.icon.main.size          = ESP_BROOKESIA_STYLE_SIZE_SQUARE(160);
        /* 图标图片跟随放大（原来 98/140 ≈ 70%，保持比例 → 112）*/
        al.icon.image.default_size = ESP_BROOKESIA_STYLE_SIZE_SQUARE(112);
        al.icon.image.press_size   = ESP_BROOKESIA_STYLE_SIZE_SQUARE(100);
        /* 行间距：图标更大后适当减少内边距 */
        al.icon.main.layout_row_pad = 6;

        /* 关闭 snap 弹簧动画 */
        al.flags.enable_table_scroll_anim = 0;
        al.table.default_num = 3;
    }

    /* ---- 手势指示条回弹动画 ---- */
    {
        auto &gest = custom_stylesheet->manager.gesture;

        /* 底部指示条：快速弹回，EASE_OUT 比 BOUNCE 更干净 */
        auto &bottom = gest.indicator_bars[ESP_BROOKESIA_GESTURE_INDICATOR_BAR_TYPE_BOTTOM];
        bottom.animation.scale_back_path_type = ESP_BROOKESIA_LV_ANIM_PATH_TYPE_EASE_OUT;
        bottom.animation.scale_back_time_ms   = 300;

        /* 左右指示条：启用并设置回弹 */
        for (int i = ESP_BROOKESIA_GESTURE_INDICATOR_BAR_TYPE_LEFT;
             i <= ESP_BROOKESIA_GESTURE_INDICATOR_BAR_TYPE_RIGHT; i++) {
            gest.indicator_bars[i].animation.scale_back_path_type = ESP_BROOKESIA_LV_ANIM_PATH_TYPE_OVERSHOOT;
            gest.indicator_bars[i].animation.scale_back_time_ms   = 400;
        }

        /* 确保左右指示条可见（默认关闭） */
        gest.flags.enable_indicator_bars[ESP_BROOKESIA_GESTURE_INDICATOR_BAR_TYPE_LEFT]   = 1;
        gest.flags.enable_indicator_bars[ESP_BROOKESIA_GESTURE_INDICATOR_BAR_TYPE_RIGHT]  = 1;
        gest.flags.enable_indicator_bars[ESP_BROOKESIA_GESTURE_INDICATOR_BAR_TYPE_BOTTOM] = 1;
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
    
    printf("Installing custom apps...\n");

    // Audio Recorder（录音/播放/在线MP3）
    AudioRecorderApp *audio_app = new AudioRecorderApp();
    if (!phone->installApp(audio_app)) {
        printf("Failed to install Audio APP\n");
        delete audio_app;
    } else {
        printf("Audio APP installed successfully\n");
    }

    // 8. LVGL Benchmark
    BenchmarkApp *bench_app = new BenchmarkApp();
    if (!phone->installApp(bench_app)) {
        printf("Failed to install Benchmark APP\n");
        delete bench_app;
    } else {
        printf("Benchmark APP installed successfully\n");
    }
    // 9. Bluetooth Speaker
    BluetoothSpeakerApp *bt_app = new BluetoothSpeakerApp();
    if (!phone->installApp(bt_app)) {
        printf("Failed to install Bluetooth APP\n");
        delete bt_app;
    } else {
        printf("Bluetooth APP installed successfully\n");
    }
    // 10. Hearing Aid
    HearingAidApp *hearing_app = new HearingAidApp();
    if (!phone->installApp(hearing_app)) {
        printf("Failed to install Hearing APP\n");
        delete hearing_app;
    } else {
        printf("Hearing APP installed successfully\n");
    }
    // 11. Decibel Meter
    DecibelMeterApp *decibel_app = new DecibelMeterApp();
    if (!phone->installApp(decibel_app)) {
        printf("Failed to install Decibel APP\n");
        delete decibel_app;
    } else {
        printf("Decibel APP installed successfully\n");
    }
    // 11b. Microphone Test
    MicTestApp *mic_test_app = new MicTestApp();
    if (!phone->installApp(mic_test_app)) {
        printf("Failed to install Mic Test APP\n");
        delete mic_test_app;
    } else {
        printf("Mic Test APP installed successfully\n");
    }
    // 12. Flip Clock
    FlipClockApp *flip_clock_app = new FlipClockApp();
    if (!phone->installApp(flip_clock_app)) {
        printf("Failed to install Flip Clock APP\n");
        delete flip_clock_app;
    } else {
        printf("Flip Clock APP installed successfully\n");
    }
    // 13. Analog Clock
    AnalogClockApp *analog_clock_app = new AnalogClockApp();
    if (!phone->installApp(analog_clock_app)) {
        printf("Failed to install Analog Clock APP\n");
        delete analog_clock_app;
    } else {
        printf("Analog Clock APP installed successfully\n");
    }
    // 3. 设置 APP（WiFi 连接 + 屏幕亮度）
    SettingsApp *settings_app = new SettingsApp();
    if (!phone->installApp(settings_app)) {
        printf("Failed to install Settings APP\n");
        delete settings_app;
    } else {
        printf("Settings APP installed successfully\n");
    }

    // LED Color APP
    LedColorApp *led_color_app = new LedColorApp();
    if (!phone->installApp(led_color_app)) {
        printf("Failed to install LED Color APP\n");
        delete led_color_app;
    } else {
        printf("LED Color APP installed successfully\n");
    }

    // RGB Music Clock APP
    RgbMusicClockApp *rgb_music_clock_app = new RgbMusicClockApp();
    if (!phone->installApp(rgb_music_clock_app)) {
        printf("Failed to install RGB Music Clock APP\n");
        delete rgb_music_clock_app;
    } else {
        printf("RGB Music Clock APP installed successfully\n");
    }

    // GPIO9 capacitive touch detector
    TouchGpio9App *touch_gpio9_app = new TouchGpio9App();
    if (!phone->installApp(touch_gpio9_app)) {
        printf("Failed to install Touch GPIO9 APP\n");
        delete touch_gpio9_app;
    } else {
        printf("Touch GPIO9 APP installed successfully\n");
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
    
    /* LVGL 内置性能监控会在屏幕上叠加 FPS/CPU 信息，正常运行时保持关闭。 */

    /* 触摸指示圆点：仅在 DEBUG 模式下启用。
     * 生产构建中禁用：该圆点每次触摸移动都会触发 lv_layer_top() 的 dirty area，
     * 导致 LVGL 每帧额外重绘一个 20×20 区域，并污染 display dirty rect 合并逻辑，
     * 对滑动流畅度有可见影响。 */
#if CONFIG_LOG_MAXIMUM_LEVEL >= 4  /* 仅 DEBUG log level 时显示 */
    touch_indicator = lv_obj_create(lv_layer_top());
    lv_obj_set_size(touch_indicator, 20, 20);
    lv_obj_set_style_radius(touch_indicator, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(touch_indicator, lv_color_hex(0xFF0000), 0);
    lv_obj_set_style_bg_opa(touch_indicator, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(touch_indicator, 0, 0);
    lv_obj_add_flag(touch_indicator, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(touch_indicator, LV_OBJ_FLAG_FLOATING);
    lv_obj_clear_flag(touch_indicator, LV_OBJ_FLAG_CLICKABLE);
    printf("Touch indicator created (DEBUG only)\n");
#else
    touch_indicator = NULL;  /* 正式构建：不创建，touch_read_cb 中 NULL 检查会跳过移动 */
    printf("Touch indicator disabled (release build)\n");
#endif

    // 强制首帧渲染：确保 Brookesia home screen 立即绘制到屏幕
    lv_obj_invalidate(lv_scr_act());
    lv_refr_now(lvgl_display);

    /* ---- LVGL 主循环 ----
     * 策略：lv_timer_handler() 返回下次最早定时器到期时间（ms）。
     * - 若 < 2ms：直接 taskYIELD，不睡眠，保持高帧率（触摸/动画活跃时）
     * - 若 2~50ms：精确延迟，节省 CPU
     * - 上限 50ms（避免触摸响应超过 50ms）                              */
    while (1) {
        if (eez_ui_active) {
            ui_tick();
        }

        uint32_t task_delay_ms = lv_timer_handler();

        /* 限制延迟范围 */
        if (task_delay_ms > 50) {
            task_delay_ms = 50;
        }

        if (task_delay_ms <= 1) {
            taskYIELD();   /* 有待处理任务，让出一个 tick 后立即返回 */
        } else {
            vTaskDelay(pdMS_TO_TICKS(task_delay_ms));
        }
    }
}

extern "C" void app_main(void)
{
    printf("Hello world!\n");

    // 初始化 WiFi 并启动 SNTP 时间同步（北京时间 CST+8）
    wifi_sntp_init();

    // 初始化 LCD
    esp_lcd_panel_handle_t panel_handle = NULL;
    LCD_Init(&panel_handle);
    printf("LCD initialized\n");

    // 初始化 LVGL
    lv_init();
    printf("LVGL initialized\n");

    /* ---- Queued DMA 信号量：计数上限 1，初始值 1（首次 flush_cb 可直接入队）---- */
    s_dma_sem = xSemaphoreCreateCounting(1, 1);
    assert(s_dma_sem != NULL);

    // 创建 LVGL 显示器
    lvgl_display = lv_display_create(EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES);
    lv_display_set_color_format(lvgl_display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(lvgl_display, lvgl_flush_cb);
    lv_display_set_user_data(lvgl_display, panel_handle);
    LCD_SetFlushDoneCallback(lvgl_flush_done_cb, lvgl_display);

    printf("Display created\n");

    /* SPI DMA 仅支持内部 RAM — 渲染缓冲区必须在内部 DMA RAM */
    printf("Internal free RAM before buffers: %u KB\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL) / 1024);

    size_t buf_lines = EXAMPLE_LVGL_DRAW_BUF_LINES;
    size_t buffer_size = EXAMPLE_LCD_H_RES * buf_lines * sizeof(lv_color_t);
    void *buf1 = heap_caps_malloc(buffer_size, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    void *buf2 = heap_caps_malloc(buffer_size, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);

    /* 分配失败时逐级缩小行数 */
    while ((!buf1 || !buf2) && buf_lines >= 5) {
        free(buf1); free(buf2);
        buf_lines -= 5;
        buffer_size = EXAMPLE_LCD_H_RES * buf_lines * sizeof(lv_color_t);
        buf1 = heap_caps_malloc(buffer_size, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        buf2 = heap_caps_malloc(buffer_size, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    }
    if (!buf1 || !buf2) {
        printf("ERROR: cannot allocate DMA buffers! Internal RAM exhausted.\n");
        free(buf1); free(buf2);
        while (1) vTaskDelay(1000);
    }
    lv_display_set_buffers(lvgl_display, buf1, buf2, buffer_size, LV_DISPLAY_RENDER_MODE_PARTIAL);
    g_lvgl_buf1 = buf1;
    g_lvgl_buf2 = buf2;
    g_lvgl_buf_size = buffer_size;
    g_lvgl_buf_lines = buf_lines;
    printf("LVGL buffers: internal DMA RAM, %u lines × 2 = %u KB\n",
           (unsigned)buf_lines, (unsigned)(buffer_size * 2 / 1024));

    /* 脏区对齐到偶数像素，改善 DMA 效率 */
    lv_display_add_event_cb(lvgl_display, lvgl_rounder_cb, LV_EVENT_INVALIDATE_AREA, NULL);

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

    /* ---- 触摸/滚动跟手参数调优 ----
     * scroll_limit : 触发滚动所需的最小移动像素（默认 10）→ 5px，更快响应手指移动
     * scroll_throw  : 松手后惯性衰减系数（默认 10，越大衰减越快越果断）
     *                → 18：松手后约 3~4 帧停止，减少低帧率下的"拖尾卡顿帧"
     *                （原来 6 会产生 10~20 帧减速动画，在 20fps 硬件上视觉最糟糕）
     * long_press_time: 长按触发时间 ms（默认 400）→ 500，避免快速滑动误触长按 */
    lv_indev_set_scroll_limit(lvgl_touch_indev, 5);
    lv_indev_set_scroll_throw(lvgl_touch_indev, 18);
    lv_indev_set_long_press_time(lvgl_touch_indev, 500);
    printf("Touch indev tuned: scroll_limit=5 scroll_throw=18 long_press=500ms\n");
    printf("Touch input device registered\n");

    printf("Free heap before tasks: %lu KB (PSRAM+internal)\n",
           (unsigned long)esp_get_free_heap_size() / 1024);
    printf("Free internal heap: %lu KB\n",
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);

    // LVGL tick task stays low priority so CPU0 idle/WiFi can still run.
    BaseType_t tick_ret = xTaskCreate(lvgl_tick_task, "LVGL_tick", 1536, NULL, 1, NULL);
    printf("LVGL tick task: %s\n", tick_ret == pdPASS ? "OK" : "FAIL");

    /* LVGL 主任务栈放 PSRAM，释放内部 RAM 给 SPI DMA 缓冲区
     * StaticTask TCB 必须在内部 RAM（FreeRTOS 要求）*/
    static StaticTask_t s_lvgl_tcb;
    StackType_t *lvgl_stack = (StackType_t *)heap_caps_malloc(
        EXAMPLE_LVGL_TASK_STACK_SIZE, MALLOC_CAP_SPIRAM);
    if (lvgl_stack) {
        xTaskCreateStaticPinnedToCore(
            lvgl_task, "LVGL_main",
            EXAMPLE_LVGL_TASK_STACK_SIZE / sizeof(StackType_t),
            NULL, EXAMPLE_LVGL_TASK_PRIORITY,
            lvgl_stack, &s_lvgl_tcb, 1);
        printf("LVGL main task: OK (PSRAM stack %d KB, pinned CPU1)\n",
               EXAMPLE_LVGL_TASK_STACK_SIZE / 1024);
    } else {
        BaseType_t r = xTaskCreate(lvgl_task, "LVGL_main",
                                   EXAMPLE_LVGL_TASK_STACK_SIZE, NULL,
                                   EXAMPLE_LVGL_TASK_PRIORITY, NULL);
        printf("LVGL main task: %s (internal stack fallback)\n", r == pdPASS ? "OK" : "FAIL");
    }

    printf("LVGL tasks created, initialization complete\n");
}
