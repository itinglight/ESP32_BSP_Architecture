#include "hearing_aid_app.hpp"
#include "system_api.hpp"
#include "app_icons.hpp"
#include "audio_resource.hpp"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"

#define HA_I2S_TX_DIN_PIN      ((gpio_num_t)7)
#define HA_I2S_TX_BCLK_PIN     ((gpio_num_t)15)
#define HA_I2S_TX_LRCK_PIN     ((gpio_num_t)16)
#define HA_I2S_RX_SCK_PIN      ((gpio_num_t)5)
#define HA_I2S_RX_SD_PIN       ((gpio_num_t)6)
#define HA_I2S_RX_WS_PIN       ((gpio_num_t)4)

#define HA_SAMPLE_RATE         16000
#define HA_TX_BITS             ((i2s_data_bit_width_t)16)
#define HA_RX_BITS             I2S_DATA_BIT_WIDTH_32BIT
#define HA_RX_MODE             I2S_SLOT_MODE_STEREO
#define HA_CHUNK_SAMPLES       256
#define HA_TASK_STACK          (6 * 1024)
#define HA_SILENCE_SAMPLES     2048

static const char *TAG = "HearingAidApp";

static i2s_chan_handle_t s_tx = nullptr;
static i2s_chan_handle_t s_rx = nullptr;
static TaskHandle_t s_audio_task = nullptr;
static lv_timer_t *s_ui_timer = nullptr;

static volatile bool s_running = false;
static volatile bool s_closing = false;
static volatile uint32_t s_last_peak = 0;
static volatile uint32_t s_last_gain_x10 = 0;
static char s_state[64] = "State: Stopped";

static lv_obj_t *s_state_lbl = nullptr;
static lv_obj_t *s_gain_lbl = nullptr;
static lv_obj_t *s_peak_lbl = nullptr;
static lv_obj_t *s_hint_lbl = nullptr;
static lv_obj_t *s_vol_lbl = nullptr;

static int16_t s_silence_buf[HA_SILENCE_SAMPLES] = {};

static void set_state(const char *state)
{
    if (!state) state = "State: --";
    strlcpy(s_state, state, sizeof(s_state));
    ESP_LOGI(TAG, "%s", s_state);
}

static void audio_tx_stop(void)
{
    if (!s_tx) return;
    size_t bw = 0;
    esp_err_t err = i2s_channel_write(s_tx, s_silence_buf, sizeof(s_silence_buf), &bw, pdMS_TO_TICKS(80));
    if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
        ESP_LOGW(TAG, "silence write failed: %s", esp_err_to_name(err));
    }
    err = i2s_channel_disable(s_tx);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "TX disable failed: %s", esp_err_to_name(err));
    }
}

static void audio_tx_start(void)
{
    if (!s_tx) return;
    esp_err_t err = i2s_channel_enable(s_tx);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "TX enable failed: %s", esp_err_to_name(err));
    }
}

static void audio_init_tx(void)
{
    if (s_tx) return;
    i2s_chan_config_t cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    cfg.dma_desc_num = 2;
    cfg.dma_frame_num = 64;
    i2s_new_channel(&cfg, &s_tx, nullptr);
    i2s_std_config_t tx = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(HA_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(HA_TX_BITS, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = HA_I2S_TX_BCLK_PIN,
            .ws = HA_I2S_TX_LRCK_PIN,
            .dout = HA_I2S_TX_DIN_PIN,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {},
        },
    };
    i2s_channel_init_std_mode(s_tx, &tx);
    i2s_channel_enable(s_tx);
    audio_tx_stop();
    ESP_LOGI(TAG, "I2S TX ready");
}

static void audio_init_rx(void)
{
    if (s_rx) return;
    i2s_chan_config_t cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    cfg.dma_desc_num = 2;
    cfg.dma_frame_num = 64;
    i2s_new_channel(&cfg, nullptr, &s_rx);
    i2s_std_config_t rx = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(HA_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(HA_RX_BITS, HA_RX_MODE),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = HA_I2S_RX_SCK_PIN,
            .ws = HA_I2S_RX_WS_PIN,
            .dout = I2S_GPIO_UNUSED,
            .din = HA_I2S_RX_SD_PIN,
            .invert_flags = {},
        },
    };
    i2s_channel_init_std_mode(s_rx, &rx);
    i2s_channel_enable(s_rx);
    ESP_LOGI(TAG, "I2S RX ready");
}

static void audio_deinit(void)
{
    if (s_tx) {
        i2s_channel_disable(s_tx);
        i2s_del_channel(s_tx);
        s_tx = nullptr;
    }
    if (s_rx) {
        i2s_channel_disable(s_rx);
        i2s_del_channel(s_rx);
        s_rx = nullptr;
    }
    audio_resource_release(TAG, AUDIO_RESOURCE_TX_RX);
}

void HearingAidApp::audio_task(void *arg)
{
    (void)arg;
    s_audio_task = xTaskGetCurrentTaskHandle();

    int32_t *in = (int32_t *)heap_caps_malloc(HA_CHUNK_SAMPLES * sizeof(int32_t),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!in) in = (int32_t *)malloc(HA_CHUNK_SAMPLES * sizeof(int32_t));
    int16_t *out = (int16_t *)heap_caps_malloc(HA_CHUNK_SAMPLES * sizeof(int16_t),
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out) out = (int16_t *)malloc(HA_CHUNK_SAMPLES * sizeof(int16_t));
    if (!in || !out) {
        free(in);
        free(out);
        set_state("State: Buffer failed");
        s_running = false;
        s_audio_task = nullptr;
        vTaskDeleteWithCaps(nullptr);
        return;
    }

    if (!audio_resource_acquire(TAG, AUDIO_RESOURCE_TX_RX, 200)) {
        free(in);
        free(out);
        set_state("State: Audio busy");
        s_running = false;
        s_audio_task = nullptr;
        vTaskDeleteWithCaps(nullptr);
        return;
    }
    audio_init_tx();
    audio_init_rx();
    audio_tx_start();
    s_running = true;
    set_state("State: Listening");

    while (!s_closing) {
        size_t br = 0;
        esp_err_t err = i2s_channel_read(s_rx, in, HA_CHUNK_SAMPLES * sizeof(int32_t), &br, pdMS_TO_TICKS(50));
        if (err != ESP_OK) {
            if (err != ESP_ERR_TIMEOUT) {
                ESP_LOGW(TAG, "I2S RX read failed: %s", esp_err_to_name(err));
            }
            continue;
        }
        if (!br) continue;

        size_t n = br / sizeof(int32_t);
        float gain = 2.0f + 6.0f * ((float)sys_get_volume() / 100.0f);
        uint32_t peak = 0;
        size_t out_samples = 0;

        for (size_t i = 1; i < n; i += 2) {
            int32_t raw = (int32_t)(in[i] >> 16);
            int32_t abs_raw = raw < 0 ? -raw : raw;
            if ((uint32_t)abs_raw > peak) peak = (uint32_t)abs_raw;

            if (abs_raw < 120) raw = 0;
            int32_t amp = (int32_t)((float)raw * gain);
            if (amp > 32767) amp = 32767;
            if (amp < -32768) amp = -32768;

            out[out_samples++] = (int16_t)amp;
            out[out_samples++] = (int16_t)amp;
        }

        s_last_peak = peak;
        s_last_gain_x10 = (uint32_t)(gain * 10.0f);

        if (out_samples > 0) {
            size_t bw = 0;
            err = i2s_channel_write(s_tx, out, out_samples * sizeof(int16_t), &bw, pdMS_TO_TICKS(50));
            if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
                ESP_LOGW(TAG, "I2S TX write failed: %s", esp_err_to_name(err));
            }
        }
    }

    audio_tx_stop();
    audio_deinit();
    free(in);
    free(out);
    s_running = false;
    set_state("State: Stopped");
    s_audio_task = nullptr;
    vTaskDeleteWithCaps(nullptr);
}

void HearingAidApp::ui_update_cb(lv_timer_t *t)
{
    (void)t;
    if (s_state_lbl) lv_label_set_text(s_state_lbl, s_state);
    if (s_gain_lbl) {
        lv_label_set_text_fmt(s_gain_lbl, "Gain: %lu.%lux", (unsigned long)(s_last_gain_x10 / 10), (unsigned long)(s_last_gain_x10 % 10));
    }
    if (s_peak_lbl) {
        lv_label_set_text_fmt(s_peak_lbl, "Input peak: %lu", (unsigned long)s_last_peak);
    }
    if (s_vol_lbl) {
        lv_label_set_text_fmt(s_vol_lbl, "Global volume: %d%%", sys_get_volume());
    }
}

void HearingAidApp::build_ui(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x08131A), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, LV_SYMBOL_AUDIO " Hearing Aid");
    lv_obj_set_style_text_color(title, lv_color_white(), 0);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_18, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 32);

    lv_obj_t *card = lv_obj_create(scr);
    lv_obj_set_size(card, 390, 250);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 10);
    lv_obj_set_style_radius(card, 24, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(0x26475A), 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(0x10202B), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(card, 20, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    s_state_lbl = lv_label_create(card);
    lv_obj_set_width(s_state_lbl, lv_pct(100));
    lv_obj_set_style_text_color(s_state_lbl, lv_color_hex(0x8CE0B0), 0);
    lv_obj_set_style_text_font(s_state_lbl, &lv_font_montserrat_18, 0);
    lv_obj_align(s_state_lbl, LV_ALIGN_TOP_LEFT, 0, 0);

    s_gain_lbl = lv_label_create(card);
    lv_obj_set_width(s_gain_lbl, lv_pct(100));
    lv_obj_set_style_text_color(s_gain_lbl, lv_color_hex(0xDCEAF5), 0);
    lv_obj_set_style_text_font(s_gain_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align_to(s_gain_lbl, s_state_lbl, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 18);

    s_peak_lbl = lv_label_create(card);
    lv_obj_set_width(s_peak_lbl, lv_pct(100));
    lv_obj_set_style_text_color(s_peak_lbl, lv_color_hex(0xDCEAF5), 0);
    lv_obj_set_style_text_font(s_peak_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align_to(s_peak_lbl, s_gain_lbl, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 14);

    s_vol_lbl = lv_label_create(card);
    lv_obj_set_width(s_vol_lbl, lv_pct(100));
    lv_obj_set_style_text_color(s_vol_lbl, lv_color_hex(0xF6C86B), 0);
    lv_obj_set_style_text_font(s_vol_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align_to(s_vol_lbl, s_peak_lbl, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 14);

    s_hint_lbl = lv_label_create(card);
    lv_obj_set_width(s_hint_lbl, lv_pct(100));
    lv_label_set_long_mode(s_hint_lbl, LV_LABEL_LONG_WRAP);
    lv_label_set_text(s_hint_lbl, "Live mic monitor with instant amplified playback. Exit stops audio.");
    lv_obj_set_style_text_color(s_hint_lbl, lv_color_hex(0x86A3B7), 0);
    lv_obj_set_style_text_font(s_hint_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align_to(s_hint_lbl, s_vol_lbl, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 18);

    ui_update_cb(nullptr);
}

void HearingAidApp::start_audio_runtime(void)
{
    if (s_audio_task) return;
    s_closing = false;
    if (s_state_lbl && !s_ui_timer) {
        s_ui_timer = lv_timer_create(ui_update_cb, 250, nullptr);
    }
    BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
        audio_task, "hearing_audio", HA_TASK_STACK, nullptr, 5, &s_audio_task, 0,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
        set_state("State: Task failed");
        ESP_LOGE(TAG, "Failed to create audio task");
        s_audio_task = nullptr;
    }
}

void HearingAidApp::stop_audio_runtime(bool clear_ui)
{
    s_closing = true;
    if (s_ui_timer) {
        lv_timer_del(s_ui_timer);
        s_ui_timer = nullptr;
    }

    int wait_ms = 0;
    while (s_audio_task && wait_ms < 1000) {
        vTaskDelay(pdMS_TO_TICKS(20));
        wait_ms += 20;
    }
    if (s_audio_task) {
        audio_tx_stop();
        audio_deinit();
        s_audio_task = nullptr;
    }
    s_running = false;

    if (clear_ui) {
        s_state_lbl = nullptr;
        s_gain_lbl = nullptr;
        s_peak_lbl = nullptr;
        s_hint_lbl = nullptr;
        s_vol_lbl = nullptr;
    }
}

HearingAidApp::HearingAidApp()
    : ESP_Brookesia_PhoneApp("Hearing Aid", &app_icon_hearing, true, false, false)
{
}

bool HearingAidApp::run(void)
{
    ESP_LOGI(TAG, "run");
    s_closing = false;
    s_running = false;
    s_last_peak = 0;
    s_last_gain_x10 = 0;
    set_state("State: Starting");

    build_ui(lv_scr_act());
    start_audio_runtime();
    return true;
}

bool HearingAidApp::back(void)
{
    ESP_LOGI(TAG, "back");
    stop_audio_runtime(true);
    notifyCoreClosed();
    return true;
}

bool HearingAidApp::pause(void)
{
    ESP_LOGI(TAG, "pause");
    stop_audio_runtime(false);
    return true;
}

bool HearingAidApp::resume(void)
{
    ESP_LOGI(TAG, "resume");
    if (!s_state_lbl) {
        build_ui(lv_scr_act());
    }
    set_state("State: Starting");
    start_audio_runtime();
    return true;
}

bool HearingAidApp::close(void)
{
    ESP_LOGI(TAG, "close");
    stop_audio_runtime(true);
    return true;
}
