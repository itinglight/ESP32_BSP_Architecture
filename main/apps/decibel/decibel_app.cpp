#include "decibel_app.hpp"
#include "app_icons.hpp"
#include "audio_resource.hpp"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"

#define SAFE_X                 68
#define SAFE_Y                 68
#define SAFE_W                 330
#define SAFE_H                 330

#define DB_I2S_RX_SCK_PIN      ((gpio_num_t)5)
#define DB_I2S_RX_SD_PIN       ((gpio_num_t)6)
#define DB_I2S_RX_WS_PIN       ((gpio_num_t)4)

#define DB_SAMPLE_RATE         16000
#define DB_RX_BITS             I2S_DATA_BIT_WIDTH_32BIT
#define DB_RX_MODE             I2S_SLOT_MODE_STEREO
#define DB_CHUNK_SAMPLES       512
#define DB_TASK_STACK          (6 * 1024)
#define DB_TASK_PRIORITY       2
#define DB_YIELD_TICKS         1
#define DB_WAVE_POINTS         56
#define DB_UI_PERIOD_MS        180
#define DB_REF_AMBIENT_DB      40.0
#define DB_CALIBRATION_MS      1600
#define DB_MIN_DISPLAY_DB      25.0
#define DB_MAX_DISPLAY_DB      110.0
#define DB_VISUAL_MIN_DB       35.0
#define DB_VISUAL_MAX_DB       75.0

static const char *TAG = "DecibelMeter";

static i2s_chan_handle_t s_rx = nullptr;
static TaskHandle_t s_meter_task = nullptr;
static lv_timer_t *s_ui_timer = nullptr;

static volatile bool s_closing = false;
static volatile bool s_running = false;
static volatile int s_db_x10 = 0;
static volatile int s_peak_db_x10 = 0;
static volatile int s_level_pct = 0;
static volatile int s_wave_write = 0;
static volatile uint32_t s_raw_peak = 0;
static volatile uint32_t s_sample_reads = 0;
static volatile int s_calibrating = 0;
static char s_state[48] = "Ready";
static int16_t s_wave_history[DB_WAVE_POINTS] = {};
// Floor/peak tracking tuned for 16-bit values (range 0..32767).
// Ambient mic noise typically ~2-50; loud speech ~500-4000.
static double s_wave_floor = 5.0;
static double s_wave_peak_ref = 500.0;

static lv_obj_t *s_db_lbl = nullptr;
static lv_obj_t *s_unit_lbl = nullptr;
static lv_obj_t *s_state_lbl = nullptr;
static lv_obj_t *s_peak_lbl = nullptr;
static lv_obj_t *s_bar = nullptr;
static lv_obj_t *s_caption_lbl = nullptr;
static lv_obj_t *s_wave_box = nullptr;
static lv_obj_t *s_wave_line = nullptr;
static lv_point_precise_t s_wave_points[DB_WAVE_POINTS] = {};

static inline int16_t mic_extract_sample(int32_t raw)
{
    // Match the Recorder's proven extraction: upper 16 bits of the 32-bit I2S slot.
    // Mono MEMS mic outputs 24-bit data left-aligned; >>16 captures the significant bits.
    return (int16_t)(raw >> 16);
}

static void push_wave_point(int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    int idx = s_wave_write;
    s_wave_history[idx] = (int16_t)pct;
    s_wave_write = (idx + 1) % DB_WAVE_POINTS;
}

static void set_state(const char *state)
{
    if (!state) state = "Ready";
    strlcpy(s_state, state, sizeof(s_state));
    ESP_LOGI(TAG, "%s", s_state);
}

static void log_audio_state(const char *stage)
{
    ESP_LOGI(TAG, "%s audio: TX owner=%s RX owner=%s internal=%u dma=%u",
             stage ? stage : "Decibel",
             audio_resource_tx_owner() ? audio_resource_tx_owner() : "-",
             audio_resource_rx_owner() ? audio_resource_rx_owner() : "-",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
}

static bool audio_init_rx(void)
{
    if (s_rx) return true;

    i2s_chan_config_t cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    cfg.dma_desc_num = 2;
    cfg.dma_frame_num = 64;
    esp_err_t err = i2s_new_channel(&cfg, nullptr, &s_rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_new_channel failed: %s", esp_err_to_name(err));
        log_audio_state("i2s_new_channel failed");
        s_rx = nullptr;
        return false;
    }

    i2s_std_config_t rx = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(DB_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(DB_RX_BITS, DB_RX_MODE),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = DB_I2S_RX_SCK_PIN,
            .ws = DB_I2S_RX_WS_PIN,
            .dout = I2S_GPIO_UNUSED,
            .din = DB_I2S_RX_SD_PIN,
            .invert_flags = {},
        },
    };
    err = i2s_channel_init_std_mode(s_rx, &rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s init failed: %s", esp_err_to_name(err));
        log_audio_state("i2s init failed");
        i2s_del_channel(s_rx);
        s_rx = nullptr;
        return false;
    }

    err = i2s_channel_enable(s_rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s enable failed: %s", esp_err_to_name(err));
        log_audio_state("i2s enable failed");
        i2s_del_channel(s_rx);
        s_rx = nullptr;
        return false;
    }

    ESP_LOGI(TAG, "I2S RX ready: rate=%d bits=%d slot=%s bclk=%d ws=%d din=%d dma=2x64",
             DB_SAMPLE_RATE, (int)DB_RX_BITS,
             DB_RX_MODE == I2S_SLOT_MODE_STEREO ? "stereo" : "mono",
             (int)DB_I2S_RX_SCK_PIN, (int)DB_I2S_RX_WS_PIN, (int)DB_I2S_RX_SD_PIN);
    return true;
}

static void audio_deinit_rx(void)
{
    if (!s_rx) return;
    i2s_channel_disable(s_rx);
    i2s_del_channel(s_rx);
    s_rx = nullptr;
    audio_resource_release(TAG, AUDIO_RESOURCE_RX);
}

void DecibelMeterApp::meter_task(void *arg)
{
    (void)arg;
    s_meter_task = xTaskGetCurrentTaskHandle();

    int32_t *samples = (int32_t *)heap_caps_malloc(DB_CHUNK_SAMPLES * sizeof(int32_t),
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!samples) {
        set_state("Buffer failed");
        s_running = false;
        s_meter_task = nullptr;
        vTaskDeleteWithCaps(nullptr);
        return;
    }

    set_state("Waiting mic");
    log_audio_state("before acquire");
    bool acquired = false;
    for (int wait_ms = 0; wait_ms < 2000 && !s_closing; wait_ms += 100) {
        if (audio_resource_acquire(TAG, AUDIO_RESOURCE_RX, 100)) {
            acquired = true;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (!acquired) {
        char busy[48];
        snprintf(busy, sizeof(busy), "Mic busy: %s",
                 audio_resource_rx_owner() ? audio_resource_rx_owner() : "unknown");
        set_state(busy);
        log_audio_state("acquire failed");
        free(samples);
        s_running = false;
        s_meter_task = nullptr;
        vTaskDeleteWithCaps(nullptr);
        return;
    }
    if (!audio_init_rx()) {
        set_state("Mic init fail");
        audio_resource_release(TAG, AUDIO_RESOURCE_RX);
        free(samples);
        s_running = false;
        s_meter_task = nullptr;
        vTaskDeleteWithCaps(nullptr);
        return;
    }

    s_running = true;
    s_db_x10 = (int)(DB_REF_AMBIENT_DB * 10.0);
    s_peak_db_x10 = s_db_x10;
    set_state("Listening");

    double cal_sum = 0.0;
    int cal_count = 0;
    int64_t cal_start_us = esp_timer_get_time();
    double cal_offset_db = 86.0;
    double smooth_db = DB_REF_AMBIENT_DB;

    bool first_rx_logged = false;
    while (!s_closing) {
        size_t br = 0;
        esp_err_t err = i2s_channel_read(s_rx, samples, DB_CHUNK_SAMPLES * sizeof(int32_t),
                                         &br, pdMS_TO_TICKS(100));
        if (err != ESP_OK) {
            if (err != ESP_ERR_TIMEOUT) {
                ESP_LOGW(TAG, "I2S read failed: %s", esp_err_to_name(err));
            }
            continue;
        }
        if (!br) {
            continue;
        }

        size_t n = br / sizeof(int32_t);
        if (!first_rx_logged && n >= 4) {
            first_rx_logged = true;
            int16_t ex0 = mic_extract_sample(samples[0]);
            int16_t ex1 = mic_extract_sample(samples[1]);
            int16_t ex2 = mic_extract_sample(samples[2]);
            int16_t ex3 = mic_extract_sample(samples[3]);
            ESP_LOGI(TAG, "First RX: bytes=%u raw[0..3]=0x%08lx 0x%08lx 0x%08lx 0x%08lx  16bit[0..3]=%d %d %d %d",
                     (unsigned)br,
                     (unsigned long)samples[0], (unsigned long)samples[1],
                     (unsigned long)samples[2], (unsigned long)samples[3],
                     (int)ex0, (int)ex1, (int)ex2, (int)ex3);
        }

        // Only read I2S slot 1 (right channel in Philips stereo) — matches Recorder's
        // proven approach. A mono MEMS mic has valid data in only one slot.
        int32_t min_v = INT32_MAX, max_v = INT32_MIN;
        uint32_t raw_peak = 0;
        int64_t abs_sum = 0;
        uint32_t count = 0;

        for (size_t i = 1; i < n; i += 2) {
            int16_t v = mic_extract_sample(samples[i]);
            int32_t av = v < 0 ? -(int32_t)v : (int32_t)v;
            if (v < min_v) min_v = v;
            if (v > max_v) max_v = v;
            if ((uint32_t)av > raw_peak) raw_peak = (uint32_t)av;
            abs_sum += av;
            count++;
        }
        if (!count) continue;

        // Average absolute amplitude as a proxy for RMS (avoids DC bias issues).
        double rms_approx = (double)abs_sum / (double)count;
        // Reference: full-scale 16-bit sine = 32767 peak → RMS ≈ 23170.
        // Use 32768 as the 0 dBFS reference for simplicity.
        double dbfs = 20.0 * log10((rms_approx + 1.0) / 32768.0);

        int64_t now_us = esp_timer_get_time();
        if ((now_us - cal_start_us) < DB_CALIBRATION_MS * 1000LL) {
            cal_sum += dbfs;
            cal_count++;
            s_calibrating = 1;
        } else if (s_calibrating) {
            if (cal_count > 0) {
                double ambient_dbfs = cal_sum / (double)cal_count;
                cal_offset_db = DB_REF_AMBIENT_DB - ambient_dbfs;
                if (cal_offset_db < 70.0) cal_offset_db = 70.0;
                if (cal_offset_db > 105.0) cal_offset_db = 105.0;
                ESP_LOGI(TAG, "Calibrated offset %.1f dB (ambient dbfs %.1f)",
                         cal_offset_db, ambient_dbfs);
            }
            s_calibrating = 0;
        }

        double display_db = dbfs + cal_offset_db;
        if (display_db < DB_MIN_DISPLAY_DB) display_db = DB_MIN_DISPLAY_DB;
        if (display_db > DB_MAX_DISPLAY_DB) display_db = DB_MAX_DISPLAY_DB;

        double alpha = (display_db > smooth_db) ? 0.16 : 0.045;
        smooth_db += (display_db - smooth_db) * alpha;

        int db_x10 = (int)(smooth_db * 10.0 + 0.5);

        // Waveform: use the average absolute amplitude (16-bit range 0..32767)
        // as the raw energy signal. Apply the same floor/peak tracking as before.
        double energy = rms_approx;
        if (energy < s_wave_floor) {
            s_wave_floor = s_wave_floor * 0.995 + energy * 0.005;
        } else {
            s_wave_floor = s_wave_floor * 0.999 + energy * 0.001;
        }
        double signal = energy - s_wave_floor;
        if (signal < 0.0) signal = 0.0;
        if (signal > s_wave_peak_ref) {
            s_wave_peak_ref = s_wave_peak_ref * 0.70 + signal * 0.30;
        } else {
            s_wave_peak_ref = s_wave_peak_ref * 0.985 + signal * 0.015;
        }
        if (s_wave_peak_ref < 80.0) s_wave_peak_ref = 80.0;
        double visual_norm = signal / s_wave_peak_ref;
        if (visual_norm < 0.0) visual_norm = 0.0;
        if (visual_norm > 1.0) visual_norm = 1.0;
        visual_norm = pow(visual_norm, 0.55);
        int pct = 4 + (int)(visual_norm * 96.0 + 0.5);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;

        s_db_x10 = db_x10;
        if (db_x10 > s_peak_db_x10) {
            s_peak_db_x10 = db_x10;
        } else if (s_peak_db_x10 > db_x10) {
            s_peak_db_x10 = s_peak_db_x10 - 1;
        }
        s_level_pct = pct;
        s_raw_peak = raw_peak;
        uint32_t reads = s_sample_reads + 1;
        s_sample_reads = reads;
        push_wave_point(pct);

        if ((reads % 25) == 0) {
            ESP_LOGI(TAG, "Meter: db=%.1f dbfs=%.1f rms_approx=%.0f energy=%.0f floor=%.0f ref=%.0f raw_peak=%u pct=%d reads=%u",
                     smooth_db, dbfs, rms_approx, signal, s_wave_floor, s_wave_peak_ref,
                     (unsigned)raw_peak, pct, (unsigned)reads);
        }

        // No vTaskDelay here — match Recorder's tight read loop.
        // i2s_channel_read() blocks until data is ready, so this isn't busy-waiting.
    }

    audio_deinit_rx();
    free(samples);
    s_running = false;
    set_state("Stopped");
    s_meter_task = nullptr;
    vTaskDeleteWithCaps(nullptr);
}

bool DecibelMeterApp::start_meter(void)
{
    if (s_meter_task) return true;
    log_audio_state("start_meter");
    s_closing = false;
    s_db_x10 = (int)(DB_REF_AMBIENT_DB * 10.0);
    s_peak_db_x10 = s_db_x10;
    s_level_pct = 0;
    s_raw_peak = 0;
    s_sample_reads = 0;
    s_calibrating = 0;
    s_wave_floor = 5.0;
    s_wave_peak_ref = 500.0;
    s_wave_write = 0;
    memset(s_wave_history, 0, sizeof(s_wave_history));
    set_state("Starting");

    BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
        meter_task, "db_meter", DB_TASK_STACK, nullptr, DB_TASK_PRIORITY, &s_meter_task, 0,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
        set_state("Task failed");
        ESP_LOGE(TAG, "Failed to create meter task");
        return false;
    }
    return true;
}

void DecibelMeterApp::stop_meter(void)
{
    if (!s_meter_task) {
        // Ensure I2S is released even if task was force-deleted earlier
        if (s_rx) audio_deinit_rx();
        return;
    }
    s_closing = true;
    // Wait up to 300ms for the meter task to exit on its own (I2S read timeout is 100ms).
    for (int i = 0; i < 30 && s_meter_task; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (s_meter_task) {
        ESP_LOGW(TAG, "Meter task still running; force delete and clean up I2S");
        vTaskDelete(s_meter_task);
        s_meter_task = nullptr;
        s_running = false;
    }
    // Always release I2S RX, even if the task self-cleaned — audio_deinit_rx()
    // is idempotent (checks s_rx != nullptr).
    if (s_rx) {
        audio_deinit_rx();
    }
}

void DecibelMeterApp::cleanup_ui(void)
{
    if (s_ui_timer) {
        lv_timer_del(s_ui_timer);
        s_ui_timer = nullptr;
    }
    s_db_lbl = nullptr;
    s_unit_lbl = nullptr;
    s_state_lbl = nullptr;
    s_peak_lbl = nullptr;
    s_bar = nullptr;
    s_caption_lbl = nullptr;
    s_wave_box = nullptr;
    s_wave_line = nullptr;
}

void DecibelMeterApp::ui_update_cb(lv_timer_t *t)
{
    (void)t;
    int db_x10 = s_db_x10;
    int peak_x10 = s_peak_db_x10;
    int pct = s_level_pct;

    if (s_db_lbl) {
        lv_label_set_text_fmt(s_db_lbl, "%d.%d", db_x10 / 10, db_x10 % 10);
    }
    if (s_unit_lbl) {
        lv_label_set_text(s_unit_lbl, "dB");
    }
    if (s_peak_lbl) {
        lv_label_set_text_fmt(s_peak_lbl, "Peak %d.%d dB",
                              peak_x10 / 10, peak_x10 % 10);
    }
    if (s_state_lbl) {
        lv_label_set_text(s_state_lbl, s_calibrating ? "Calibrating..." : s_state);
    }
    if (s_bar) {
        lv_bar_set_value(s_bar, pct, LV_ANIM_ON);
    }
    if (s_wave_line) {
        int write = s_wave_write;
        for (int i = 0; i < DB_WAVE_POINTS; i++) {
            int src = (write + i) % DB_WAVE_POINTS;
            int pct_y = s_wave_history[src];
            s_wave_points[i].x = 8 + (i * 270) / (DB_WAVE_POINTS - 1);
            s_wave_points[i].y = 82 - (pct_y * 68) / 100;
        }
        lv_line_set_points_mutable(s_wave_line, s_wave_points, DB_WAVE_POINTS);
        lv_obj_invalidate(s_wave_line);
    }
    if (s_caption_lbl) {
        const char *caption = "Quiet";
        int db = db_x10 / 10;
        if (db >= 80) caption = "Very loud";
        else if (db >= 65) caption = "Loud";
        else if (db >= 45) caption = "Normal";
        lv_label_set_text(s_caption_lbl, caption);
    }
}

void DecibelMeterApp::build_ui(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(0xF5F7FA), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    lv_obj_t *top_glow = lv_obj_create(scr);
    lv_obj_set_size(top_glow, 466, 190);
    lv_obj_set_pos(top_glow, 0, 0);
    lv_obj_set_style_bg_color(top_glow, lv_color_hex(0xDCEBFF), 0);
    lv_obj_set_style_bg_opa(top_glow, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(top_glow, 0, 0);
    lv_obj_clear_flag(top_glow, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "Decibel Meter");
    lv_obj_set_style_text_color(title, lv_color_hex(0x20242A), 0);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_18, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, SAFE_Y - 22);

    lv_obj_t *card = lv_obj_create(scr);
    lv_obj_set_size(card, SAFE_W, SAFE_H);
    lv_obj_set_pos(card, SAFE_X, SAFE_Y);
    lv_obj_set_style_radius(card, 30, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(0xE6EBF0), 0);
    lv_obj_set_style_shadow_width(card, 22, 0);
    lv_obj_set_style_shadow_color(card, lv_color_hex(0xAAB7C4), 0);
    lv_obj_set_style_shadow_opa(card, LV_OPA_30, 0);
    lv_obj_set_style_pad_all(card, 14, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    s_state_lbl = lv_label_create(card);
    lv_label_set_text(s_state_lbl, "Starting");
    lv_obj_set_style_text_color(s_state_lbl, lv_color_hex(0x7E8790), 0);
    lv_obj_set_style_text_font(s_state_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align(s_state_lbl, LV_ALIGN_TOP_MID, 0, 0);

    s_db_lbl = lv_label_create(card);
    lv_label_set_text(s_db_lbl, "--.-");
    lv_obj_set_style_text_color(s_db_lbl, lv_color_hex(0x111317), 0);
    lv_obj_set_style_text_font(s_db_lbl, &lv_font_montserrat_48, 0);
    lv_obj_align(s_db_lbl, LV_ALIGN_TOP_MID, -16, 26);

    s_unit_lbl = lv_label_create(card);
    lv_label_set_text(s_unit_lbl, "dB");
    lv_obj_set_style_text_color(s_unit_lbl, lv_color_hex(0x6D7680), 0);
    lv_obj_set_style_text_font(s_unit_lbl, &lv_font_montserrat_24, 0);
    lv_obj_align_to(s_unit_lbl, s_db_lbl, LV_ALIGN_OUT_RIGHT_BOTTOM, 4, -8);

    s_caption_lbl = lv_label_create(card);
    lv_label_set_text(s_caption_lbl, "Quiet");
    lv_obj_set_style_text_color(s_caption_lbl, lv_color_hex(0x5F9A7A), 0);
    lv_obj_set_style_text_font(s_caption_lbl, &lv_font_montserrat_18, 0);
    lv_obj_align(s_caption_lbl, LV_ALIGN_TOP_MID, 0, 94);

    s_wave_box = lv_obj_create(card);
    lv_obj_set_size(s_wave_box, 286, 92);
    lv_obj_align(s_wave_box, LV_ALIGN_CENTER, 0, 38);
    lv_obj_set_style_bg_color(s_wave_box, lv_color_hex(0xF6F8FB), 0);
    lv_obj_set_style_bg_opa(s_wave_box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_wave_box, 0, 0);
    lv_obj_set_style_radius(s_wave_box, 18, 0);
    lv_obj_set_style_pad_all(s_wave_box, 0, 0);
    lv_obj_clear_flag(s_wave_box, LV_OBJ_FLAG_SCROLLABLE);

    s_wave_line = lv_line_create(s_wave_box);
    for (int i = 0; i < DB_WAVE_POINTS; i++) {
        s_wave_points[i].x = 8 + (i * 270) / (DB_WAVE_POINTS - 1);
        s_wave_points[i].y = 82;
    }
    lv_line_set_points_mutable(s_wave_line, s_wave_points, DB_WAVE_POINTS);
    lv_obj_set_style_line_width(s_wave_line, 4, 0);
    lv_obj_set_style_line_rounded(s_wave_line, true, 0);
    lv_obj_set_style_line_color(s_wave_line, lv_color_hex(0x2F8CFF), 0);
    lv_obj_set_pos(s_wave_line, 0, 0);

    s_bar = lv_bar_create(card);
    lv_obj_set_size(s_bar, 280, 10);
    lv_obj_align(s_bar, LV_ALIGN_BOTTOM_MID, 0, -36);
    lv_bar_set_range(s_bar, 0, 100);
    lv_bar_set_value(s_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_radius(s_bar, 6, LV_PART_MAIN);
    lv_obj_set_style_radius(s_bar, 6, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(0xE9EEF2), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(0x2F8CFF), LV_PART_INDICATOR);

    s_peak_lbl = lv_label_create(card);
    lv_label_set_text(s_peak_lbl, "Peak --.- dB");
    lv_obj_set_style_text_color(s_peak_lbl, lv_color_hex(0x8B949E), 0);
    lv_obj_set_style_text_font(s_peak_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align(s_peak_lbl, LV_ALIGN_BOTTOM_MID, 0, -10);

    ui_update_cb(nullptr);
}

DecibelMeterApp::DecibelMeterApp()
    : ESP_Brookesia_PhoneApp("Decibel", &app_icon_decibel, true, false, false)
{
}

bool DecibelMeterApp::run(void)
{
    ESP_LOGI(TAG, "run");
    // Pre-init state so build_ui() → ui_update_cb() shows a sensible initial reading
    // instead of "0.0 dB" before the first timer tick.
    s_closing = false;
    s_db_x10 = (int)(DB_REF_AMBIENT_DB * 10.0);
    s_peak_db_x10 = s_db_x10;
    s_level_pct = 0;
    s_calibrating = 0;
    build_ui(lv_scr_act());
    if (s_ui_timer) {
        lv_timer_del(s_ui_timer);
        s_ui_timer = nullptr;
    }
    s_ui_timer = lv_timer_create(ui_update_cb, DB_UI_PERIOD_MS, nullptr);
    start_meter();
    return true;
}

bool DecibelMeterApp::pause(void)
{
    ESP_LOGI(TAG, "pause");
    if (s_ui_timer) {
        lv_timer_del(s_ui_timer);
        s_ui_timer = nullptr;
    }
    stop_meter();
    return true;
}

bool DecibelMeterApp::resume(void)
{
    ESP_LOGI(TAG, "resume");
    if (!s_db_lbl) {
        build_ui(lv_scr_act());
    }
    if (!s_ui_timer) {
        s_ui_timer = lv_timer_create(ui_update_cb, DB_UI_PERIOD_MS, nullptr);
    }
    start_meter();
    return true;
}

bool DecibelMeterApp::close(void)
{
    ESP_LOGI(TAG, "close");
    cleanup_ui();
    stop_meter();
    return true;
}

bool DecibelMeterApp::back(void)
{
    ESP_LOGI(TAG, "back");
    cleanup_ui();
    stop_meter();
    notifyCoreClosed();
    return true;
}
