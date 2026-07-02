#include "mic_test_app.hpp"
#include "app_icons.hpp"
#include "audio_resource.hpp"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#define MIC_SAFE_X             68
#define MIC_SAFE_Y             68
#define MIC_SAFE_W             330
#define MIC_SAFE_H             330

#define MIC_I2S_RX_SCK_PIN     ((gpio_num_t)5)
#define MIC_I2S_RX_SD_PIN      ((gpio_num_t)6)
#define MIC_I2S_RX_WS_PIN      ((gpio_num_t)4)

#define MIC_SAMPLE_RATE        16000
#define MIC_RX_BITS            I2S_DATA_BIT_WIDTH_32BIT
#define MIC_RX_MODE            I2S_SLOT_MODE_STEREO
#define MIC_CHUNK_SAMPLES      512
#define MIC_TASK_STACK         (6 * 1024)
#define MIC_TASK_PRIORITY      2
#define MIC_WAVE_POINTS        128
#define NUM_BARS               16
#define BARS_PER_SIDE          (NUM_BARS / 2)
#define MIC_UI_PERIOD_MS       20
#define MIC_RX_DMA_DESC_NUM    2
#define MIC_RX_DMA_FRAME_NUM   32

static const char *TAG = "MicTestApp";

static i2s_chan_handle_t s_rx = nullptr;
static TaskHandle_t s_mic_task = nullptr;
static lv_timer_t *s_ui_timer = nullptr;

static volatile bool s_closing = false;
static volatile bool s_running = false;
static volatile float s_level_pct_f = 0.0f;
static volatile int s_peak_pct = 0;
static volatile int s_wave_write = 0;
static volatile uint32_t s_raw_peak = 0;
static volatile uint32_t s_raw_peak_slot0 = 0;
static volatile uint32_t s_raw_peak_slot1 = 0;
static volatile int s_rms_x10 = 0;
static volatile int s_selected_slot = 0;
static volatile int s_selected_shift = 16;
static volatile uint32_t s_sample_reads = 0;
static char s_state[48] = "Ready";

static int16_t s_wave_history[MIC_WAVE_POINTS] = {};

static lv_obj_t *s_root = nullptr;
static lv_obj_t *s_state_lbl = nullptr;
static lv_obj_t *s_level_lbl = nullptr;
static lv_obj_t *s_peak_lbl = nullptr;
static lv_obj_t *s_wave_box = nullptr;
static lv_obj_t *s_history_chart = nullptr;
static lv_chart_series_t *s_history_ser = nullptr;
static lv_obj_t *s_bar = nullptr;
static lv_obj_t *s_bars[NUM_BARS] = {nullptr};

static void set_state(const char *state)
{
    if (!state) state = "Ready";
    strlcpy(s_state, state, sizeof(s_state));
    ESP_LOGI(TAG, "%s", s_state);
}

static void push_wave_point(int val)
{
    if (val < -100) val = -100;
    if (val >  100) val =  100;
    int idx = s_wave_write;
    s_wave_history[idx] = (int16_t)val;
    s_wave_write = (idx + 1) % MIC_WAVE_POINTS;
}

static bool audio_init_rx(void)
{
    if (s_rx) return true;

    i2s_chan_config_t cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    cfg.dma_desc_num = MIC_RX_DMA_DESC_NUM;
    cfg.dma_frame_num = MIC_RX_DMA_FRAME_NUM;
    esp_err_t err = i2s_new_channel(&cfg, nullptr, &s_rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s_new_channel failed: %s", esp_err_to_name(err));
        s_rx = nullptr;
        return false;
    }

    i2s_std_config_t rx = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(MIC_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(MIC_RX_BITS, MIC_RX_MODE),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = MIC_I2S_RX_SCK_PIN,
            .ws = MIC_I2S_RX_WS_PIN,
            .dout = I2S_GPIO_UNUSED,
            .din = MIC_I2S_RX_SD_PIN,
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

    ESP_LOGI(TAG, "I2S RX ready: rate=%d bclk=%d ws=%d din=%d dma=%dx%d",
             MIC_SAMPLE_RATE, (int)MIC_I2S_RX_SCK_PIN,
             (int)MIC_I2S_RX_WS_PIN, (int)MIC_I2S_RX_SD_PIN,
             MIC_RX_DMA_DESC_NUM, MIC_RX_DMA_FRAME_NUM);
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

void MicTestApp::mic_task(void *arg)
{
    (void)arg;
    s_mic_task = xTaskGetCurrentTaskHandle();

    int32_t *samples = (int32_t *)heap_caps_malloc(MIC_CHUNK_SAMPLES * sizeof(int32_t),
                                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!samples) {
        samples = (int32_t *)malloc(MIC_CHUNK_SAMPLES * sizeof(int32_t));
    }
    if (!samples) {
        set_state("Buffer failed");
        s_running = false;
        s_mic_task = nullptr;
        vTaskDeleteWithCaps(nullptr);
        return;
    }

    set_state("Opening mic");
    bool acquired = false;
    for (int wait_ms = 0; wait_ms < 2000 && !s_closing; wait_ms += 100) {
        if (audio_resource_acquire(TAG, AUDIO_RESOURCE_RX, 100)) {
            acquired = true;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (!acquired) {
        snprintf(s_state, sizeof(s_state), "Mic busy: %s",
                 audio_resource_rx_owner() ? audio_resource_rx_owner() : "unknown");
        ESP_LOGW(TAG, "%s", s_state);
        free(samples);
        s_running = false;
        s_mic_task = nullptr;
        vTaskDeleteWithCaps(nullptr);
        return;
    }

    if (!audio_init_rx()) {
        set_state("Mic init fail");
        audio_resource_release(TAG, AUDIO_RESOURCE_RX);
        free(samples);
        s_running = false;
        s_mic_task = nullptr;
        vTaskDeleteWithCaps(nullptr);
        return;
    }

    s_running = true;
    set_state("Listening");
    bool first_rx_logged = false;

    while (!s_closing) {
        size_t br = 0;
        esp_err_t err = i2s_channel_read(s_rx, samples, MIC_CHUNK_SAMPLES * sizeof(int32_t),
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
            int16_t ex0 = (int16_t)(samples[0] >> 16);
            int16_t ex1 = (int16_t)(samples[1] >> 16);
            int16_t ex2 = (int16_t)(samples[2] >> 16);
            int16_t ex3 = (int16_t)(samples[3] >> 16);
            ESP_LOGI(TAG, "First RX: bytes=%u raw[0..3]=0x%08lx 0x%08lx 0x%08lx 0x%08lx  16bit[0..3]=%d %d %d %d",
                     (unsigned)br,
                     (unsigned long)samples[0], (unsigned long)samples[1],
                     (unsigned long)samples[2], (unsigned long)samples[3],
                     (int)ex0, (int)ex1, (int)ex2, (int)ex3);
        }

        // Only read I2S slot 1 (right channel) — matches Recorder's proven approach.
        // A mono MEMS mic has valid data in only one stereo I2S slot.
        int32_t min_v = INT32_MAX, max_v = INT32_MIN;
        uint32_t raw_peak = 0;
        int64_t abs_sum = 0;
        uint32_t count = 0;

        for (size_t i = 1; i < n; i += 2) {
            int16_t v = (int16_t)(samples[i] >> 16);
            int32_t av = v < 0 ? -(int32_t)v : (int32_t)v;
            if (v < min_v) min_v = v;
            if (v > max_v) max_v = v;
            if ((uint32_t)av > raw_peak) raw_peak = (uint32_t)av;
            abs_sum += av;
            count++;
        }
        if (!count) continue;

        // Average absolute amplitude → approximate RMS for metering.
        double rms_approx = (double)abs_sum / (double)count;
        double dbfs = 20.0 * log10((rms_approx + 1.0) / 32768.0);
        
        // Map dBFS to percentage. Enhanced sensitivity and dynamic range:
        // -60 dBFS (noise floor/quiet) -> 0%
        // -10 dBFS (very loud) -> 100%
        float range_min = -60.0f;
        float range_max = -10.0f;
        float pct_f = (dbfs - range_min) * 100.0f / (range_max - range_min);
        
        if (pct_f < 0.0f) pct_f = 0.0f;
        if (pct_f > 100.0f) pct_f = 100.0f;

        s_level_pct_f = pct_f;
        int pct = (int)pct_f;
        if (pct > s_peak_pct) {
            s_peak_pct = pct;
        } else if (s_peak_pct > 0) {
            s_peak_pct = s_peak_pct - 3; // Faster peak decay
        }
        s_raw_peak = raw_peak;
        s_raw_peak_slot0 = (uint32_t)raw_peak;  // unified: only one slot now
        s_raw_peak_slot1 = 0;
        s_rms_x10 = (int)(rms_approx * 10.0 + 0.5);
        s_selected_slot = 1;   // always slot 1 (right channel)
        s_selected_shift = 16;  // always >>16 (upper 16 bits)
        s_sample_reads = s_sample_reads + 1;

        // Push signed peak amplitude for proper oscillating waveform display.
        // Use whichever extreme (max_v or min_v) has larger magnitude.
        int32_t wave_val;
        if (max_v >= -(int32_t)min_v) {
            wave_val = ((int32_t)max_v * 100) / 32767;
        } else {
            wave_val = ((int32_t)min_v * 100) / 32768;
        }
        push_wave_point((int)wave_val);

        if ((s_sample_reads % 50) == 0) {
            ESP_LOGI(TAG, "Mic sample: pct=%d dbfs=%.1f rms_approx=%.0f raw_peak=%u min=%ld max=%ld reads=%u",
                     pct, dbfs, rms_approx, (unsigned)raw_peak,
                     (long)min_v, (long)max_v, (unsigned)s_sample_reads);
        }

        // No vTaskDelay here — match Recorder's tight read loop.
        // i2s_channel_read() blocks until data is ready.
    }

    audio_deinit_rx();
    free(samples);
    s_running = false;
    set_state("Stopped");
    s_mic_task = nullptr;
    vTaskDeleteWithCaps(nullptr);
}

bool MicTestApp::start_mic(void)
{
    if (s_mic_task) return true;

    s_closing = false;
    s_running = false;
    s_level_pct_f = 0.0f;
    s_peak_pct = 0;
    s_raw_peak = 0;
    s_raw_peak_slot0 = 0;
    s_raw_peak_slot1 = 0;
    s_rms_x10 = 0;
    s_selected_slot = 0;
    s_selected_shift = 16;
    s_sample_reads = 0;
    s_wave_write = 0;
    memset(s_wave_history, 0, sizeof(s_wave_history));
    set_state("Starting");

    BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
        mic_task, "mic_test", MIC_TASK_STACK, nullptr, MIC_TASK_PRIORITY, &s_mic_task, 0,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
        set_state("Task failed");
        ESP_LOGE(TAG, "Failed to create mic task");
        return false;
    }
    return true;
}

void MicTestApp::stop_mic(void)
{
    if (!s_mic_task) {
        // Ensure I2S is released even if task was force-deleted earlier
        if (s_rx) audio_deinit_rx();
        return;
    }
    s_closing = true;
    // Wait up to 300ms for the mic task to exit on its own.
    for (int i = 0; i < 30 && s_mic_task; i++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (s_mic_task) {
        ESP_LOGW(TAG, "Mic task still running; force delete and clean up I2S");
        vTaskDelete(s_mic_task);
        s_mic_task = nullptr;
        s_running = false;
    }
    // Always release I2S RX, even if the task self-cleaned.
    if (s_rx) {
        audio_deinit_rx();
    }
}

void MicTestApp::cleanup_ui(void)
{
    if (s_ui_timer) {
        lv_timer_del(s_ui_timer);
        s_ui_timer = nullptr;
    }
    s_root = nullptr;
    s_state_lbl = nullptr;
    s_level_lbl = nullptr;
    s_peak_lbl = nullptr;
    s_wave_box = nullptr;
    s_bar = nullptr;
    for (int i = 0; i < NUM_BARS; i++) {
        s_bars[i] = nullptr;
    }
}

void MicTestApp::ui_update_cb(lv_timer_t *t)
{
    (void)t;
    // Use peak for display to make it more "stable" but reactive
    float level_f = s_level_pct_f;
    int level = (int)level_f;

    if (s_state_lbl) {
        lv_label_set_text(s_state_lbl, s_state);
    }
    if (s_level_lbl) {
        lv_label_set_text_fmt(s_level_lbl, "%.3f%%", level_f);
    }
    if (s_bar) {
        lv_bar_set_value(s_bar, level, LV_ANIM_OFF); // Disable internal animation for zero lag
        if (level > 80) lv_obj_set_style_bg_color(s_bar, lv_color_hex(0xFF4B4B), LV_PART_INDICATOR);
        else if (level > 50) lv_obj_set_style_bg_color(s_bar, lv_color_hex(0xFFCA5F), LV_PART_INDICATOR);
        else lv_obj_set_style_bg_color(s_bar, lv_color_hex(0x00FF90), LV_PART_INDICATOR);
    }
    if (s_history_chart && s_history_ser) {
        lv_chart_set_next_value(s_history_chart, s_history_ser, level);
    }

    if (s_bars[0]) {
        int write = s_wave_write;
        static int last_h[NUM_BARS] = {0};
        
        for (int i = 0; i < NUM_BARS; i++) {
            int dist_from_center = abs(i - (NUM_BARS / 2));
            int src_idx = (write + (dist_from_center * MIC_WAVE_POINTS / BARS_PER_SIDE)) % MIC_WAVE_POINTS;
            int val = abs(s_wave_history[src_idx]);

            // High sensitivity scaling
            int target_h = (val * 100) / 100;
            
            float sensitivity = 1.0f + (0.8f * (float)(BARS_PER_SIDE - dist_from_center) / BARS_PER_SIDE);
            target_h = (int)(target_h * sensitivity);

            // Faster falloff for sharper rhythm
            if (target_h < last_h[i]) {
                target_h = last_h[i] - 15; 
            }
            if (target_h < 4) target_h = 4;
            if (target_h > 96) target_h = 96;
            last_h[i] = target_h;

            lv_obj_set_height(s_bars[i], target_h);
            lv_obj_set_y(s_bars[i], 50 - (target_h / 2));

            // Dynamic Gradient Color based on distance from center
            // Center is Hot (Pink/Red), Edges are Cool (Cyan/Blue)
            int hue_shift = (dist_from_center * 255) / BARS_PER_SIDE;
            if (target_h > 100) {
                lv_obj_set_style_bg_color(s_bars[i], lv_color_hex(0xFF3030), 0); // Red alert
                lv_obj_set_style_shadow_color(s_bars[i], lv_color_hex(0xFF3030), 0);
            } else {
                // Blend Color: 0 (Center) -> Cyan, 1 (Edge) -> Blue/Purple
                lv_color_t c = lv_color_mix(lv_color_hex(0x00F0FF), lv_color_hex(0xAD00FF), hue_shift);
                lv_obj_set_style_bg_color(s_bars[i], c, 0);
                lv_obj_set_style_shadow_color(s_bars[i], c, 0);
            }
            lv_obj_set_style_shadow_width(s_bars[i], target_h / 10 + 2, 0);
        }
    }
}

void MicTestApp::build_ui(lv_obj_t *scr)
{
    s_root = lv_obj_create(scr);
    lv_obj_set_size(s_root, 466, 466);
    lv_obj_center(s_root);
    lv_obj_set_style_bg_color(s_root, lv_color_hex(0x08131A), 0);
    lv_obj_set_style_bg_opa(s_root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_root, 0, 0);
    lv_obj_set_style_pad_all(s_root, 0, 0);
    lv_obj_clear_flag(s_root, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *panel = lv_obj_create(s_root);
    lv_obj_set_size(panel, MIC_SAFE_W, MIC_SAFE_H);
    lv_obj_set_pos(panel, MIC_SAFE_X, MIC_SAFE_Y);
    lv_obj_set_style_radius(panel, 26, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x10242D), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(panel, 1, 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(0x23515E), 0);
    lv_obj_set_style_pad_all(panel, 16, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(panel);
    lv_label_set_text(title, "Mic Test");
    lv_obj_set_style_text_color(title, lv_color_hex(0xEAF7F6), 0);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 0, 0);

    s_state_lbl = lv_label_create(panel);
    lv_label_set_text(s_state_lbl, "Starting");
    lv_obj_set_style_text_color(s_state_lbl, lv_color_hex(0x83AAB0), 0);
    lv_obj_set_style_text_font(s_state_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align(s_state_lbl, LV_ALIGN_TOP_RIGHT, 0, 5);

    s_level_lbl = lv_label_create(panel);
    lv_label_set_text(s_level_lbl, "0%");
    lv_obj_set_style_text_color(s_level_lbl, lv_color_hex(0x7CF7C8), 0);
    lv_obj_set_style_text_font(s_level_lbl, &lv_font_montserrat_48, 0);
    lv_obj_align(s_level_lbl, LV_ALIGN_TOP_MID, 0, 44);

    s_wave_box = lv_obj_create(panel);
    lv_obj_set_size(s_wave_box, 290, 100);
    lv_obj_align(s_wave_box, LV_ALIGN_TOP_MID, 0, 100);
    lv_obj_set_style_bg_color(s_wave_box, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_wave_box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_wave_box, 0, 0);
    lv_obj_set_style_radius(s_wave_box, 12, 0);
    lv_obj_set_style_pad_all(s_wave_box, 0, 0);
    lv_obj_clear_flag(s_wave_box, LV_OBJ_FLAG_SCROLLABLE);

    // Create Rhythm/Pickup Lamp style bars (Symmetric from center)
    int total_w = 280;
    int gap = 4;
    int bar_w = (total_w - (NUM_BARS - 1) * gap) / NUM_BARS;
    if (bar_w < 6) bar_w = 6;

    for (int i = 0; i < NUM_BARS; i++) {
        s_bars[i] = lv_obj_create(s_wave_box);
        lv_obj_set_size(s_bars[i], bar_w, 4);
        int x_pos = (290 - (NUM_BARS * bar_w + (NUM_BARS - 1) * gap)) / 2 + i * (bar_w + gap);
        lv_obj_set_pos(s_bars[i], x_pos, 48); 
        
        lv_obj_set_style_bg_color(s_bars[i], lv_color_hex(0x00FFD5), 0);
        lv_obj_set_style_bg_opa(s_bars[i], LV_OPA_COVER, 0);
        lv_obj_set_style_bg_grad_color(s_bars[i], lv_color_hex(0xFF00FF), 0);
        lv_obj_set_style_bg_grad_dir(s_bars[i], LV_GRAD_DIR_VER, 0);
        lv_obj_set_style_border_width(s_bars[i], 0, 0);
        lv_obj_set_style_radius(s_bars[i], 4, 0);
        lv_obj_clear_flag(s_bars[i], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_shadow_width(s_bars[i], 10, 0);
        lv_obj_set_style_shadow_color(s_bars[i], lv_color_hex(0x00FFD5), 0);
        lv_obj_set_style_shadow_opa(s_bars[i], LV_OPA_40, 0);
    }

    // Create History Chart (Bottom)
    s_history_chart = lv_chart_create(panel);
    lv_obj_set_size(s_history_chart, 290, 80);
    lv_obj_align(s_history_chart, LV_ALIGN_BOTTOM_MID, 0, -60);
    lv_chart_set_type(s_history_chart, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(s_history_chart, MIC_WAVE_POINTS);
    lv_chart_set_range(s_history_chart, LV_CHART_AXIS_PRIMARY_Y, 0, 100);
    lv_obj_set_style_bg_color(s_history_chart, lv_color_hex(0x051015), 0);
    lv_obj_set_style_border_width(s_history_chart, 1, 0);
    lv_obj_set_style_border_color(s_history_chart, lv_color_hex(0x1A3740), 0);
    lv_obj_set_style_size(s_history_chart, 0, 0, LV_PART_INDICATOR); // Hide points
    s_history_ser = lv_chart_add_series(s_history_chart, lv_color_hex(0xFFCA5F), LV_CHART_AXIS_PRIMARY_Y);
    for(int i=0; i<MIC_WAVE_POINTS; i++) lv_chart_set_next_value(s_history_chart, s_history_ser, 0);

    s_bar = lv_bar_create(panel);
    lv_obj_set_size(s_bar, 286, 16);
    lv_obj_align(s_bar, LV_ALIGN_BOTTOM_MID, 0, -32);
    lv_bar_set_range(s_bar, 0, 100);
    lv_bar_set_value(s_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(0x1A3740), LV_PART_MAIN);
    // Use a gradient for the indicator: Green -> Yellow -> Red
    lv_obj_set_style_bg_color(s_bar, lv_color_hex(0x00FF90), LV_PART_INDICATOR); 
    lv_obj_set_style_radius(s_bar, 4, LV_PART_MAIN);
    lv_obj_set_style_radius(s_bar, 4, LV_PART_INDICATOR);

    s_peak_lbl = lv_label_create(panel);
    lv_label_set_text(s_peak_lbl, "S0 >>16  R0 0  R1 0");
    lv_obj_set_style_text_color(s_peak_lbl, lv_color_hex(0x8CB8BC), 0);
    lv_obj_set_style_text_font(s_peak_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align(s_peak_lbl, LV_ALIGN_BOTTOM_MID, 0, -6);

    ui_update_cb(nullptr);
}

MicTestApp::MicTestApp()
    : ESP_Brookesia_PhoneApp("Mic Test", &app_icon_decibel, true, false, false)
{
}

bool MicTestApp::run(void)
{
    ESP_LOGI(TAG, "run");
    build_ui(lv_scr_act());
    if (s_ui_timer) {
        lv_timer_del(s_ui_timer);
        s_ui_timer = nullptr;
    }
    s_ui_timer = lv_timer_create(ui_update_cb, MIC_UI_PERIOD_MS, nullptr);
    start_mic();
    return true;
}

bool MicTestApp::pause(void)
{
    ESP_LOGI(TAG, "pause");
    if (s_ui_timer) {
        lv_timer_del(s_ui_timer);
        s_ui_timer = nullptr;
    }
    stop_mic();
    return true;
}

bool MicTestApp::resume(void)
{
    ESP_LOGI(TAG, "resume");
    if (!s_root) {
        build_ui(lv_scr_act());
    }
    if (!s_ui_timer) {
        s_ui_timer = lv_timer_create(ui_update_cb, MIC_UI_PERIOD_MS, nullptr);
    }
    start_mic();
    return true;
}

bool MicTestApp::close(void)
{
    ESP_LOGI(TAG, "close");
    cleanup_ui();
    stop_mic();
    return true;
}

bool MicTestApp::back(void)
{
    ESP_LOGI(TAG, "back");
    cleanup_ui();
    stop_mic();
    notifyCoreClosed();
    return true;
}
