/*
 * LED Color APP — WS2812B on GPIO48, iOS-style UI
 * Color wheel: lv_canvas (RGB565, 220×220), drawn in PSRAM
 * RMT TX: ESP-IDF 5.x rmt_new_tx_channel + rmt_new_bytes_encoder
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "esp_heap_caps.h"
#include "lvgl.h"
#include "esp_brookesia.hpp"
#include "driver/rmt_tx.h"
#include "led_color_app.hpp"
#include "app_icons.hpp"

// ─── Hardware ────────────────────────────────────────────────────────────────
#define WS2812_GPIO     48
// 广西桂光半导体 RGB LED 时序 @ 10 MHz (1 tick = 100 ns)
// T0H=300±50ns  T0L=900±50ns  T1H=900±50ns  T1L=300±50ns  Trst>200μs
// 颜色顺序：RGB（高位在前），见数据手册第7节
#define WS2812_RES_HZ   10000000u
#define WS2812_MAX_LEDS 60
#define WS2812_BYTES_PER_LED 3
#define WS2812_DIAG_PATTERN 0
#define T0H 4   // 400 ns
#define T0L 8   // 800 ns
#define T1H 8   // 800 ns
#define T1L 4   // 400 ns
// Reset > 200 μs，取 250 μs
#define WS2812_RESET_US 250

// ─── Canvas constants ────────────────────────────────────────────────────────
#define WHEEL_SIZE    220
#define OUTER_R       106.0f
#define INNER_R        60.0f   // ring width = 46 px, comfortable to touch
#define KNOB_R          9      // radius of the selector knob on the ring

// ─── Module state ────────────────────────────────────────────────────────────
static rmt_channel_handle_t  s_rmt_chan   = NULL;
static rmt_encoder_handle_t  s_encoder    = NULL;

static uint16_t  s_hue        = 0;      // 0–359
static uint8_t   s_brightness = 180;    // 0–255
static uint16_t  s_led_count  = 1;      // 1–WS2812_MAX_LEDS
static uint16_t  s_last_tx_led_count = 1;
static bool      s_power      = true;

static lv_obj_t *s_canvas    = NULL;
static lv_obj_t *s_knob      = NULL;   // small dot on ring tracking hue
static lv_obj_t *s_preview   = NULL;   // center color circle
static lv_obj_t *s_hex_lbl   = NULL;
static lv_obj_t *s_br_slider = NULL;
static lv_obj_t *s_pow_btn   = NULL;
static lv_obj_t *s_count_lbl = NULL;

// Canvas pixel buffer in PSRAM (220×220 × 2 bytes = 96 800 bytes)
static uint16_t *s_canvas_buf = NULL;

// ─── RMT / WS2812 ────────────────────────────────────────────────────────────
void LedColorApp::ws2812_init(void)
{
    if (s_rmt_chan) return;

    rmt_tx_channel_config_t ch = {};
    ch.gpio_num          = (gpio_num_t)WS2812_GPIO;
    ch.clk_src           = RMT_CLK_SRC_DEFAULT;
    ch.resolution_hz     = WS2812_RES_HZ;
    ch.mem_block_symbols = 192;
    ch.trans_queue_depth = 4;
    ch.flags.with_dma    = 1;
    ch.flags.init_level  = 0;

    esp_err_t ret = rmt_new_tx_channel(&ch, &s_rmt_chan);
    if (ret != ESP_OK && ch.flags.with_dma) {
        printf("[LED] RMT DMA channel failed: %s, retry without DMA\n", esp_err_to_name(ret));
        ch.flags.with_dma = 0;
        ret = rmt_new_tx_channel(&ch, &s_rmt_chan);
    }
    if (ret != ESP_OK) {
        printf("[LED] rmt_new_tx_channel failed: %s\n", esp_err_to_name(ret));
        s_rmt_chan = NULL; return;
    }

    rmt_bytes_encoder_config_t enc = {};
    enc.bit0.level0 = 1; enc.bit0.duration0 = T0H;
    enc.bit0.level1 = 0; enc.bit0.duration1 = T0L;
    enc.bit1.level0 = 1; enc.bit1.duration0 = T1H;
    enc.bit1.level1 = 0; enc.bit1.duration1 = T1L;
    enc.flags.msb_first = 1;

    if (rmt_new_bytes_encoder(&enc, &s_encoder) != ESP_OK) {
        printf("[LED] rmt_new_bytes_encoder failed\n");
        rmt_del_channel(s_rmt_chan); s_rmt_chan = NULL; return;
    }
    rmt_enable(s_rmt_chan);
    printf("[LED] WS2812 ready on GPIO%d\n", WS2812_GPIO);
}

// Static buffer: DMA must read from a persistent address, not a stack local.
// 3-byte RGB strips use G/R/B; 4-byte RGBW/SK6812 strips use G/R/B/W.
static uint8_t s_rgb[WS2812_MAX_LEDS * WS2812_BYTES_PER_LED];

void LedColorApp::ws2812_set_color(uint8_t r, uint8_t g, uint8_t b)
{
    if (!s_rmt_chan || !s_encoder) {
        printf("[LED] ws2812_set_color skipped: RMT not ready (chan=%p enc=%p)\n",
               (void*)s_rmt_chan, (void*)s_encoder);
        return;
    }

    // 等待上一次传输完成，防止队列溢出导致本次调用被静默丢弃
    rmt_tx_wait_all_done(s_rmt_chan, 30);

    uint16_t led_count = s_led_count;
    if (led_count < 1) led_count = 1;
    if (led_count > WS2812_MAX_LEDS) led_count = WS2812_MAX_LEDS;

    uint16_t tx_led_count = led_count;
    if (s_last_tx_led_count > tx_led_count) tx_led_count = s_last_tx_led_count;
    if (tx_led_count > WS2812_MAX_LEDS) tx_led_count = WS2812_MAX_LEDS;

    // 实测字节顺序: GBR（红→绿、蓝→红 反推得出）
    for (uint16_t i = 0; i < tx_led_count; i++) {
        const uint16_t base = i * WS2812_BYTES_PER_LED;
        if (i < led_count) {
#if WS2812_DIAG_PATTERN
            uint8_t dr = 0, dg = 0, db = 0;
            switch (i % 3) {
            case 0: dr = s_brightness; break;
            case 1: dg = s_brightness; break;
            default: db = s_brightness; break;
            }
            s_rgb[base + 0] = dg;
            s_rgb[base + 1] = dr;
            s_rgb[base + 2] = db;
#else
            s_rgb[base + 0] = g;
            s_rgb[base + 1] = r;
            s_rgb[base + 2] = b;
#endif
#if WS2812_BYTES_PER_LED == 4
            s_rgb[base + 3] = 0;
#endif
        } else {
            for (uint8_t j = 0; j < WS2812_BYTES_PER_LED; j++) {
                s_rgb[base + j] = 0;
            }
        }
    }

    const size_t tx_len = tx_led_count * WS2812_BYTES_PER_LED;
    printf("[LED] GPIO%d → count=%u tx_leds=%u bytes_per_led=%u tx_bytes=%u R=%3d G=%3d B=%3d  (hex #%02X%02X%02X)\n",
           WS2812_GPIO, (unsigned)led_count, (unsigned)tx_led_count,
           (unsigned)WS2812_BYTES_PER_LED, (unsigned)tx_len, r, g, b, r, g, b);

    rmt_transmit_config_t tx = {};
    tx.flags.eot_level = 0;
    esp_err_t err = rmt_transmit(s_rmt_chan, s_encoder, s_rgb, tx_len, &tx);
    if (err != ESP_OK) {
        printf("[LED] rmt_transmit failed: %s\n", esp_err_to_name(err));
        return;
    }

    // 等待本次传输完成后再发复位脉冲
    rmt_tx_wait_all_done(s_rmt_chan, 30);

    // WS2812B-V5 requires >280 μs reset pulse
    esp_rom_delay_us(WS2812_RESET_US);

    s_last_tx_led_count = led_count;
}

void LedColorApp::ws2812_off(void)
{
    ws2812_set_color(0, 0, 0);
}

// ─── Color math ──────────────────────────────────────────────────────────────
static void hsv_to_rgb(uint16_t h, uint8_t s, uint8_t v,
                        uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (s == 0) { *r = *g = *b = v; return; }
    uint32_t hi = (h / 60) % 6;
    uint32_t f  = (h % 60) * 255 / 60;
    uint8_t  p  = (uint8_t)(v * (255u - s) / 255u);
    uint8_t  q  = (uint8_t)(v * (255u - f * s / 255u) / 255u);
    uint8_t  t  = (uint8_t)(v * (255u - (255u - f) * s / 255u) / 255u);
    switch (hi) {
    case 0: *r=v; *g=t; *b=p; break;
    case 1: *r=q; *g=v; *b=p; break;
    case 2: *r=p; *g=v; *b=t; break;
    case 3: *r=p; *g=q; *b=v; break;
    case 4: *r=t; *g=p; *b=v; break;
    default:*r=v; *g=p; *b=q; break;
    }
}

static inline uint16_t rgb_to_rgb565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

// ─── Draw color wheel to canvas buffer ───────────────────────────────────────
static void draw_wheel(uint16_t *buf, uint8_t brightness)
{
    const float cx = WHEEL_SIZE / 2.0f;
    const float cy = WHEEL_SIZE / 2.0f;

    for (int y = 0; y < WHEEL_SIZE; y++) {
        for (int x = 0; x < WHEEL_SIZE; x++) {
            float dx = x - cx, dy = y - cy;
            float r  = sqrtf(dx * dx + dy * dy);

            if (r > OUTER_R || r < INNER_R) {
                buf[y * WHEEL_SIZE + x] = 0x0000; // black background
                continue;
            }

            float angle_rad = atan2f(dy, dx);
            float hue_f = fmodf(angle_rad * 180.0f / (float)M_PI + 360.0f, 360.0f);
            uint16_t hue = (uint16_t)hue_f;

            // slight brightness fade toward inner edge for depth
            float t = (r - INNER_R) / (OUTER_R - INNER_R);  // 0=inner, 1=outer
            uint8_t val = (uint8_t)(brightness * (0.78f + 0.22f * t));
            uint8_t sat = 255;

            uint8_t rr, gg, bb;
            hsv_to_rgb(hue, sat, val, &rr, &gg, &bb);

            // anti-alias outer edge
            if (r > OUTER_R - 1.5f) {
                float alpha = OUTER_R - r;  // 0..1.5
                if (alpha < 0.0f) alpha = 0.0f;
                if (alpha > 1.0f) alpha = 1.0f;
                rr = (uint8_t)(rr * alpha);
                gg = (uint8_t)(gg * alpha);
                bb = (uint8_t)(bb * alpha);
            }
            buf[y * WHEEL_SIZE + x] = rgb_to_rgb565(rr, gg, bb);
        }
    }
}

// ─── Update knob position from current hue ───────────────────────────────────
static void update_knob_pos(void)
{
    if (!s_knob) return;
    float rad = (float)s_hue * (float)M_PI / 180.0f;
    float ring_mid = (OUTER_R + INNER_R) / 2.0f;
    int kx = (int)(WHEEL_SIZE / 2 + ring_mid * cosf(rad));
    int ky = (int)(WHEEL_SIZE / 2 + ring_mid * sinf(rad));
    // knob is positioned relative to canvas
    lv_obj_set_pos(s_knob, kx - KNOB_R, ky - KNOB_R);
}

static void update_count_label(void)
{
    if (!s_count_lbl) return;

    char buf[12];
    snprintf(buf, sizeof(buf), "%02u", (unsigned)s_led_count);
    lv_label_set_text(s_count_lbl, buf);
}

// ─── Apply color to preview + LED ────────────────────────────────────────────
void LedColorApp::apply_color(void)
{
    if (!s_power) {
        if (s_preview) {
            lv_obj_set_style_bg_color(s_preview, lv_color_hex(0x1C1C1E), 0);
            lv_obj_set_style_shadow_color(s_preview, lv_color_hex(0x1C1C1E), 0);
        }
        if (s_hex_lbl) lv_label_set_text(s_hex_lbl, "OFF");
        ws2812_off();
        return;
    }

    uint8_t r, g, b;
    hsv_to_rgb(s_hue, 255, s_brightness, &r, &g, &b);
    uint32_t hex = ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;

    if (s_preview) {
        lv_obj_set_style_bg_color(s_preview, lv_color_hex(hex), 0);
        lv_obj_set_style_shadow_color(s_preview, lv_color_hex(hex), 0);
    }
    if (s_hex_lbl) {
        char buf[12];
        snprintf(buf, sizeof(buf), "#%02X%02X%02X", r, g, b);
        lv_label_set_text(s_hex_lbl, buf);
    }
    ws2812_set_color(r, g, b);
}

// ─── Canvas touch handler ────────────────────────────────────────────────────
void LedColorApp::on_colorwheel_changed(lv_event_t *e)
{
    lv_obj_t *canvas = (lv_obj_t *)lv_event_get_target(e);
    // lv_event_get_indev(e) 在 LVGL v9 中比 lv_indev_active() 更可靠
    lv_indev_t *indev = lv_event_get_indev(e);
    if (!indev) return;

    lv_point_t pt;
    lv_indev_get_point(indev, &pt);

    // Convert screen coords to canvas-local coords
    lv_area_t canvas_area;
    lv_obj_get_coords(canvas, &canvas_area);
    float lx = pt.x - canvas_area.x1;
    float ly = pt.y - canvas_area.y1;

    float dx = lx - WHEEL_SIZE / 2.0f;
    float dy = ly - WHEEL_SIZE / 2.0f;
    float r  = sqrtf(dx * dx + dy * dy);

    // Only respond to touches in the ring region (with 8px tolerance)
    if (r < INNER_R - 8 || r > OUTER_R + 8) return;

    float angle = fmodf(atan2f(dy, dx) * 180.0f / (float)M_PI + 360.0f, 360.0f);
    s_hue = (uint16_t)angle;

    update_knob_pos();

    // Update knob color to match hue
    uint8_t kr, kg, kb;
    hsv_to_rgb(s_hue, 255, 220, &kr, &kg, &kb);
    uint32_t khex = ((uint32_t)kr << 16) | ((uint32_t)kg << 8) | kb;
    if (s_knob) {
        lv_obj_set_style_bg_color(s_knob, lv_color_hex(khex), 0);
        lv_obj_set_style_border_color(s_knob, lv_color_hex(0xFFFFFF), 0);
    }

    apply_color();
}

// ─── Brightness slider ───────────────────────────────────────────────────────
void LedColorApp::on_brightness_changed(lv_event_t *e)
{
    lv_obj_t *slider = (lv_obj_t *)lv_event_get_target(e);
    s_brightness = (uint8_t)lv_slider_get_value(slider);
    apply_color();
}

// ─── LED count buttons ───────────────────────────────────────────────────────
void LedColorApp::on_led_count_changed(lv_event_t *e)
{
    intptr_t delta = (intptr_t)lv_event_get_user_data(e);

    int next = (int)s_led_count + (int)delta;
    if (next < 1) next = 1;
    if (next > WS2812_MAX_LEDS) next = WS2812_MAX_LEDS;
    if (next == (int)s_led_count) return;

    s_led_count = (uint16_t)next;
    update_count_label();
    apply_color();
}

// ─── Power button ────────────────────────────────────────────────────────────
void LedColorApp::on_power_toggle(lv_event_t *e)
{
    s_power = !s_power;
    lv_obj_t *btn = (lv_obj_t *)lv_event_get_target(e);
    if (s_power) {
        lv_obj_set_style_bg_color(btn, lv_color_hex(0xFFFFFF), 0);
        lv_obj_t *lbl = lv_obj_get_child(btn, 0);
        if (lbl) lv_obj_set_style_text_color(lbl, lv_color_hex(0x000000), 0);
    } else {
        lv_obj_set_style_bg_color(btn, lv_color_hex(0x3A3A3C), 0);
        lv_obj_t *lbl = lv_obj_get_child(btn, 0);
        if (lbl) lv_obj_set_style_text_color(lbl, lv_color_hex(0x8E8E93), 0);
    }
    apply_color();
}

// ─── APP constructor ─────────────────────────────────────────────────────────
LedColorApp::LedColorApp()
    : ESP_Brookesia_PhoneApp("LED Color", &app_icon_led_color, true, false, false)
{}

// ─── run() ───────────────────────────────────────────────────────────────────
bool LedColorApp::run(void)
{
    s_canvas = s_knob = s_preview = s_hex_lbl = s_br_slider = s_pow_btn = s_count_lbl = NULL;
    s_power = true;
    s_hue = 0;
    s_brightness = 180;
    s_led_count = 1;
    s_last_tx_led_count = 1;

    ws2812_init();

    // Canvas buffer in PSRAM
    if (!s_canvas_buf) {
        s_canvas_buf = (uint16_t *)heap_caps_malloc(
            WHEEL_SIZE * WHEEL_SIZE * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
        if (!s_canvas_buf)
            s_canvas_buf = (uint16_t *)heap_caps_malloc(
                WHEEL_SIZE * WHEEL_SIZE * sizeof(uint16_t), MALLOC_CAP_DEFAULT);
        if (!s_canvas_buf) {
            printf("[LED] Cannot allocate canvas buffer\n");
            return false;
        }
    }

    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    // ── Title ────────────────────────────────────────────────────────────────
    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "LED Color");
    lv_obj_set_style_text_color(title, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_18, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 82);

    // ── Power button ─────────────────────────────────────────────────────────
    s_pow_btn = lv_btn_create(scr);
    lv_obj_set_size(s_pow_btn, 52, 30);
    lv_obj_align(s_pow_btn, LV_ALIGN_TOP_RIGHT, -78, 80);
    lv_obj_set_style_radius(s_pow_btn, 15, 0);
    lv_obj_set_style_bg_color(s_pow_btn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_width(s_pow_btn, 0, 0);
    lv_obj_set_style_shadow_width(s_pow_btn, 0, 0);
    lv_obj_set_style_pad_all(s_pow_btn, 0, 0);
    lv_obj_t *pow_lbl = lv_label_create(s_pow_btn);
    lv_label_set_text(pow_lbl, LV_SYMBOL_POWER);
    lv_obj_set_style_text_color(pow_lbl, lv_color_hex(0x000000), 0);
    lv_obj_center(pow_lbl);
    lv_obj_add_event_cb(s_pow_btn, LedColorApp::on_power_toggle, LV_EVENT_CLICKED, NULL);

    // ── LED count stepper ────────────────────────────────────────────────────
    lv_obj_t *count_row = lv_obj_create(scr);
    lv_obj_set_size(count_row, 92, 30);
    lv_obj_align(count_row, LV_ALIGN_TOP_LEFT, 78, 80);
    lv_obj_set_style_radius(count_row, 15, 0);
    lv_obj_set_style_bg_color(count_row, lv_color_hex(0x1C1C1E), 0);
    lv_obj_set_style_bg_opa(count_row, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(count_row, 0, 0);
    lv_obj_set_style_pad_all(count_row, 0, 0);
    lv_obj_clear_flag(count_row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *dec_btn = lv_btn_create(count_row);
    lv_obj_set_size(dec_btn, 28, 28);
    lv_obj_align(dec_btn, LV_ALIGN_LEFT_MID, 1, 0);
    lv_obj_set_style_radius(dec_btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dec_btn, lv_color_hex(0x3A3A3C), 0);
    lv_obj_set_style_border_width(dec_btn, 0, 0);
    lv_obj_set_style_shadow_width(dec_btn, 0, 0);
    lv_obj_set_style_pad_all(dec_btn, 0, 0);
    lv_obj_t *dec_lbl = lv_label_create(dec_btn);
    lv_label_set_text(dec_lbl, LV_SYMBOL_MINUS);
    lv_obj_set_style_text_color(dec_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(dec_lbl);
    lv_obj_add_event_cb(dec_btn, LedColorApp::on_led_count_changed,
                        LV_EVENT_CLICKED, (void *)-1);

    s_count_lbl = lv_label_create(count_row);
    lv_obj_set_style_text_color(s_count_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(s_count_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align(s_count_lbl, LV_ALIGN_CENTER, 0, 0);
    update_count_label();

    lv_obj_t *inc_btn = lv_btn_create(count_row);
    lv_obj_set_size(inc_btn, 28, 28);
    lv_obj_align(inc_btn, LV_ALIGN_RIGHT_MID, -1, 0);
    lv_obj_set_style_radius(inc_btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(inc_btn, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_width(inc_btn, 0, 0);
    lv_obj_set_style_shadow_width(inc_btn, 0, 0);
    lv_obj_set_style_pad_all(inc_btn, 0, 0);
    lv_obj_t *inc_lbl = lv_label_create(inc_btn);
    lv_label_set_text(inc_lbl, LV_SYMBOL_PLUS);
    lv_obj_set_style_text_color(inc_lbl, lv_color_hex(0x000000), 0);
    lv_obj_center(inc_lbl);
    lv_obj_add_event_cb(inc_btn, LedColorApp::on_led_count_changed,
                        LV_EVENT_CLICKED, (void *)1);

    // ── Color wheel canvas ────────────────────────────────────────────────────
    draw_wheel(s_canvas_buf, s_brightness);

    s_canvas = lv_canvas_create(scr);
    lv_canvas_set_buffer(s_canvas, s_canvas_buf, WHEEL_SIZE, WHEEL_SIZE,
                         LV_COLOR_FORMAT_RGB565);
    lv_obj_align(s_canvas, LV_ALIGN_CENTER, 0, -14);
    lv_obj_set_style_bg_opa(s_canvas, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(s_canvas, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(s_canvas, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s_canvas, LedColorApp::on_colorwheel_changed,
                        LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(s_canvas, LedColorApp::on_colorwheel_changed,
                        LV_EVENT_PRESSED, NULL);

    // ── Center color preview circle (placed over canvas) ─────────────────────
    s_preview = lv_obj_create(s_canvas);
    int preview_d = (int)(INNER_R * 2.0f) - 12;  // fits inside inner hole
    lv_obj_set_size(s_preview, preview_d, preview_d);
    lv_obj_center(s_preview);
    lv_obj_set_style_radius(s_preview, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_preview, lv_color_hex(0xFF0000), 0);
    lv_obj_set_style_border_width(s_preview, 0, 0);
    lv_obj_set_style_shadow_width(s_preview, 20, 0);
    lv_obj_set_style_shadow_color(s_preview, lv_color_hex(0xFF0000), 0);
    lv_obj_set_style_shadow_opa(s_preview, LV_OPA_50, 0);
    lv_obj_clear_flag(s_preview, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(s_preview, LV_OBJ_FLAG_SCROLLABLE);

    s_hex_lbl = lv_label_create(s_preview);
    lv_label_set_text(s_hex_lbl, "#FF0000");
    lv_obj_set_style_text_color(s_hex_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(s_hex_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_align(s_hex_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(s_hex_lbl);

    // ── Hue selector knob (ring dot) ─────────────────────────────────────────
    s_knob = lv_obj_create(s_canvas);
    lv_obj_set_size(s_knob, KNOB_R * 2, KNOB_R * 2);
    lv_obj_set_style_radius(s_knob, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_knob, lv_color_hex(0xFF0000), 0);
    lv_obj_set_style_border_color(s_knob, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_width(s_knob, 2, 0);
    lv_obj_set_style_shadow_width(s_knob, 8, 0);
    lv_obj_set_style_shadow_color(s_knob, lv_color_hex(0x000000), 0);
    lv_obj_set_style_shadow_opa(s_knob, LV_OPA_60, 0);
    lv_obj_clear_flag(s_knob, LV_OBJ_FLAG_CLICKABLE);
    update_knob_pos();

    // ── Brightness pill row (below wheel) ────────────────────────────────────
    lv_obj_t *br_row = lv_obj_create(scr);
    lv_obj_set_size(br_row, 250, 50);
    lv_obj_align(br_row, LV_ALIGN_CENTER, 0, 132);
    lv_obj_set_style_radius(br_row, 25, 0);
    lv_obj_set_style_bg_color(br_row, lv_color_hex(0x1C1C1E), 0);
    lv_obj_set_style_bg_opa(br_row, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(br_row, 0, 0);
    lv_obj_set_style_pad_hor(br_row, 12, 0);
    lv_obj_set_style_pad_ver(br_row, 0, 0);
    lv_obj_clear_flag(br_row, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *moon = lv_label_create(br_row);
    lv_label_set_text(moon, LV_SYMBOL_MINUS);
    lv_obj_set_style_text_color(moon, lv_color_hex(0x8E8E93), 0);
    lv_obj_set_style_text_font(moon, &lv_font_montserrat_18, 0);
    lv_obj_align(moon, LV_ALIGN_LEFT_MID, 0, 0);

    s_br_slider = lv_slider_create(br_row);
    lv_obj_set_size(s_br_slider, 180, 6);
    lv_obj_align(s_br_slider, LV_ALIGN_CENTER, 0, 0);
    lv_slider_set_range(s_br_slider, 10, 255);
    lv_slider_set_value(s_br_slider, (int32_t)s_brightness, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_br_slider, lv_color_hex(0x3A3A3C), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_br_slider, lv_color_hex(0xFFFFFF), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_br_slider, lv_color_hex(0xFFFFFF), LV_PART_KNOB);
    lv_obj_set_style_pad_all(s_br_slider, 7, LV_PART_KNOB);
    lv_obj_set_style_radius(s_br_slider, 3, LV_PART_MAIN);
    lv_obj_set_style_radius(s_br_slider, 3, LV_PART_INDICATOR);
    lv_obj_add_event_cb(s_br_slider, LedColorApp::on_brightness_changed,
                        LV_EVENT_VALUE_CHANGED, NULL);

    lv_obj_t *sun = lv_label_create(br_row);
    lv_label_set_text(sun, LV_SYMBOL_PLUS);
    lv_obj_set_style_text_color(sun, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(sun, &lv_font_montserrat_18, 0);
    lv_obj_align(sun, LV_ALIGN_RIGHT_MID, 0, 0);

    // ── Apply initial color ───────────────────────────────────────────────────
    apply_color();

    return true;
}

// ─── cleanup ─────────────────────────────────────────────────────────────────
void LedColorApp::cleanup(void)
{
    ws2812_off();
    s_canvas = s_knob = s_preview = s_hex_lbl = s_br_slider = s_pow_btn = s_count_lbl = NULL;
    // Keep canvas_buf allocated for fast re-entry; freed on next ws2812_init call won't cause issues
}

bool LedColorApp::back(void)
{
    cleanup();
    notifyCoreClosed();
    return true;
}

bool LedColorApp::close(void)
{
    cleanup();
    return true;
}
