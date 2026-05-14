#include "analog_clock_app.hpp"
#include "app_icons.hpp"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"

static const char *TAG = "AnalogClock";

static lv_timer_t *s_clock_timer = nullptr;
static lv_obj_t *s_root = nullptr;
static lv_obj_t *s_hour_hand = nullptr;
static lv_obj_t *s_min_hand = nullptr;
static lv_obj_t *s_sec_hand = nullptr;
static lv_obj_t *s_time_lbl = nullptr;
static lv_obj_t *s_date_lbl = nullptr;
static lv_point_precise_t s_hour_pts[2];
static lv_point_precise_t s_min_pts[2];
static lv_point_precise_t s_sec_pts[2];
static lv_point_precise_t s_tick_pts[60][2];

static uint8_t s_analog_clock_icon_map[72 * 72 * 4];

static lv_image_dsc_t make_analog_clock_icon_desc(void)
{
    lv_image_dsc_t dsc = {};
    dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    dsc.header.flags = 0;
    dsc.header.w = 72;
    dsc.header.h = 72;
    dsc.header.stride = 72 * 4;
    dsc.data_size = sizeof(s_analog_clock_icon_map);
    dsc.data = s_analog_clock_icon_map;
    return dsc;
}

const lv_image_dsc_t app_icon_analog_clock = make_analog_clock_icon_desc();

static void put_icon_px(int x, int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    if (x < 0 || x >= 72 || y < 0 || y >= 72) return;
    uint8_t *p = &s_analog_clock_icon_map[(y * 72 + x) * 4];
    p[0] = b;
    p[1] = g;
    p[2] = r;
    p[3] = a;
}

__attribute__((constructor)) static void init_analog_clock_icon(void)
{
    memset(s_analog_clock_icon_map, 0, sizeof(s_analog_clock_icon_map));
    const int cx = 36;
    const int cy = 36;
    for (int y = 0; y < 72; y++) {
        for (int x = 0; x < 72; x++) {
            int dx = x - cx;
            int dy = y - cy;
            int r2 = dx * dx + dy * dy;
            if (r2 <= 32 * 32) put_icon_px(x, y, 116, 23, 35, 255);
            if (r2 <= 27 * 27) put_icon_px(x, y, 244, 226, 190, 255);
            if (r2 <= 4 * 4) put_icon_px(x, y, 164, 30, 40, 255);
        }
    }
    for (int i = 0; i < 12; i++) {
        float a = (float)i * 30.0f * (float)M_PI / 180.0f;
        int x = cx + (int)(sinf(a) * 23.0f);
        int y = cy - (int)(cosf(a) * 23.0f);
        for (int yy = -1; yy <= 1; yy++) {
            for (int xx = -1; xx <= 1; xx++) put_icon_px(x + xx, y + yy, 42, 31, 28, 255);
        }
    }
    for (int i = 0; i < 18; i++) {
        put_icon_px(cx, cy - i, 42, 31, 28, 255);
        put_icon_px(cx + i / 2, cy - i / 2, 190, 26, 36, 255);
    }
}

static lv_obj_t *make_circle(lv_obj_t *parent, int size, uint32_t color, lv_opa_t opa)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_set_size(obj, size, size);
    lv_obj_center(obj);
    lv_obj_set_style_radius(obj, size / 2, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, opa, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_clear_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    return obj;
}

static void set_hand(lv_obj_t *line, lv_point_precise_t pts[2], float angle_deg, int len, int back_len)
{
    if (!line) return;
    const float rad = angle_deg * (float)M_PI / 180.0f;
    const int cx = 233;
    const int cy = 233;
    pts[0].x = cx - sinf(rad) * back_len;
    pts[0].y = cy + cosf(rad) * back_len;
    pts[1].x = cx + sinf(rad) * len;
    pts[1].y = cy - cosf(rad) * len;
    lv_line_set_points(line, pts, 2);
}

static void update_clock(void)
{
    time_t now;
    struct tm ti;
    time(&now);
    localtime_r(&now, &ti);

    float sec_angle = ti.tm_sec * 6.0f;
    float min_angle = (ti.tm_min + ti.tm_sec / 60.0f) * 6.0f;
    float hour_angle = ((ti.tm_hour % 12) + ti.tm_min / 60.0f) * 30.0f;
    set_hand(s_hour_hand, s_hour_pts, hour_angle, 82, 16);
    set_hand(s_min_hand, s_min_pts, min_angle, 122, 20);
    set_hand(s_sec_hand, s_sec_pts, sec_angle, 145, 28);

    if (s_time_lbl) {
        lv_label_set_text_fmt(s_time_lbl, "%02d:%02d:%02d", ti.tm_hour, ti.tm_min, ti.tm_sec);
    }
    if (s_date_lbl) {
        lv_label_set_text_fmt(s_date_lbl, "%04d-%02d-%02d", ti.tm_year + 1900, ti.tm_mon + 1, ti.tm_mday);
    }
}

void AnalogClockApp::tick_cb(lv_timer_t *t)
{
    (void)t;
    update_clock();
}

AnalogClockApp::AnalogClockApp()
    : ESP_Brookesia_PhoneApp("Analog Clock", &app_icon_analog_clock, true, false, false)
{
}

void AnalogClockApp::cleanup_ui(void)
{
    if (s_clock_timer) {
        lv_timer_del(s_clock_timer);
        s_clock_timer = nullptr;
    }
    if (s_root) {
        lv_obj_delete(s_root);
        s_root = nullptr;
    }
    s_hour_hand = nullptr;
    s_min_hand = nullptr;
    s_sec_hand = nullptr;
    s_time_lbl = nullptr;
    s_date_lbl = nullptr;
}

void AnalogClockApp::build_ui(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x2B1115), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    s_root = lv_obj_create(scr);
    lv_obj_set_size(s_root, 466, 466);
    lv_obj_center(s_root);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_root, 0, 0);
    lv_obj_set_style_pad_all(s_root, 0, 0);
    lv_obj_clear_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);

    make_circle(s_root, 418, 0x7A1E2A, LV_OPA_COVER);
    lv_obj_t *face = make_circle(s_root, 382, 0xF0DDBB, LV_OPA_COVER);
    lv_obj_set_style_border_width(face, 2, 0);
    lv_obj_set_style_border_color(face, lv_color_hex(0x6B2B2F), 0);

    for (int i = 0; i < 60; i++) {
        float angle = i * 6.0f * (float)M_PI / 180.0f;
        int outer = 174;
        int inner = (i % 5 == 0) ? 154 : 164;
        s_tick_pts[i][0].x = 233 + sinf(angle) * inner;
        s_tick_pts[i][0].y = 233 - cosf(angle) * inner;
        s_tick_pts[i][1].x = 233 + sinf(angle) * outer;
        s_tick_pts[i][1].y = 233 - cosf(angle) * outer;
        lv_obj_t *tick = lv_line_create(s_root);
        lv_line_set_points(tick, s_tick_pts[i], 2);
        lv_obj_set_style_line_color(tick, lv_color_hex(i % 5 == 0 ? 0x32231D : 0xA47955), 0);
        lv_obj_set_style_line_width(tick, i % 5 == 0 ? 4 : 2, 0);
        lv_obj_set_style_line_rounded(tick, true, 0);
    }

    const char *nums[] = {"12", "3", "6", "9"};
    const int xs[] = {0, 139, 0, -139};
    const int ys[] = {-132, 0, 132, 0};
    for (int i = 0; i < 4; i++) {
        lv_obj_t *lbl = lv_label_create(s_root);
        lv_label_set_text(lbl, nums[i]);
        lv_obj_set_style_text_color(lbl, lv_color_hex(0x2F211C), 0);
        lv_obj_set_style_text_font(lbl, &lv_font_montserrat_24, 0);
        lv_obj_align(lbl, LV_ALIGN_CENTER, xs[i], ys[i]);
    }

    s_hour_hand = lv_line_create(s_root);
    s_min_hand = lv_line_create(s_root);
    s_sec_hand = lv_line_create(s_root);
    lv_obj_set_style_line_color(s_hour_hand, lv_color_hex(0x2F211C), 0);
    lv_obj_set_style_line_width(s_hour_hand, 9, 0);
    lv_obj_set_style_line_rounded(s_hour_hand, true, 0);
    lv_obj_set_style_line_color(s_min_hand, lv_color_hex(0x3B2922), 0);
    lv_obj_set_style_line_width(s_min_hand, 6, 0);
    lv_obj_set_style_line_rounded(s_min_hand, true, 0);
    lv_obj_set_style_line_color(s_sec_hand, lv_color_hex(0xB01828), 0);
    lv_obj_set_style_line_width(s_sec_hand, 3, 0);
    lv_obj_set_style_line_rounded(s_sec_hand, true, 0);

    make_circle(s_root, 24, 0xB01828, LV_OPA_COVER);
    make_circle(s_root, 10, 0xF8E7C7, LV_OPA_COVER);

    s_time_lbl = lv_label_create(s_root);
    lv_obj_set_style_text_color(s_time_lbl, lv_color_hex(0x7A3830), 0);
    lv_obj_set_style_text_font(s_time_lbl, &lv_font_montserrat_18, 0);
    lv_obj_align(s_time_lbl, LV_ALIGN_CENTER, 0, 76);

    s_date_lbl = lv_label_create(s_root);
    lv_obj_set_style_text_color(s_date_lbl, lv_color_hex(0x8E6B52), 0);
    lv_obj_set_style_text_font(s_date_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align(s_date_lbl, LV_ALIGN_CENTER, 0, 102);

    update_clock();
}

bool AnalogClockApp::run(void)
{
    ESP_LOGI(TAG, "run");
    build_ui(lv_scr_act());
    if (!s_clock_timer) {
        s_clock_timer = lv_timer_create(tick_cb, 1000, nullptr);
    }
    return true;
}

bool AnalogClockApp::back(void)
{
    ESP_LOGI(TAG, "back");
    cleanup_ui();
    notifyCoreClosed();
    return true;
}

bool AnalogClockApp::pause(void)
{
    ESP_LOGI(TAG, "pause");
    cleanup_ui();
    return true;
}

bool AnalogClockApp::resume(void)
{
    ESP_LOGI(TAG, "resume");
    if (!s_hour_hand) {
        build_ui(lv_scr_act());
    }
    if (!s_clock_timer) {
        s_clock_timer = lv_timer_create(tick_cb, 1000, nullptr);
    }
    update_clock();
    return true;
}

bool AnalogClockApp::close(void)
{
    ESP_LOGI(TAG, "close");
    cleanup_ui();
    return true;
}
