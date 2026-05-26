#include "flip_clock_app.hpp"
#include "app_icons.hpp"
#include "system_api.hpp"
#include "audio_resource.hpp"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "driver/i2s_std.h"
#include "driver/touch_pad.h"

#define SAFE_X 68
#define SAFE_Y 68
#define SAFE_W 330
#define SAFE_H 330

#define FC_I2S_TX_DIN_PIN      ((gpio_num_t)7)
#define FC_I2S_TX_BCLK_PIN     ((gpio_num_t)15)
#define FC_I2S_TX_LRCK_PIN     ((gpio_num_t)16)
#define FC_TICK_SAMPLE_RATE    16000
#define FC_TICK_SAMPLES        320
#define FC_TICK_TASK_STACK     (4 * 1024)
#define FC_TOUCH_CHANNEL       TOUCH_PAD_NUM9
#define FC_TOUCH_SENSITIVITY   0.10f

static const char *TAG = "FlipClock";

static lv_timer_t *s_clock_timer = nullptr;
static lv_obj_t *s_digit_lbl[6] = {};
static lv_obj_t *s_digit_lbl_bold[6] = {};
static lv_obj_t *s_digit_bottom_lbl[6] = {};
static lv_obj_t *s_digit_bottom_lbl_bold[6] = {};
static lv_obj_t *s_digit_card[6] = {};
static lv_obj_t *s_digit_bottom_panel[6] = {};
static lv_obj_t *s_flip_top_panel[6] = {};
static lv_obj_t *s_flip_top_lbl[6] = {};
static lv_obj_t *s_flip_bottom_panel[6] = {};
static lv_obj_t *s_flip_bottom_lbl[6] = {};
static lv_obj_t *s_date_lbl = nullptr;
static lv_obj_t *s_ampm_lbl = nullptr;
static lv_obj_t *s_tick_lbl = nullptr;
static lv_timer_t *s_touch_timer = nullptr;
static int s_last_sec = -1;
static bool s_tick_sound_enabled = false;
static uint32_t s_touch_base = 0;
static int64_t s_touch_last_us = 0;
static TaskHandle_t s_tick_task = nullptr;
static i2s_chan_handle_t s_tick_tx = nullptr;
static volatile bool s_tick_task_closing = false;
static bool s_tick_tx_enabled = false;
static bool s_metrics_logged = false;
static int16_t s_tick_silence[128 * 2] = {};

static uint8_t s_flip_clock_icon_map[72 * 72 * 4];

static lv_image_dsc_t make_flip_clock_icon_desc(void)
{
    lv_image_dsc_t dsc = {};
    dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    dsc.header.flags = 0;
    dsc.header.w = 72;
    dsc.header.h = 72;
    dsc.header.stride = 72 * 4;
    dsc.data_size = sizeof(s_flip_clock_icon_map);
    dsc.data = s_flip_clock_icon_map;
    return dsc;
}

const lv_image_dsc_t app_icon_flip_clock = make_flip_clock_icon_desc();

static void put_icon_px(int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    if (x < 0 || x >= 72 || y < 0 || y >= 72) return;
    uint8_t *p = &s_flip_clock_icon_map[(y * 72 + x) * 4];
    p[0] = b;
    p[1] = g;
    p[2] = r;
    p[3] = a;
}

static bool inside_round_rect(int x, int y, int rx, int ry, int rw, int rh, int rr)
{
    if (x < rx || x >= rx + rw || y < ry || y >= ry + rh) return false;
    int cx = x < rx + rr ? rx + rr : (x >= rx + rw - rr ? rx + rw - rr - 1 : x);
    int cy = y < ry + rr ? ry + rr : (y >= ry + rh - rr ? ry + rh - rr - 1 : y);
    int dx = x - cx;
    int dy = y - cy;
    return dx * dx + dy * dy <= rr * rr;
}

__attribute__((constructor)) static void init_flip_clock_icon(void)
{
    memset(s_flip_clock_icon_map, 0, sizeof(s_flip_clock_icon_map));
    for (int y = 0; y < 72; y++) {
        for (int x = 0; x < 72; x++) {
            if (!inside_round_rect(x, y, 4, 4, 64, 64, 17)) continue;
            uint8_t shade = (uint8_t)(26 + y / 3);
            put_icon_px(x, y, shade, shade + 2, shade + 8, 255);
        }
    }
    for (int y = 16; y < 55; y++) {
        for (int x = 10; x < 62; x++) {
            if (!inside_round_rect(x, y, 10, 16, 52, 39, 8)) continue;
            uint8_t c = y < 35 ? 48 : 30;
            put_icon_px(x, y, c, c + 2, c + 8, 255);
        }
    }
    for (int x = 12; x < 60; x++) put_icon_px(x, 35, 6, 7, 10, 255);
    for (int y = 22; y < 49; y++) put_icon_px(35, y, 8, 9, 13, 255);
    for (int y = 24; y < 47; y++) {
        for (int x = 17; x < 30; x++) {
            if (x < 20 || x > 27 || y < 27 || y > 43) put_icon_px(x, y, 245, 226, 188, 255);
        }
        for (int x = 42; x < 55; x++) {
            if (y < 28 || y > 42 || x < 45 || x > 52) put_icon_px(x, y, 245, 226, 188, 255);
        }
    }
    for (int y = 9; y < 19; y++) {
        for (int x = 18; x < 54; x++) {
            if (inside_round_rect(x, y, 18, 9, 36, 10, 5)) put_icon_px(x, y, 255, 245, 218, 130);
        }
    }
}

static const char *weekday_name(int wday)
{
    static const char *names[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
    if (wday < 0 || wday > 6) return "--";
    return names[wday];
}

static void update_tick_label(void)
{
    if (s_tick_lbl) {
        lv_label_set_text_fmt(s_tick_lbl, "GPIO9 Tick Sound: %s", s_tick_sound_enabled ? "On" : "Off");
    }
}

static bool touch9_init(void)
{
    esp_err_t err = touch_pad_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "Touch9 init failed: %s", esp_err_to_name(err));
        return false;
    }
    touch_pad_config(FC_TOUCH_CHANNEL);
    touch_pad_denoise_t dn = { TOUCH_PAD_DENOISE_BIT4, TOUCH_PAD_DENOISE_CAP_L4 };
    touch_pad_denoise_set_config(&dn);
    touch_pad_denoise_enable();
    touch_pad_set_fsm_mode(TOUCH_FSM_MODE_TIMER);
    touch_pad_fsm_start();
    vTaskDelay(pdMS_TO_TICKS(120));

    s_touch_base = 0;
    for (int r = 0; r < 6; r++) {
        touch_pad_read_benchmark(FC_TOUCH_CHANNEL, &s_touch_base);
        if (s_touch_base > 0) break;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (!s_touch_base) {
        ESP_LOGW(TAG, "Touch9 baseline unavailable");
        return false;
    }
    touch_pad_set_thresh(FC_TOUCH_CHANNEL, (uint32_t)(s_touch_base * FC_TOUCH_SENSITIVITY));
    ESP_LOGI(TAG, "Touch9 base=%lu thresh=%lu",
             (unsigned long)s_touch_base,
             (unsigned long)(uint32_t)(s_touch_base * FC_TOUCH_SENSITIVITY));
    return true;
}

static bool touch9_pressed(void)
{
    if (!s_touch_base) return false;
    uint32_t v = 0;
    touch_pad_read_raw_data(FC_TOUCH_CHANNEL, &v);
    return (v > s_touch_base) &&
           ((v - s_touch_base) > (uint32_t)(s_touch_base * FC_TOUCH_SENSITIVITY));
}

static bool tick_audio_init(void)
{
    if (s_tick_tx) return true;
    if (!audio_resource_acquire(TAG, AUDIO_RESOURCE_TX, 0)) {
        ESP_LOGW(TAG, "Tick I2S TX busy: owner=%s", audio_resource_tx_owner() ? audio_resource_tx_owner() : "-");
        return false;
    }
    i2s_chan_config_t cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    cfg.dma_desc_num = 2;
    cfg.dma_frame_num = 64;
    esp_err_t err = i2s_new_channel(&cfg, &s_tick_tx, nullptr);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Tick I2S TX unavailable: %s", esp_err_to_name(err));
        s_tick_tx = nullptr;
        audio_resource_release(TAG, AUDIO_RESOURCE_TX);
        return false;
    }

    i2s_std_config_t tx = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(FC_TICK_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = FC_I2S_TX_BCLK_PIN,
            .ws = FC_I2S_TX_LRCK_PIN,
            .dout = FC_I2S_TX_DIN_PIN,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {},
        },
    };
    err = i2s_channel_init_std_mode(s_tick_tx, &tx);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Tick I2S TX init failed: %s", esp_err_to_name(err));
        i2s_del_channel(s_tick_tx);
        s_tick_tx = nullptr;
        audio_resource_release(TAG, AUDIO_RESOURCE_TX);
        return false;
    }
    ESP_LOGI(TAG, "Tick I2S TX ready");
    return true;
}

static void tick_audio_stop(void)
{
    if (!s_tick_tx || !s_tick_tx_enabled) return;
    size_t bw = 0;
    i2s_channel_write(s_tick_tx, s_tick_silence, sizeof(s_tick_silence), &bw, pdMS_TO_TICKS(30));
    esp_err_t err = i2s_channel_disable(s_tick_tx);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "Tick I2S disable failed: %s", esp_err_to_name(err));
    }
    s_tick_tx_enabled = false;
}

static void play_tick_sound(void)
{
    if (!tick_audio_init()) return;
    esp_err_t err = i2s_channel_enable(s_tick_tx);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "Tick I2S enable failed: %s", esp_err_to_name(err));
        return;
    }
    s_tick_tx_enabled = true;

    int16_t pcm[FC_TICK_SAMPLES * 2];
    int amp = 900 + (sys_get_volume() * 22);
    if (amp > 2800) amp = 2800;
    for (int i = 0; i < FC_TICK_SAMPLES; i++) {
        int env = FC_TICK_SAMPLES - i;
        int sign = ((i / 4) & 1) ? -1 : 1;
        int16_t sample = (int16_t)(sign * amp * env / FC_TICK_SAMPLES);
        pcm[i * 2] = sample;
        pcm[i * 2 + 1] = sample;
    }
    size_t bw = 0;
    i2s_channel_write(s_tick_tx, pcm, sizeof(pcm), &bw, pdMS_TO_TICKS(40));
    tick_audio_stop();
    if (s_tick_tx) {
        i2s_del_channel(s_tick_tx);
        s_tick_tx = nullptr;
        audio_resource_release(TAG, AUDIO_RESOURCE_TX);
    }
}

static void tick_sound_task(void *arg)
{
    (void)arg;
    while (!s_tick_task_closing) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(250));
        if (s_tick_task_closing) break;
        if (s_tick_sound_enabled) play_tick_sound();
    }
    tick_audio_stop();
    if (s_tick_tx) {
        i2s_del_channel(s_tick_tx);
        s_tick_tx = nullptr;
        audio_resource_release(TAG, AUDIO_RESOURCE_TX);
    }
    s_tick_task = nullptr;
    vTaskDelete(nullptr);
}

static void start_tick_task(void)
{
    if (s_tick_task) return;
    s_tick_task_closing = false;
    BaseType_t ok = xTaskCreatePinnedToCore(tick_sound_task, "flip_tick", FC_TICK_TASK_STACK, nullptr, 4, &s_tick_task, 0);
    if (ok != pdPASS) {
        ESP_LOGW(TAG, "Tick sound task create failed");
        s_tick_task = nullptr;
    }
}

static void stop_tick_task(void)
{
    if (!s_tick_task) {
        tick_audio_stop();
        return;
    }
    s_tick_sound_enabled = false;
    update_tick_label();
    s_tick_task_closing = true;
    xTaskNotifyGive(s_tick_task);
    for (int i = 0; i < 30 && s_tick_task; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

static void touch_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (!touch9_pressed()) return;
    int64_t now = esp_timer_get_time();
    if (now - s_touch_last_us < 650 * 1000) return;
    s_touch_last_us = now;
    s_tick_sound_enabled = !s_tick_sound_enabled;
    ESP_LOGI(TAG, "GPIO9 Tick Sound -> %s", s_tick_sound_enabled ? "On" : "Off");
    update_tick_label();
    if (s_tick_sound_enabled && s_tick_task) {
        xTaskNotifyGive(s_tick_task);
    }
}

static lv_obj_t *create_flip_digit(lv_obj_t *parent, int x, int idx)
{
    lv_obj_t *card = lv_obj_create(parent);
    lv_obj_set_size(card, 58, 124);
    lv_obj_set_pos(card, x, 0);
    lv_obj_set_style_radius(card, 11, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(0x151515), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_set_style_shadow_width(card, 10, 0);
    lv_obj_set_style_shadow_ofs_y(card, 5, 0);
    lv_obj_set_style_shadow_color(card, lv_color_hex(0x0B0C10), 0);
    lv_obj_set_style_shadow_opa(card, LV_OPA_50, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    s_digit_card[idx] = card;

    lv_obj_t *top = lv_obj_create(card);
    lv_obj_set_size(top, 58, 62);
    lv_obj_align(top, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_radius(top, 11, 0);
    lv_obj_set_style_bg_color(top, lv_color_hex(0x242424), 0);
    lv_obj_set_style_bg_opa(top, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(top, 0, 0);
    lv_obj_set_style_pad_all(top, 0, 0);
    lv_obj_clear_flag(top, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *bottom = lv_obj_create(card);
    lv_obj_set_size(bottom, 58, 62);
    lv_obj_align(bottom, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_radius(bottom, 11, 0);
    lv_obj_set_style_bg_color(bottom, lv_color_hex(0x171717), 0);
    lv_obj_set_style_bg_opa(bottom, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(bottom, 0, 0);
    lv_obj_set_style_pad_all(bottom, 0, 0);
    lv_obj_clear_flag(bottom, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *top_lbl_bold = lv_label_create(card);
    lv_label_set_text(top_lbl_bold, "0");
    lv_obj_set_style_text_color(top_lbl_bold, lv_color_hex(0xF9F9F7), 0);
    lv_obj_set_style_text_font(top_lbl_bold, &lv_font_montserrat_48, 0);
    lv_obj_align(top_lbl_bold, LV_ALIGN_CENTER, 1, 0);
    s_digit_lbl_bold[idx] = top_lbl_bold;

    lv_obj_t *top_lbl = lv_label_create(card);
    lv_label_set_text(top_lbl, "0");
    lv_obj_set_style_text_color(top_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(top_lbl, &lv_font_montserrat_48, 0);
    lv_obj_align(top_lbl, LV_ALIGN_CENTER, 0, 0);

    lv_obj_t *shade = lv_obj_create(card);
    lv_obj_set_size(shade, 58, 62);
    lv_obj_align(shade, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_radius(shade, 11, 0);
    lv_obj_set_style_bg_color(shade, lv_color_hex(0x181818), 0);
    lv_obj_set_style_bg_opa(shade, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(shade, 0, 0);
    lv_obj_set_style_pad_all(shade, 0, 0);
    lv_obj_clear_flag(shade, LV_OBJ_FLAG_SCROLLABLE);
    s_digit_bottom_panel[idx] = shade;

    lv_obj_t *bottom_lbl_bold = lv_label_create(shade);
    lv_label_set_text(bottom_lbl_bold, "0");
    lv_obj_set_style_text_color(bottom_lbl_bold, lv_color_hex(0xCFCFCF), 0);
    lv_obj_set_style_text_font(bottom_lbl_bold, &lv_font_montserrat_48, 0);
    lv_obj_align(bottom_lbl_bold, LV_ALIGN_CENTER, 1, -31);
    s_digit_bottom_lbl_bold[idx] = bottom_lbl_bold;

    lv_obj_t *bottom_lbl = lv_label_create(shade);
    lv_label_set_text(bottom_lbl, "0");
    lv_obj_set_style_text_color(bottom_lbl, lv_color_hex(0xD6D6D6), 0);
    lv_obj_set_style_text_font(bottom_lbl, &lv_font_montserrat_48, 0);
    lv_obj_align(bottom_lbl, LV_ALIGN_CENTER, 0, -31);
    s_digit_bottom_lbl[idx] = bottom_lbl;

    lv_obj_t *mid = lv_obj_create(card);
    lv_obj_set_size(mid, 58, 4);
    lv_obj_align(mid, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(mid, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(mid, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(mid, 0, 0);
    lv_obj_clear_flag(mid, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *flip_top = lv_obj_create(card);
    lv_obj_set_size(flip_top, 58, 62);
    lv_obj_align(flip_top, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_radius(flip_top, 11, 0);
    lv_obj_set_style_bg_color(flip_top, lv_color_hex(0x2A2A2A), 0);
    lv_obj_set_style_bg_opa(flip_top, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(flip_top, 0, 0);
    lv_obj_set_style_pad_all(flip_top, 0, 0);
    lv_obj_clear_flag(flip_top, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(flip_top, LV_OBJ_FLAG_HIDDEN);
    s_flip_top_panel[idx] = flip_top;

    lv_obj_t *flip_top_lbl = lv_label_create(flip_top);
    lv_label_set_text(flip_top_lbl, "0");
    lv_obj_set_style_text_color(flip_top_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(flip_top_lbl, &lv_font_montserrat_48, 0);
    lv_obj_align(flip_top_lbl, LV_ALIGN_CENTER, 0, 31);
    s_flip_top_lbl[idx] = flip_top_lbl;

    lv_obj_t *flip_bottom = lv_obj_create(card);
    lv_obj_set_size(flip_bottom, 58, 4);
    lv_obj_align(flip_bottom, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_radius(flip_bottom, 11, 0);
    lv_obj_set_style_bg_color(flip_bottom, lv_color_hex(0x181818), 0);
    lv_obj_set_style_bg_opa(flip_bottom, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(flip_bottom, 0, 0);
    lv_obj_set_style_pad_all(flip_bottom, 0, 0);
    lv_obj_clear_flag(flip_bottom, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(flip_bottom, LV_OBJ_FLAG_HIDDEN);
    s_flip_bottom_panel[idx] = flip_bottom;

    lv_obj_t *flip_bottom_lbl = lv_label_create(flip_bottom);
    lv_label_set_text(flip_bottom_lbl, "0");
    lv_obj_set_style_text_color(flip_bottom_lbl, lv_color_hex(0xD6D6D6), 0);
    lv_obj_set_style_text_font(flip_bottom_lbl, &lv_font_montserrat_48, 0);
    lv_obj_align(flip_bottom_lbl, LV_ALIGN_CENTER, 0, -31);
    s_flip_bottom_lbl[idx] = flip_bottom_lbl;
    return top_lbl;
}

static void log_digit_metrics(lv_obj_t *clock)
{
    if (s_metrics_logged) return;
    s_metrics_logged = true;
    lv_obj_update_layout(clock);
    ESP_LOGI(TAG, "Clock metrics: clock x=%ld y=%ld w=%ld h=%ld",
             (long)lv_obj_get_x(clock), (long)lv_obj_get_y(clock),
             (long)lv_obj_get_width(clock), (long)lv_obj_get_height(clock));
    for (int i = 0; i < 6; i++) {
        if (!s_digit_card[i] || !s_digit_lbl[i]) continue;
        ESP_LOGI(TAG, "Digit%d: card x=%ld y=%ld w=%ld h=%ld label x=%ld y=%ld w=%ld h=%ld",
                 i,
                 (long)lv_obj_get_x(s_digit_card[i]), (long)lv_obj_get_y(s_digit_card[i]),
                 (long)lv_obj_get_width(s_digit_card[i]), (long)lv_obj_get_height(s_digit_card[i]),
                 (long)lv_obj_get_x(s_digit_lbl[i]), (long)lv_obj_get_y(s_digit_lbl[i]),
                 (long)lv_obj_get_width(s_digit_lbl[i]), (long)lv_obj_get_height(s_digit_lbl[i]));
    }
}

static void flip_y_anim_cb(void *obj, int32_t v)
{
    lv_obj_set_style_translate_y((lv_obj_t *)obj, v, 0);
}

static void flip_opa_anim_cb(void *obj, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
}

static void flip_top_height_anim_cb(void *obj, int32_t v)
{
    lv_obj_t *panel = (lv_obj_t *)obj;
    lv_obj_set_height(panel, v);
    lv_obj_align(panel, LV_ALIGN_TOP_MID, 0, 0);
}

static void flip_bottom_height_anim_cb(void *obj, int32_t v)
{
    lv_obj_t *panel = (lv_obj_t *)obj;
    lv_obj_set_height(panel, v);
    lv_obj_align(panel, LV_ALIGN_BOTTOM_MID, 0, 0);
}

static void flip_anim_done_cb(lv_anim_t *a)
{
    if (a && a->var) {
        lv_obj_add_flag((lv_obj_t *)a->var, LV_OBJ_FLAG_HIDDEN);
    }
}

static void animate_digit(int idx, char old_digit, char new_digit)
{
    if (!s_digit_card[idx]) return;
    if (s_digit_bottom_panel[idx]) {
        lv_anim_delete(s_digit_bottom_panel[idx], flip_y_anim_cb);
        lv_anim_delete(s_digit_bottom_panel[idx], flip_opa_anim_cb);
    }
    if (s_flip_top_panel[idx]) {
        lv_anim_delete(s_flip_top_panel[idx], flip_top_height_anim_cb);
        lv_anim_delete(s_flip_top_panel[idx], flip_opa_anim_cb);
    }
    if (s_flip_bottom_panel[idx]) {
        lv_anim_delete(s_flip_bottom_panel[idx], flip_bottom_height_anim_cb);
        lv_anim_delete(s_flip_bottom_panel[idx], flip_opa_anim_cb);
    }
    lv_anim_delete(s_digit_lbl[idx], flip_y_anim_cb);

    if (s_flip_top_panel[idx] && s_flip_top_lbl[idx]) {
        char old_text[2] = {old_digit, '\0'};
        lv_label_set_text(s_flip_top_lbl[idx], old_text);
        lv_obj_set_height(s_flip_top_panel[idx], 62);
        lv_obj_align(s_flip_top_panel[idx], LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_opa(s_flip_top_panel[idx], LV_OPA_COVER, 0);
        lv_obj_clear_flag(s_flip_top_panel[idx], LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_flip_top_panel[idx]);

        lv_anim_t top_h;
        lv_anim_init(&top_h);
        lv_anim_set_var(&top_h, s_flip_top_panel[idx]);
        lv_anim_set_values(&top_h, 62, 4);
        lv_anim_set_time(&top_h, 155);
        lv_anim_set_exec_cb(&top_h, flip_top_height_anim_cb);
        lv_anim_set_path_cb(&top_h, lv_anim_path_ease_in);
        lv_anim_set_ready_cb(&top_h, flip_anim_done_cb);
        lv_anim_start(&top_h);
    }

    lv_anim_t b;
    lv_anim_init(&b);
    lv_anim_set_var(&b, s_digit_bottom_panel[idx] ? s_digit_bottom_panel[idx] : s_digit_card[idx]);
    lv_anim_set_values(&b, LV_OPA_80, LV_OPA_COVER);
    lv_anim_set_time(&b, 240);
    lv_anim_set_exec_cb(&b, flip_opa_anim_cb);
    lv_anim_set_path_cb(&b, lv_anim_path_ease_out);
    lv_anim_start(&b);

    if (s_flip_bottom_panel[idx] && s_flip_bottom_lbl[idx]) {
        char new_text[2] = {new_digit, '\0'};
        lv_label_set_text(s_flip_bottom_lbl[idx], new_text);
        lv_obj_set_height(s_flip_bottom_panel[idx], 4);
        lv_obj_align(s_flip_bottom_panel[idx], LV_ALIGN_BOTTOM_MID, 0, 0);
        lv_obj_set_style_opa(s_flip_bottom_panel[idx], LV_OPA_90, 0);
        lv_obj_clear_flag(s_flip_bottom_panel[idx], LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_flip_bottom_panel[idx]);

        lv_anim_t bottom_h;
        lv_anim_init(&bottom_h);
        lv_anim_set_var(&bottom_h, s_flip_bottom_panel[idx]);
        lv_anim_set_values(&bottom_h, 4, 62);
        lv_anim_set_delay(&bottom_h, 145);
        lv_anim_set_time(&bottom_h, 175);
        lv_anim_set_exec_cb(&bottom_h, flip_bottom_height_anim_cb);
        lv_anim_set_path_cb(&bottom_h, lv_anim_path_ease_out);
        lv_anim_set_ready_cb(&bottom_h, flip_anim_done_cb);
        lv_anim_start(&bottom_h);
    }

    lv_anim_t c;
    lv_anim_init(&c);
    lv_anim_set_var(&c, s_digit_lbl[idx]);
    lv_anim_set_values(&c, -2, 0);
    lv_anim_set_delay(&c, 140);
    lv_anim_set_time(&c, 150);
    lv_anim_set_exec_cb(&c, flip_y_anim_cb);
    lv_anim_set_path_cb(&c, lv_anim_path_ease_out);
    lv_anim_start(&c);
}

static void update_clock(bool animate)
{
    time_t now;
    struct tm ti;
    time(&now);
    localtime_r(&now, &ti);

    char digits[7];
    snprintf(digits, sizeof(digits), "%02d%02d%02d", ti.tm_hour, ti.tm_min, ti.tm_sec);

    for (int i = 0; i < 6; i++) {
        if (!s_digit_lbl[i]) continue;
        const char current = lv_label_get_text(s_digit_lbl[i])[0];
        if (current != digits[i]) {
            char one[2] = {digits[i], '\0'};
            lv_label_set_text(s_digit_lbl[i], one);
            if (s_digit_lbl_bold[i]) lv_label_set_text(s_digit_lbl_bold[i], one);
            if (s_digit_bottom_lbl[i]) lv_label_set_text(s_digit_bottom_lbl[i], one);
            if (s_digit_bottom_lbl_bold[i]) lv_label_set_text(s_digit_bottom_lbl_bold[i], one);
            if (animate) animate_digit(i, current, digits[i]);
        }
    }

    if (s_date_lbl && ti.tm_sec != s_last_sec) {
        char date_buf[64];
        snprintf(date_buf, sizeof(date_buf), "%s  %04d-%02d-%02d",
                 weekday_name(ti.tm_wday), ti.tm_year + 1900, ti.tm_mon + 1, ti.tm_mday);
        lv_label_set_text(s_date_lbl, date_buf);
    }
    if (s_ampm_lbl && ti.tm_sec != s_last_sec) {
        lv_label_set_text_fmt(s_ampm_lbl, "24H  Beijing Time  %02d sec", ti.tm_sec);
    }
    s_last_sec = ti.tm_sec;
}

FlipClockApp::FlipClockApp()
    : ESP_Brookesia_PhoneApp("Flip Clock", &app_icon_flip_clock, true, false, false)
{
}

void FlipClockApp::tick_cb(lv_timer_t *t)
{
    (void)t;
    update_clock(true);
    if (s_tick_sound_enabled && s_tick_task) {
        xTaskNotifyGive(s_tick_task);
    }
}

void FlipClockApp::cleanup_ui(void)
{
    if (s_clock_timer) {
        lv_timer_del(s_clock_timer);
        s_clock_timer = nullptr;
    }
    if (s_touch_timer) {
        lv_timer_del(s_touch_timer);
        s_touch_timer = nullptr;
    }
    stop_tick_task();
    for (int i = 0; i < 6; i++) {
        s_digit_lbl[i] = nullptr;
        s_digit_lbl_bold[i] = nullptr;
        s_digit_bottom_lbl[i] = nullptr;
        s_digit_bottom_lbl_bold[i] = nullptr;
        s_digit_card[i] = nullptr;
        s_digit_bottom_panel[i] = nullptr;
        s_flip_top_panel[i] = nullptr;
        s_flip_top_lbl[i] = nullptr;
        s_flip_bottom_panel[i] = nullptr;
        s_flip_bottom_lbl[i] = nullptr;
    }
    s_date_lbl = nullptr;
    s_ampm_lbl = nullptr;
    s_tick_lbl = nullptr;
    s_last_sec = -1;
    s_metrics_logged = false;
}

void FlipClockApp::build_ui(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    lv_obj_t *clock = lv_obj_create(scr);
    lv_obj_set_size(clock, 420, 124);
    lv_obj_align(clock, LV_ALIGN_CENTER, 0, -10);
    lv_obj_set_style_bg_opa(clock, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(clock, 0, 0);
    lv_obj_set_style_pad_all(clock, 0, 0);
    lv_obj_clear_flag(clock, LV_OBJ_FLAG_SCROLLABLE);

    s_digit_lbl[0] = create_flip_digit(clock, 0, 0);
    s_digit_lbl[1] = create_flip_digit(clock, 62, 1);
    s_digit_lbl[2] = create_flip_digit(clock, 144, 2);
    s_digit_lbl[3] = create_flip_digit(clock, 206, 3);
    s_digit_lbl[4] = create_flip_digit(clock, 288, 4);
    s_digit_lbl[5] = create_flip_digit(clock, 350, 5);

    for (int i = 0; i < 2; i++) {
        lv_obj_t *colon = lv_label_create(clock);
        lv_label_set_text(colon, ":");
        lv_obj_set_style_text_color(colon, lv_color_hex(0xD8D8D8), 0);
        lv_obj_set_style_text_font(colon, &lv_font_montserrat_48, 0);
        lv_obj_set_pos(colon, i == 0 ? 124 : 268, 33);
    }

    s_date_lbl = lv_label_create(scr);
    lv_label_set_text(s_date_lbl, "--");
    lv_obj_set_style_text_color(s_date_lbl, lv_color_hex(0xB8B8B8), 0);
    lv_obj_set_style_text_font(s_date_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align(s_date_lbl, LV_ALIGN_CENTER, 0, 80);

    s_ampm_lbl = lv_label_create(scr);
    lv_label_set_text(s_ampm_lbl, "24H  Beijing Time");
    lv_obj_set_style_text_color(s_ampm_lbl, lv_color_hex(0x6F6F6F), 0);
    lv_obj_set_style_text_font(s_ampm_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align(s_ampm_lbl, LV_ALIGN_CENTER, 0, 106);

    s_tick_lbl = lv_label_create(scr);
    lv_obj_set_style_text_color(s_tick_lbl, lv_color_hex(0x565656), 0);
    lv_obj_set_style_text_font(s_tick_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align(s_tick_lbl, LV_ALIGN_BOTTOM_MID, 0, -42);
    update_tick_label();

    update_clock(false);
    log_digit_metrics(clock);
}

bool FlipClockApp::run(void)
{
    ESP_LOGI(TAG, "run");
    build_ui(lv_scr_act());
    start_tick_task();
    if (!s_touch_base) {
        touch9_init();
    }
    if (!s_touch_timer) {
        s_touch_timer = lv_timer_create(touch_timer_cb, 80, nullptr);
    }
    if (!s_clock_timer) {
        s_clock_timer = lv_timer_create(tick_cb, 1000, nullptr);
    }
    return true;
}

bool FlipClockApp::back(void)
{
    ESP_LOGI(TAG, "back");
    cleanup_ui();
    notifyCoreClosed();
    return true;
}

bool FlipClockApp::pause(void)
{
    ESP_LOGI(TAG, "pause");
    if (s_clock_timer) {
        lv_timer_del(s_clock_timer);
        s_clock_timer = nullptr;
    }
    if (s_touch_timer) {
        lv_timer_del(s_touch_timer);
        s_touch_timer = nullptr;
    }
    stop_tick_task();
    return true;
}

bool FlipClockApp::resume(void)
{
    ESP_LOGI(TAG, "resume");
    if (!s_digit_lbl[0]) {
        build_ui(lv_scr_act());
    }
    start_tick_task();
    if (!s_touch_base) {
        touch9_init();
    }
    if (!s_touch_timer) {
        s_touch_timer = lv_timer_create(touch_timer_cb, 80, nullptr);
    }
    if (!s_clock_timer) {
        s_clock_timer = lv_timer_create(tick_cb, 1000, nullptr);
    }
    update_clock(false);
    return true;
}

bool FlipClockApp::close(void)
{
    ESP_LOGI(TAG, "close");
    cleanup_ui();
    return true;
}
