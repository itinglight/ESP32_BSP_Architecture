#include "touch_gpio9_app.hpp"
#include "app_icons.hpp"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_err.h"
#include "esp_log.h"
#include "driver/touch_pad.h"

#define SAFE_X 68
#define SAFE_Y 68
#define SAFE_W 330
#define SAFE_H 330

#define TOUCH_GPIO9_CHANNEL       TOUCH_PAD_NUM9
#define TOUCH_DEFAULT_THRESHOLD   10
#define TOUCH_DEFAULT_MARGIN      3
#define TOUCH_DEFAULT_CAP_LEVEL   4
#define TOUCH_UI_PERIOD_MS        120

static const char *TAG = "TouchGPIO9";

static lv_timer_t *s_ui_timer = nullptr;
static lv_obj_t *s_value_lbl = nullptr;
static lv_obj_t *s_state_lbl = nullptr;
static lv_obj_t *s_init_lbl = nullptr;
static lv_obj_t *s_delta_lbl = nullptr;
static lv_obj_t *s_thresh_lbl = nullptr;
static lv_obj_t *s_margin_lbl = nullptr;
static lv_obj_t *s_cap_lbl = nullptr;
static lv_obj_t *s_thresh_slider = nullptr;
static lv_obj_t *s_margin_slider = nullptr;
static lv_obj_t *s_cap_slider = nullptr;
static lv_obj_t *s_bar = nullptr;

static bool s_touch_ready = false;
static uint32_t s_init_value = 0;
static uint32_t s_last_raw = 0;
static int s_threshold_pct = TOUCH_DEFAULT_THRESHOLD;
static int s_margin_pct = TOUCH_DEFAULT_MARGIN;
static int s_cap_level = TOUCH_DEFAULT_CAP_LEVEL;

static uint8_t s_touch_icon_map[72 * 72 * 4];

static const float s_cap_pf[] = {
    5.0f, 6.4f, 7.8f, 9.2f, 10.6f, 12.0f, 13.4f, 14.8f
};

static lv_image_dsc_t make_touch_icon_desc(void)
{
    lv_image_dsc_t dsc = {};
    dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    dsc.header.flags = 0;
    dsc.header.w = 72;
    dsc.header.h = 72;
    dsc.header.stride = 72 * 4;
    dsc.data_size = sizeof(s_touch_icon_map);
    dsc.data = s_touch_icon_map;
    return dsc;
}

const lv_image_dsc_t app_icon_touch_gpio9 = make_touch_icon_desc();

static void icon_px(int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    if (x < 0 || x >= 72 || y < 0 || y >= 72) return;
    uint8_t *p = &s_touch_icon_map[(y * 72 + x) * 4];
    p[0] = b;
    p[1] = g;
    p[2] = r;
    p[3] = a;
}

static bool icon_circle(int x, int y, int cx, int cy, int r)
{
    int dx = x - cx;
    int dy = y - cy;
    return dx * dx + dy * dy <= r * r;
}

__attribute__((constructor)) static void init_touch_icon(void)
{
    memset(s_touch_icon_map, 0, sizeof(s_touch_icon_map));
    for (int y = 0; y < 72; y++) {
        for (int x = 0; x < 72; x++) {
            if (icon_circle(x, y, 36, 36, 32)) {
                uint8_t shade = (uint8_t)(24 + y / 2);
                icon_px(x, y, shade, shade + 8, shade + 18, 255);
            }
        }
    }
    for (int y = 19; y < 54; y++) {
        for (int x = 28; x < 44; x++) {
            if (icon_circle(x, y, 36, 19, 8) || (x >= 28 && x <= 43 && y >= 19)) {
                icon_px(x, y, 232, 238, 246, 255);
            }
        }
    }
    for (int i = 0; i < 3; i++) {
        int r = 17 + i * 7;
        for (int y = 0; y < 72; y++) {
            for (int x = 0; x < 72; x++) {
                int dx = x - 36;
                int dy = y - 30;
                int d2 = dx * dx + dy * dy;
                if (d2 >= r * r - r && d2 <= r * r + r && y < 36) {
                    icon_px(x, y, 72, 187, 255, (uint8_t)(190 - i * 45));
                }
            }
        }
    }
}

static uint32_t threshold_counts(void)
{
    return s_init_value * (uint32_t)s_threshold_pct / 100u;
}

static uint32_t margin_counts(void)
{
    return s_init_value * (uint32_t)s_margin_pct / 100u;
}

static uint32_t abs_delta(uint32_t a, uint32_t b)
{
    return a > b ? a - b : b - a;
}

static const char *touch_state_name(uint32_t delta)
{
    uint32_t thresh = threshold_counts();
    uint32_t margin = margin_counts();
    if (delta >= thresh + margin) return "TRIGGER";
    if (delta + margin >= thresh) return "NEAR";
    return "IDLE";
}

void TouchGpio9App::apply_denoise_cap(void)
{
    if (s_cap_level < 0) s_cap_level = 0;
    if (s_cap_level > 7) s_cap_level = 7;

    touch_pad_denoise_t denoise = {
        .grade = TOUCH_PAD_DENOISE_BIT4,
        .cap_level = (touch_pad_denoise_cap_t)s_cap_level,
    };
    esp_err_t err = touch_pad_denoise_set_config(&denoise);
    if (err == ESP_OK) {
        touch_pad_denoise_enable();
        ESP_LOGI(TAG, "Denoise cap set: L%d %.1fpf", s_cap_level, s_cap_pf[s_cap_level]);
    } else {
        ESP_LOGW(TAG, "Denoise cap set failed: %s", esp_err_to_name(err));
    }
}

bool TouchGpio9App::init_touch(void)
{
    esp_err_t err = touch_pad_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "touch_pad_init failed: %s", esp_err_to_name(err));
        s_touch_ready = false;
        return false;
    }

    err = touch_pad_config(TOUCH_GPIO9_CHANNEL);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "touch_pad_config GPIO9 failed: %s", esp_err_to_name(err));
        s_touch_ready = false;
        return false;
    }

    apply_denoise_cap();
    touch_pad_set_fsm_mode(TOUCH_FSM_MODE_TIMER);
    touch_pad_fsm_start();
    vTaskDelay(pdMS_TO_TICKS(140));
    s_touch_ready = true;
    calibrate();
    return s_init_value > 0;
}

void TouchGpio9App::calibrate(void)
{
    if (!s_touch_ready) return;

    uint64_t sum = 0;
    int count = 0;
    uint32_t benchmark = 0;

    for (int i = 0; i < 14; i++) {
        uint32_t raw = 0;
        esp_err_t err = touch_pad_read_raw_data(TOUCH_GPIO9_CHANNEL, &raw);
        if (err == ESP_OK && raw > 0) {
            sum += raw;
            count++;
        }
        if (benchmark == 0) {
            touch_pad_read_benchmark(TOUCH_GPIO9_CHANNEL, &benchmark);
        }
        vTaskDelay(pdMS_TO_TICKS(18));
    }

    if (count > 0) {
        s_init_value = (uint32_t)(sum / (uint32_t)count);
    } else {
        s_init_value = benchmark;
    }
    s_last_raw = s_init_value;

    uint32_t thresh = threshold_counts();
    touch_pad_set_thresh(TOUCH_GPIO9_CHANNEL, thresh);
    ESP_LOGI(TAG, "GPIO9 init=%lu benchmark=%lu threshold=%lu margin=%lu cap=L%d %.1fpf",
             (unsigned long)s_init_value,
             (unsigned long)benchmark,
             (unsigned long)thresh,
             (unsigned long)margin_counts(),
             s_cap_level,
             s_cap_pf[s_cap_level]);
}

static void style_label(lv_obj_t *label, uint32_t color, const lv_font_t *font)
{
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_style_text_font(label, font, 0);
}

static lv_obj_t *make_metric(lv_obj_t *parent, const char *name, int x, int y)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, name);
    style_label(label, 0x8F98A3, &lv_font_montserrat_14);
    lv_obj_set_pos(label, x, y);

    lv_obj_t *value = lv_label_create(parent);
    lv_label_set_text(value, "--");
    style_label(value, 0xF4F7FB, &lv_font_montserrat_18);
    lv_obj_set_pos(value, x, y + 17);
    return value;
}

static lv_obj_t *make_slider_row(lv_obj_t *parent, const char *name, int y,
                                 int min, int max, int value,
                                 lv_event_cb_t cb)
{
    lv_obj_t *name_lbl = lv_label_create(parent);
    lv_label_set_text(name_lbl, name);
    style_label(name_lbl, 0xCED5DE, &lv_font_montserrat_14);
    lv_obj_set_pos(name_lbl, 0, y);

    lv_obj_t *slider = lv_slider_create(parent);
    lv_obj_set_size(slider, 210, 6);
    lv_obj_set_pos(slider, 84, y + 6);
    lv_slider_set_range(slider, min, max);
    lv_slider_set_value(slider, value, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x26313D), LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x47B7FF), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0xEAF6FF), LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 7, LV_PART_KNOB);
    lv_obj_set_style_radius(slider, 3, LV_PART_MAIN);
    lv_obj_set_style_radius(slider, 3, LV_PART_INDICATOR);
    lv_obj_add_event_cb(slider, cb, LV_EVENT_VALUE_CHANGED, nullptr);
    return slider;
}

void TouchGpio9App::build_ui(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x070B10), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    lv_obj_t *root = lv_obj_create(scr);
    lv_obj_set_size(root, SAFE_W, SAFE_H);
    lv_obj_set_pos(root, SAFE_X, SAFE_Y);
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_set_style_pad_all(root, 0, 0);
    lv_obj_clear_flag(root, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(root);
    lv_label_set_text(title, "GPIO9 Touch");
    style_label(title, 0xFFFFFF, &lv_font_montserrat_24);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 0);

    s_state_lbl = lv_label_create(root);
    lv_label_set_text(s_state_lbl, "INIT");
    style_label(s_state_lbl, 0x47B7FF, &lv_font_montserrat_18);
    lv_obj_align(s_state_lbl, LV_ALIGN_TOP_MID, 0, 30);

    s_value_lbl = lv_label_create(root);
    lv_label_set_text(s_value_lbl, "--");
    style_label(s_value_lbl, 0xF8FBFF, &lv_font_montserrat_48);
    lv_obj_align(s_value_lbl, LV_ALIGN_TOP_MID, 0, 54);

    s_bar = lv_bar_create(root);
    lv_obj_set_size(s_bar, 246, 10);
    lv_obj_align(s_bar, LV_ALIGN_TOP_MID, 0, 112);
    lv_bar_set_range(s_bar, 0, 100);
    lv_bar_set_value(s_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_radius(s_bar, 5, LV_PART_MAIN);
    lv_obj_set_style_radius(s_bar, 5, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(0x222A33), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(0x47B7FF), LV_PART_INDICATOR);

    s_init_lbl = make_metric(root, "Init", 18, 134);
    s_delta_lbl = make_metric(root, "Delta", 126, 134);
    s_thresh_lbl = make_metric(root, "Threshold", 226, 134);

    s_thresh_slider = make_slider_row(root, "Threshold", 202, 1, 40,
                                      s_threshold_pct, on_threshold_changed);
    s_margin_slider = make_slider_row(root, "Error", 238, 0, 15,
                                      s_margin_pct, on_margin_changed);
    s_cap_slider = make_slider_row(root, "Cap", 274, 0, 7,
                                   s_cap_level, on_cap_changed);

    s_margin_lbl = lv_label_create(root);
    lv_label_set_text(s_margin_lbl, "--");
    style_label(s_margin_lbl, 0x8F98A3, &lv_font_montserrat_14);
    lv_obj_set_pos(s_margin_lbl, 18, 179);

    s_cap_lbl = lv_label_create(root);
    lv_label_set_text(s_cap_lbl, "--");
    style_label(s_cap_lbl, 0x8F98A3, &lv_font_montserrat_14);
    lv_obj_set_pos(s_cap_lbl, 126, 179);

    lv_obj_t *btn = lv_btn_create(root);
    lv_obj_set_size(btn, 42, 32);
    lv_obj_align(btn, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_radius(btn, 16, 0);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0xEAF6FF), 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    lv_obj_add_event_cb(btn, on_recalibrate, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *btn_lbl = lv_label_create(btn);
    lv_label_set_text(btn_lbl, LV_SYMBOL_REFRESH);
    style_label(btn_lbl, 0x07111A, &lv_font_montserrat_18);
    lv_obj_center(btn_lbl);
}

void TouchGpio9App::update_ui(lv_timer_t *timer)
{
    (void)timer;
    if (!s_touch_ready || !s_init_value) {
        if (s_state_lbl) lv_label_set_text(s_state_lbl, "NO TOUCH DATA");
        return;
    }

    uint32_t raw = 0;
    if (touch_pad_read_raw_data(TOUCH_GPIO9_CHANNEL, &raw) != ESP_OK || raw == 0) {
        raw = s_last_raw;
    }
    s_last_raw = raw;

    uint32_t delta = abs_delta(raw, s_init_value);
    uint32_t thresh = threshold_counts();
    uint32_t margin = margin_counts();
    int pct = thresh > 0 ? (int)(delta * 100u / thresh) : 0;
    if (pct > 100) pct = 100;

    const char *state = touch_state_name(delta);
    uint32_t state_color = strcmp(state, "TRIGGER") == 0 ? 0x5CFF9B :
                           strcmp(state, "NEAR") == 0 ? 0xFFD166 : 0x47B7FF;

    lv_label_set_text_fmt(s_value_lbl, "%lu", (unsigned long)raw);
    lv_label_set_text(s_state_lbl, state);
    lv_obj_set_style_text_color(s_state_lbl, lv_color_hex(state_color), 0);
    lv_label_set_text_fmt(s_init_lbl, "%lu", (unsigned long)s_init_value);
    lv_label_set_text_fmt(s_delta_lbl, "%lu", (unsigned long)delta);
    lv_label_set_text_fmt(s_thresh_lbl, "%lu", (unsigned long)thresh);
    lv_label_set_text_fmt(s_margin_lbl, "Error +/- %d%% (%lu counts)",
                          s_margin_pct, (unsigned long)margin);
    lv_label_set_text_fmt(s_cap_lbl, "Default L4 10.6pf | Now L%d %.1fpf",
                          s_cap_level, s_cap_pf[s_cap_level]);
    lv_bar_set_value(s_bar, pct, LV_ANIM_ON);
}

void TouchGpio9App::on_threshold_changed(lv_event_t *e)
{
    s_threshold_pct = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
    if (s_touch_ready && s_init_value) {
        touch_pad_set_thresh(TOUCH_GPIO9_CHANNEL, threshold_counts());
    }
    update_ui(nullptr);
}

void TouchGpio9App::on_margin_changed(lv_event_t *e)
{
    s_margin_pct = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
    update_ui(nullptr);
}

void TouchGpio9App::on_cap_changed(lv_event_t *e)
{
    s_cap_level = lv_slider_get_value((lv_obj_t *)lv_event_get_target(e));
    apply_denoise_cap();
    calibrate();
    update_ui(nullptr);
}

void TouchGpio9App::on_recalibrate(lv_event_t *e)
{
    (void)e;
    calibrate();
    update_ui(nullptr);
}

void TouchGpio9App::cleanup_ui(void)
{
    if (s_ui_timer) {
        lv_timer_del(s_ui_timer);
        s_ui_timer = nullptr;
    }
    s_value_lbl = nullptr;
    s_state_lbl = nullptr;
    s_init_lbl = nullptr;
    s_delta_lbl = nullptr;
    s_thresh_lbl = nullptr;
    s_margin_lbl = nullptr;
    s_cap_lbl = nullptr;
    s_thresh_slider = nullptr;
    s_margin_slider = nullptr;
    s_cap_slider = nullptr;
    s_bar = nullptr;
}

TouchGpio9App::TouchGpio9App()
    : ESP_Brookesia_PhoneApp("Touch GPIO9", &app_icon_touch_gpio9, true, false, false)
{
}

bool TouchGpio9App::run(void)
{
    ESP_LOGI(TAG, "run");
    build_ui(lv_scr_act());
    init_touch();
    update_ui(nullptr);
    s_ui_timer = lv_timer_create(update_ui, TOUCH_UI_PERIOD_MS, nullptr);
    return true;
}

bool TouchGpio9App::pause(void)
{
    if (s_ui_timer) {
        lv_timer_del(s_ui_timer);
        s_ui_timer = nullptr;
    }
    return true;
}

bool TouchGpio9App::resume(void)
{
    if (!s_value_lbl) {
        build_ui(lv_scr_act());
    }
    init_touch();
    update_ui(nullptr);
    if (!s_ui_timer) {
        s_ui_timer = lv_timer_create(update_ui, TOUCH_UI_PERIOD_MS, nullptr);
    }
    return true;
}

bool TouchGpio9App::close(void)
{
    cleanup_ui();
    return true;
}

bool TouchGpio9App::back(void)
{
    cleanup_ui();
    notifyCoreClosed();
    return true;
}
