#include "rgb_music_clock_app.hpp"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_log.h"

#include "app_icons.hpp"
#include "audio_resource.hpp"

#define SPEC_BAR_COUNT           24
#define SPEC_REFRESH_MS          40
#define SPEC_READ_SAMPLES        256
#define SPEC_TASK_STACK          (5 * 1024)
#define SPEC_TASK_PRIORITY       2

#define SPEC_I2S_RX_SCK_PIN      ((gpio_num_t)5)
#define SPEC_I2S_RX_SD_PIN       ((gpio_num_t)6)
#define SPEC_I2S_RX_WS_PIN       ((gpio_num_t)4)
#define SPEC_SAMPLE_RATE         16000
#define SPEC_RX_BITS             I2S_DATA_BIT_WIDTH_32BIT
#define SPEC_RX_MODE             I2S_SLOT_MODE_STEREO

static const char *TAG = "RgbMusicClock";

static i2s_chan_handle_t s_rx = nullptr;
static TaskHandle_t s_audio_task = nullptr;
static lv_timer_t *s_ui_timer = nullptr;

static volatile bool s_closing = false;
static volatile bool s_running = false;
static volatile bool s_mic_live = false;
static volatile uint8_t s_bins[SPEC_BAR_COUNT] = {0};
static volatile uint8_t s_level = 0;
static volatile uint8_t s_peak = 0;
static volatile uint16_t s_hue_base = 0;
static char s_mode_text[48] = "MIC STANDBY";

static lv_obj_t *s_root = nullptr;
static lv_obj_t *s_clock_hm = nullptr;
static lv_obj_t *s_clock_s = nullptr;
static lv_obj_t *s_date_label = nullptr;
static lv_obj_t *s_mode_label = nullptr;
static lv_obj_t *s_peak_label = nullptr;
static lv_obj_t *s_bar_box = nullptr;
static lv_obj_t *s_bars[SPEC_BAR_COUNT] = {nullptr};

static inline int16_t mic_extract_sample(int32_t raw)
{
    return (int16_t)(raw >> 16);
}

static void set_mode_text(const char *text)
{
    if (!text) {
        text = "MIC STANDBY";
    }
    strlcpy(s_mode_text, text, sizeof(s_mode_text));
    ESP_LOGI(TAG, "%s", s_mode_text);
}

static bool audio_init_rx(void)
{
    if (s_rx) {
        return true;
    }

    i2s_chan_config_t cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    cfg.dma_desc_num = 2;
    cfg.dma_frame_num = 64;

    esp_err_t err = i2s_new_channel(&cfg, nullptr, &s_rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_new_channel failed: %s", esp_err_to_name(err));
        s_rx = nullptr;
        return false;
    }

    i2s_std_config_t rx = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SPEC_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(SPEC_RX_BITS, SPEC_RX_MODE),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = SPEC_I2S_RX_SCK_PIN,
            .ws = SPEC_I2S_RX_WS_PIN,
            .dout = I2S_GPIO_UNUSED,
            .din = SPEC_I2S_RX_SD_PIN,
            .invert_flags = {},
        },
    };

    err = i2s_channel_init_std_mode(s_rx, &rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s init failed: %s", esp_err_to_name(err));
        i2s_del_channel(s_rx);
        s_rx = nullptr;
        return false;
    }

    err = i2s_channel_enable(s_rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s enable failed: %s", esp_err_to_name(err));
        i2s_del_channel(s_rx);
        s_rx = nullptr;
        return false;
    }

    return true;
}

static void audio_deinit_rx(void)
{
    if (!s_rx) {
        return;
    }
    i2s_channel_disable(s_rx);
    i2s_del_channel(s_rx);
    s_rx = nullptr;
    audio_resource_release(TAG, AUDIO_RESOURCE_RX);
}

void RgbMusicClockApp::audio_task(void *arg)
{
    (void)arg;
    s_audio_task = xTaskGetCurrentTaskHandle();

    int32_t *samples = (int32_t *)heap_caps_malloc(
        SPEC_READ_SAMPLES * sizeof(int32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!samples) {
        set_mode_text("SIM MODE: NO BUFFER");
    }

    bool acquired = false;
    if (samples) {
        acquired = audio_resource_acquire(TAG, AUDIO_RESOURCE_RX, 900);
    }

    if (acquired && audio_init_rx()) {
        s_mic_live = true;
        set_mode_text("MIC LIVE");
    } else {
        s_mic_live = false;
        if (acquired) {
            audio_resource_release(TAG, AUDIO_RESOURCE_RX);
        }
        set_mode_text("SIM MODE");
    }

    s_running = true;
    float phase = 0.0f;
    float smooth = 0.0f;

    while (!s_closing) {
        uint8_t level_local = 0;

        if (s_mic_live && samples && s_rx) {
            size_t br = 0;
            esp_err_t err = i2s_channel_read(s_rx, samples, SPEC_READ_SAMPLES * sizeof(int32_t),
                                             &br, pdMS_TO_TICKS(70));
            if (err == ESP_OK && br > 0) {
                size_t n = br / sizeof(int32_t);
                uint64_t acc = 0;
                uint32_t cnt = 0;
                for (size_t i = 1; i < n; i += 2) {
                    int16_t v = mic_extract_sample(samples[i]);
                    int32_t av = v >= 0 ? v : -v;
                    acc += (uint32_t)av;
                    cnt++;
                }

                if (cnt > 0) {
                    float energy = (float)acc / (float)cnt;
                    float norm = (energy - 70.0f) / 2300.0f;
                    if (norm < 0.0f) norm = 0.0f;
                    if (norm > 1.0f) norm = 1.0f;
                    smooth += (norm - smooth) * (norm > smooth ? 0.34f : 0.11f);
                    level_local = (uint8_t)(smooth * 100.0f + 0.5f);
                }
            }
        } else {
            float t = (float)lv_tick_get() * 0.001f;
            float fake = 0.45f + 0.35f * sinf(t * 2.2f) + 0.20f * sinf(t * 4.9f);
            if (fake < 0.0f) fake = 0.0f;
            if (fake > 1.0f) fake = 1.0f;
            level_local = (uint8_t)(fake * 100.0f);
            vTaskDelay(pdMS_TO_TICKS(20));
        }

        phase += 0.17f + (float)level_local * 0.0032f;
        if (phase > 100000.0f) {
            phase = 0.0f;
        }

        for (int i = 0; i < SPEC_BAR_COUNT; i++) {
            float wave1 = sinf(phase + i * 0.42f);
            float wave2 = sinf(phase * 0.67f + i * 0.85f);
            float shape = (wave1 * 0.65f + wave2 * 0.35f + 1.0f) * 0.5f;
            uint32_t jitter = ((uint32_t)(phase * 17.0f) + (uint32_t)(i * 13)) & 0x07;
            int value = (int)(level_local * (0.30f + 0.80f * shape)) + (int)jitter;
            if (value > 100) value = 100;
            if (value < 4) value = 4;
            s_bins[i] = (uint8_t)value;
        }

        s_level = level_local;
        if (level_local > s_peak) {
            s_peak = level_local;
        } else if (s_peak > 0) {
            uint8_t peak = s_peak;
            peak--;
            s_peak = peak;
        }
        s_hue_base = (uint16_t)((s_hue_base + 2 + level_local / 20) % 360);

        vTaskDelay(pdMS_TO_TICKS(18));
    }

    if (s_mic_live) {
        audio_deinit_rx();
    }

    if (samples) {
        free(samples);
    }

    s_mic_live = false;
    s_running = false;
    s_audio_task = nullptr;
    vTaskDelete(nullptr);
}

bool RgbMusicClockApp::start_capture(void)
{
    if (s_audio_task) {
        return true;
    }

    s_closing = false;
    s_level = 0;
    s_peak = 0;
    memset((void *)s_bins, 0, sizeof(s_bins));

    BaseType_t ok = xTaskCreatePinnedToCore(
        audio_task, "rgb_spec", SPEC_TASK_STACK, nullptr, SPEC_TASK_PRIORITY, &s_audio_task, 0);
    if (ok != pdPASS) {
        set_mode_text("TASK START FAIL");
        s_audio_task = nullptr;
        return false;
    }

    return true;
}

void RgbMusicClockApp::stop_capture(void)
{
    if (!s_audio_task) {
        if (s_rx) {
            audio_deinit_rx();
        }
        return;
    }

    s_closing = true;
    for (int i = 0; i < 40 && s_audio_task; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    if (s_audio_task) {
        vTaskDelete(s_audio_task);
        s_audio_task = nullptr;
    }

    if (s_rx) {
        audio_deinit_rx();
    }
    s_running = false;
    s_mic_live = false;
}

void RgbMusicClockApp::ui_timer_cb(lv_timer_t *t)
{
    (void)t;

    if (!s_root) {
        return;
    }

    time_t now;
    struct tm info;
    time(&now);
    localtime_r(&now, &info);

    if (s_clock_hm) {
        lv_label_set_text_fmt(s_clock_hm, "%02d:%02d", info.tm_hour, info.tm_min);
    }
    if (s_clock_s) {
        lv_label_set_text_fmt(s_clock_s, ":%02d", info.tm_sec);
    }
    if (s_date_label) {
        lv_label_set_text_fmt(s_date_label, "%04d-%02d-%02d", info.tm_year + 1900,
                              info.tm_mon + 1, info.tm_mday);
    }

    if (s_mode_label) {
        lv_label_set_text(s_mode_label, s_mode_text);
    }
    if (s_peak_label) {
        lv_label_set_text_fmt(s_peak_label, "LEVEL %u   PEAK %u", (unsigned)s_level,
                              (unsigned)s_peak);
    }

    uint16_t hue = s_hue_base;
    for (int i = 0; i < SPEC_BAR_COUNT; i++) {
        lv_obj_t *bar = s_bars[i];
        if (!bar) {
            continue;
        }

        uint8_t v = s_bins[i];
        int h = 10 + (v * 118) / 100;
        int x = 8 + i * 14;
        int y = 132 - h;
        lv_obj_set_pos(bar, x, y);
        lv_obj_set_size(bar, 10, h);

        uint16_t bar_hue = (uint16_t)((hue + i * 10) % 360);
        uint8_t bar_val = (uint8_t)(35 + (v * 65) / 100);
        lv_color_t c = lv_color_hsv_to_rgb(bar_hue, 92, bar_val);
        lv_obj_set_style_bg_color(bar, c, 0);
        lv_obj_set_style_shadow_color(bar, c, 0);
        lv_obj_set_style_shadow_width(bar, 10 + (v / 12), 0);
        lv_obj_set_style_shadow_opa(bar, LV_OPA_40, 0);
    }
}

void RgbMusicClockApp::build_ui(lv_obj_t *scr)
{
    s_root = lv_obj_create(scr);
    lv_obj_set_size(s_root, 466, 466);
    lv_obj_center(s_root);
    lv_obj_set_style_pad_all(s_root, 0, 0);
    lv_obj_set_style_border_width(s_root, 0, 0);
    lv_obj_set_style_radius(s_root, 0, 0);
    lv_obj_set_style_bg_color(s_root, lv_color_hex(0x07080E), 0);
    lv_obj_clear_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *glow_top = lv_obj_create(s_root);
    lv_obj_set_size(glow_top, 420, 170);
    lv_obj_align(glow_top, LV_ALIGN_TOP_MID, 0, -35);
    lv_obj_set_style_radius(glow_top, 140, 0);
    lv_obj_set_style_border_width(glow_top, 0, 0);
    lv_obj_set_style_bg_color(glow_top, lv_color_hex(0x123362), 0);
    lv_obj_set_style_bg_opa(glow_top, LV_OPA_50, 0);
    lv_obj_clear_flag(glow_top, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(s_root);
    lv_label_set_text(title, "RGB MUSIC CLOCK");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0x9EBBFF), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 16);

    s_mode_label = lv_label_create(s_root);
    lv_label_set_text(s_mode_label, "MIC STANDBY");
    lv_obj_set_style_text_font(s_mode_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_mode_label, lv_color_hex(0x8FA2C5), 0);
    lv_obj_align(s_mode_label, LV_ALIGN_TOP_MID, 0, 38);

    s_clock_hm = lv_label_create(s_root);
    lv_label_set_text(s_clock_hm, "--:--");
    lv_obj_set_style_text_font(s_clock_hm, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(s_clock_hm, lv_color_hex(0xEAF1FF), 0);
    lv_obj_align(s_clock_hm, LV_ALIGN_TOP_MID, -18, 82);

    s_clock_s = lv_label_create(s_root);
    lv_label_set_text(s_clock_s, ":--");
    lv_obj_set_style_text_font(s_clock_s, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(s_clock_s, lv_color_hex(0x7FD8FF), 0);
    lv_obj_align_to(s_clock_s, s_clock_hm, LV_ALIGN_OUT_RIGHT_BOTTOM, 6, -8);

    s_date_label = lv_label_create(s_root);
    lv_label_set_text(s_date_label, "----.--.--");
    lv_obj_set_style_text_font(s_date_label, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(s_date_label, lv_color_hex(0xB8C8EA), 0);
    lv_obj_align(s_date_label, LV_ALIGN_TOP_MID, 0, 150);

    s_peak_label = lv_label_create(s_root);
    lv_label_set_text(s_peak_label, "LEVEL 0   PEAK 0");
    lv_obj_set_style_text_font(s_peak_label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_peak_label, lv_color_hex(0xC5D5F8), 0);
    lv_obj_align(s_peak_label, LV_ALIGN_TOP_MID, 0, 178);

    s_bar_box = lv_obj_create(s_root);
    lv_obj_set_size(s_bar_box, 352, 132);
    lv_obj_align(s_bar_box, LV_ALIGN_BOTTOM_MID, 0, -34);
    lv_obj_set_style_pad_all(s_bar_box, 0, 0);
    lv_obj_set_style_radius(s_bar_box, 16, 0);
    lv_obj_set_style_border_width(s_bar_box, 0, 0);
    lv_obj_set_style_bg_color(s_bar_box, lv_color_hex(0x0F1325), 0);
    lv_obj_set_style_bg_opa(s_bar_box, LV_OPA_80, 0);
    lv_obj_clear_flag(s_bar_box, LV_OBJ_FLAG_SCROLLABLE);

    for (int i = 0; i < SPEC_BAR_COUNT; i++) {
        s_bars[i] = lv_obj_create(s_bar_box);
        lv_obj_set_style_radius(s_bars[i], 6, 0);
        lv_obj_set_style_border_width(s_bars[i], 0, 0);
        lv_obj_set_style_bg_color(s_bars[i], lv_color_hex(0x35A5FF), 0);
        lv_obj_set_style_bg_opa(s_bars[i], LV_OPA_COVER, 0);
        lv_obj_set_style_shadow_width(s_bars[i], 10, 0);
        lv_obj_set_style_shadow_color(s_bars[i], lv_color_hex(0x35A5FF), 0);
        lv_obj_set_style_shadow_opa(s_bars[i], LV_OPA_40, 0);
        lv_obj_set_size(s_bars[i], 10, 10);
        lv_obj_set_pos(s_bars[i], 8 + i * 14, 122);
        lv_obj_clear_flag(s_bars[i], LV_OBJ_FLAG_SCROLLABLE);
    }

    ui_timer_cb(nullptr);
}

void RgbMusicClockApp::cleanup_ui(void)
{
    if (s_ui_timer) {
        lv_timer_del(s_ui_timer);
        s_ui_timer = nullptr;
    }

    if (s_root) {
        lv_obj_delete(s_root);
        s_root = nullptr;
    }

    s_clock_hm = nullptr;
    s_clock_s = nullptr;
    s_date_label = nullptr;
    s_mode_label = nullptr;
    s_peak_label = nullptr;
    s_bar_box = nullptr;
    memset(s_bars, 0, sizeof(s_bars));
}

RgbMusicClockApp::RgbMusicClockApp()
    : ESP_Brookesia_PhoneApp("RGB Beat", &app_icon_led_color, true, false, false)
{
}

bool RgbMusicClockApp::run(void)
{
    cleanup_ui();
    build_ui(lv_scr_act());
    if (!s_ui_timer) {
        s_ui_timer = lv_timer_create(ui_timer_cb, SPEC_REFRESH_MS, nullptr);
    }
    start_capture();
    return true;
}

bool RgbMusicClockApp::pause(void)
{
    cleanup_ui();
    stop_capture();
    return true;
}

bool RgbMusicClockApp::resume(void)
{
    return run();
}

bool RgbMusicClockApp::close(void)
{
    cleanup_ui();
    stop_capture();
    return true;
}

bool RgbMusicClockApp::back(void)
{
    cleanup_ui();
    stop_capture();
    notifyCoreClosed();
    return true;
}
