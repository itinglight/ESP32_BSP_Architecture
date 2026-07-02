/*
 * AudioRecorderApp
 * 录音 / 播放 / 在线 MP3 流 + 音量手势调节
 *
 * 安全区（466×466 圆，半径 233）：
 *   内切矩形约 x=68~398(宽330), y=68~398(高330)
 *   UI 元素全部限制在此范围内
 */

#include "audio_app.hpp"
#include "system_api.hpp"
#include "app_icons.hpp"
#include "audio_resource.hpp"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/idf_additions.h"

#include "esp_log.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "driver/touch_pad.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_http_client.h"
#include "esp_wifi.h"
#include "esp_netif.h"

#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"

/* ---- 引脚 ---- */
#define I2S_TX_DIN_PIN      ((gpio_num_t)7)
#define I2S_TX_BCLK_PIN     ((gpio_num_t)15)
#define I2S_TX_LRCK_PIN     ((gpio_num_t)16)
#define I2S_RX_SCK_PIN      ((gpio_num_t)5)
#define I2S_RX_SD_PIN       ((gpio_num_t)6)
#define I2S_RX_WS_PIN       ((gpio_num_t)4)
#define BTN_WAKE_PIN        ((gpio_num_t)0)
#define BTN_PLAY_PIN        ((gpio_num_t)18)
#define TOUCH_BUTTON_CH     TOUCH_PAD_NUM9
#define TOUCH_SENSITIVITY   0.06f
#define TOUCH_MIN_DELTA     35u

/* ---- 音频参数 ---- */
#define SAMPLE_RATE         16000
#define SAMPLE_BITS         ((i2s_data_bit_width_t)16)
#define RX_SAMPLE_BITS      I2S_DATA_BIT_WIDTH_32BIT
#define RX_SLOT_MODE        I2S_SLOT_MODE_STEREO
#define TX_DMA_DESC_NUM     3
#define TX_DMA_FRAME_NUM    64
#define RX_DMA_DESC_NUM     2
#define RX_DMA_FRAME_NUM    32
#define RECORD_SECONDS      3
#define RECORD_BUF_SIZE     (SAMPLE_RATE * RECORD_SECONDS)

/* ---- 在线 MP3 ---- */
#define TOUCH9_URL          "http://192.168.11.92:8007/videoplayback.mp3"
#define URL_RING_SIZE       (16 * 1024)
#define URL_STREAM_SIZE     (8 * 1024)
#define STREAM_TASK_STACK   (24 * 1024)
#define HTTP_TASK_STACK     (5 * 1024)
#define RECORD_TASK_STACK   (6 * 1024)
#define PLAY_TASK_STACK     (6 * 1024)
#define BTN_TASK_STACK      (6 * 1024)
#define TONE_TASK_STACK     (4 * 1024)
#define INIT_TASK_STACK     (6 * 1024)
#define SILENCE_SAMPLES     2048
#define ENABLE_RECORDER_BRIGHTNESS_SWIPE 0
/* HTTP WAV 下载服务器：关闭可节省约 10KB 内部 RAM（httpd socket 结构）*/
#define ENABLE_HTTP_WAV_SERVER 0

/* ---- 圆形屏安全区 ---- */
#define SAFE_X      68     /* 内切矩形左边界 */
#define SAFE_Y      68     /* 内切矩形上边界 */
#define SAFE_W      330    /* 内切矩形宽度 */
#define SAFE_H      330    /* 内切矩形高度 */

static const char *TAG = "AudioApp";

/* ---- 全局状态 ---- */
static i2s_chan_handle_t  s_tx = nullptr;
static i2s_chan_handle_t  s_rx = nullptr;
static int16_t           *s_rec_buf    = nullptr;
static size_t             s_rec_samples = 0;
static volatile bool      s_recording  = false;
static volatile bool      s_has_rec    = false;
static volatile bool      s_playing    = false;
static volatile bool      s_rec_playing = false;
static volatile bool      s_paused     = false;
static volatile bool      s_app_closing = false;
static volatile bool      s_tx_enabled = false;
static volatile bool      s_gpio9_hit  = false;  /* GPIO9 触摸立即 UI 反馈 */
static volatile bool      s_stream_rate_dirty = false;
static uint32_t           s_touch_base = 0;
static TaskHandle_t       s_init_task  = nullptr;
static TaskHandle_t       s_btn_task   = nullptr;
static TaskHandle_t       s_record_task = nullptr;
static TaskHandle_t       s_play_task = nullptr;
static TaskHandle_t       s_tone_task = nullptr;
static TaskHandle_t       s_stream_task = nullptr;
static TaskHandle_t       s_http_task = nullptr;
static httpd_handle_t     s_http_srv   = nullptr;
static esp_http_client_handle_t s_stream_client = nullptr;
static lv_timer_t        *s_ui_timer   = nullptr;
static lv_timer_t        *s_poll_timer = nullptr;  /* 触摸轮询定时器（退出时删除）*/

/* ---- LVGL 控件 ---- */
static lv_obj_t *s_status_lbl  = nullptr;
static lv_obj_t *s_bri_lbl     = nullptr;
static lv_obj_t *s_vol_lbl     = nullptr;
static lv_obj_t *s_wifi_lbl    = nullptr;
static char      s_stream_msg[64] = "Idle";
static int64_t   s_touch9_last_us = 0;
static int64_t   s_touch9_debug_last_us = 0;
static uint32_t  s_last_http_bytes = 0;
static uint32_t  s_last_mp3_frames = 0;
static int32_t   s_stream_volume_x100 = 0;
EXT_RAM_BSS_ATTR static int16_t s_silence_buf[SILENCE_SAMPLES] = {};

static void release_record_buffer_if_idle(void)
{
    if (s_rec_buf && !s_recording && !s_playing && !s_has_rec) {
        free(s_rec_buf);
        s_rec_buf = nullptr;
        ESP_LOGI(TAG, "Record buffer released");
    }
}

static bool ensure_record_buffer(void)
{
    if (s_rec_buf) return true;
    size_t bytes = RECORD_BUF_SIZE * sizeof(int16_t);
    s_rec_buf = (int16_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_rec_buf) s_rec_buf = (int16_t *)malloc(bytes);
    if (!s_rec_buf) {
        ESP_LOGE(TAG, "Record buffer alloc failed: %u B", (unsigned)bytes);
        return false;
    }
    ESP_LOGI(TAG, "Record buffer ready, buf=%u B", (unsigned)bytes);
    return true;
}

static void set_stream_msg(const char *msg)
{
    if (!msg) msg = "Idle";
    strlcpy(s_stream_msg, msg, sizeof(s_stream_msg));
    ESP_LOGI(TAG, "Stream state: %s", s_stream_msg);
}

static void log_heap_state(const char *stage)
{
    ESP_LOGI(TAG, "%s heap: free=%u largest=%u internal=%u dma=%u",
             stage ? stage : "heap",
             (unsigned)esp_get_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
}

static void log_pcm_stats(const char *stage, const int16_t *samples, size_t count)
{
    if (!samples || count == 0) {
        ESP_LOGW(TAG, "%s PCM stats: empty", stage ? stage : "PCM");
        return;
    }
    int16_t min_v = 32767;
    int16_t max_v = -32768;
    int32_t peak = 0;
    int64_t abs_sum = 0;
    size_t zero_count = 0;
    for (size_t i = 0; i < count; i++) {
        int16_t v = samples[i];
        int32_t av = (v < 0) ? -(int32_t)v : (int32_t)v;
        if (v < min_v) min_v = v;
        if (v > max_v) max_v = v;
        if (av > peak) peak = av;
        if (v == 0) zero_count++;
        abs_sum += av;
    }
    ESP_LOGI(TAG, "%s PCM stats: samples=%u min=%d max=%d peak=%ld avg_abs=%ld zero=%u/%u",
             stage ? stage : "PCM",
             (unsigned)count, (int)min_v, (int)max_v,
             (long)peak, (long)(abs_sum / (int64_t)count),
             (unsigned)zero_count, (unsigned)count);
}

static void i2s_set_rate(uint32_t rate);

/* ================================================================
 *  I2S
 * ================================================================ */
static bool audio_init_tx(void)
{
    if (s_tx) return true;
    i2s_chan_config_t cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    cfg.dma_desc_num = TX_DMA_DESC_NUM;
    cfg.dma_frame_num = TX_DMA_FRAME_NUM;
    esp_err_t err = i2s_new_channel(&cfg, &s_tx, nullptr);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2S TX new channel failed: %s", esp_err_to_name(err));
        s_tx = nullptr;
        return false;
    }
    i2s_std_config_t tx = {
        .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(SAMPLE_BITS, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = { .mclk = I2S_GPIO_UNUSED,
                      .bclk = I2S_TX_BCLK_PIN, .ws = I2S_TX_LRCK_PIN,
                      .dout = I2S_TX_DIN_PIN,  .din = I2S_GPIO_UNUSED,
                      .invert_flags = {} }
    };
    err = i2s_channel_init_std_mode(s_tx, &tx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2S TX init failed: %s", esp_err_to_name(err));
        i2s_del_channel(s_tx);
        s_tx = nullptr;
        return false;
    }
    err = i2s_channel_enable(s_tx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2S TX enable failed: %s", esp_err_to_name(err));
        i2s_del_channel(s_tx);
        s_tx = nullptr;
        return false;
    }
    ESP_LOGI(TAG, "I2S TX ready");
    s_tx_enabled = true;
    return true;
}

static bool audio_tx_start(void)
{
    if (!s_tx) {
        ESP_LOGE(TAG, "I2S TX start failed: channel is null");
        return false;
    }
    esp_err_t err = i2s_channel_enable(s_tx);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "I2S TX enable failed: %s", esp_err_to_name(err));
        return false;
    }
    s_tx_enabled = true;
    return true;
}

static void audio_tx_stop(void)
{
    if (!s_tx) return;
    if (!s_tx_enabled) {
        return;
    }
    size_t bw = 0;
    esp_err_t err = i2s_channel_write(s_tx, s_silence_buf, sizeof(s_silence_buf), &bw, pdMS_TO_TICKS(80));
    if (err != ESP_OK && err != ESP_ERR_TIMEOUT && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "I2S TX silence write failed: %s", esp_err_to_name(err));
    }
    err = i2s_channel_disable(s_tx);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "I2S TX disable failed: %s", esp_err_to_name(err));
    } else {
        s_tx_enabled = false;
        ESP_LOGI(TAG, "I2S TX muted");
    }
}

static void audio_init_rx(void)
{
    if (s_rx) {
        ESP_LOGI(TAG, "I2S RX already ready");
        return;
    }
    i2s_chan_config_t cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    cfg.dma_desc_num = RX_DMA_DESC_NUM;
    cfg.dma_frame_num = RX_DMA_FRAME_NUM;
    esp_err_t err = i2s_new_channel(&cfg, nullptr, &s_rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2S RX new channel failed: %s", esp_err_to_name(err));
        s_rx = nullptr;
        return;
    }
    i2s_std_config_t rx = {
        .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(RX_SAMPLE_BITS, RX_SLOT_MODE),
        .gpio_cfg = { .mclk = I2S_GPIO_UNUSED,
                      .bclk = I2S_RX_SCK_PIN, .ws = I2S_RX_WS_PIN,
                      .dout = I2S_GPIO_UNUSED, .din = I2S_RX_SD_PIN,
                      .invert_flags = {} }
    };
    err = i2s_channel_init_std_mode(s_rx, &rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2S RX init failed: %s", esp_err_to_name(err));
        i2s_del_channel(s_rx);
        s_rx = nullptr;
        return;
    }
    err = i2s_channel_enable(s_rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "I2S RX enable failed: %s", esp_err_to_name(err));
        i2s_del_channel(s_rx);
        s_rx = nullptr;
        return;
    }
    ESP_LOGI(TAG, "I2S RX ready: rate=%d bits=%d slot=%s bclk=%d ws=%d din=%d dma=%dx%d",
             SAMPLE_RATE, (int)RX_SAMPLE_BITS,
             RX_SLOT_MODE == I2S_SLOT_MODE_STEREO ? "stereo" : "mono",
             (int)I2S_RX_SCK_PIN, (int)I2S_RX_WS_PIN, (int)I2S_RX_SD_PIN,
             RX_DMA_DESC_NUM, RX_DMA_FRAME_NUM);
}

static void audio_deinit_rx(void)
{
    if (s_rx) {
        i2s_channel_disable(s_rx);
        i2s_del_channel(s_rx);
        s_rx = nullptr;
        ESP_LOGI(TAG, "I2S RX released");
    }
}

static void audio_deinit(void)
{
    if (s_tx) { i2s_channel_disable(s_tx); i2s_del_channel(s_tx); s_tx = nullptr; }
    audio_deinit_rx();
    audio_resource_release(TAG, AUDIO_RESOURCE_TX_RX);
    free(s_rec_buf); s_rec_buf = nullptr;
    s_has_rec = false;
    s_rec_samples = 0;
}

/* ================================================================
 *  电容触摸 GPIO9
 * ================================================================ */
static uint32_t touch9_abs_delta(uint32_t a, uint32_t b)
{
    return a > b ? a - b : b - a;
}

static uint32_t touch9_threshold(void)
{
    uint32_t threshold = (uint32_t)(s_touch_base * TOUCH_SENSITIVITY);
    return threshold > TOUCH_MIN_DELTA ? threshold : TOUCH_MIN_DELTA;
}

static bool touch9_init(void)
{
    esp_err_t err = touch_pad_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "Touch9 init failed: %s", esp_err_to_name(err));
        s_touch_base = 0;
        return false;
    }
    err = touch_pad_config(TOUCH_BUTTON_CH);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Touch9 config failed: %s", esp_err_to_name(err));
        s_touch_base = 0;
        return false;
    }
    touch_pad_denoise_t dn = { TOUCH_PAD_DENOISE_BIT4, TOUCH_PAD_DENOISE_CAP_L4 };
    touch_pad_denoise_set_config(&dn);
    touch_pad_denoise_enable();
    touch_pad_set_fsm_mode(TOUCH_FSM_MODE_TIMER);
    touch_pad_fsm_start();
    vTaskDelay(pdMS_TO_TICKS(180));

    uint64_t sum = 0;
    uint32_t min_v = UINT32_MAX;
    uint32_t max_v = 0;
    int count = 0;
    for (int r = 0; r < 16; r++) {
        uint32_t raw = 0;
        err = touch_pad_read_raw_data(TOUCH_BUTTON_CH, &raw);
        if (err == ESP_OK && raw > 0) {
            sum += raw;
            if (raw < min_v) min_v = raw;
            if (raw > max_v) max_v = raw;
            count++;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    s_touch_base = count > 0 ? (uint32_t)(sum / (uint32_t)count) : 0;
    if (!s_touch_base) {
        ESP_LOGW(TAG, "Touch9 raw baseline unavailable; GPIO9 stream disabled");
        return false;
    }
    touch_pad_set_thresh(TOUCH_BUTTON_CH, touch9_threshold());
    ESP_LOGI(TAG, "Touch9 raw base=%lu min=%lu max=%lu samples=%d thresh=%lu",
             (unsigned long)s_touch_base,
             (unsigned long)min_v,
             (unsigned long)max_v,
             count,
             (unsigned long)touch9_threshold());
    return true;
}

static bool touch9_pressed(void)
{
    if (!s_touch_base) return false;
    uint32_t v = 0;
    touch_pad_read_raw_data(TOUCH_BUTTON_CH, &v);
    uint32_t diff = touch9_abs_delta(v, s_touch_base);
    uint32_t threshold = touch9_threshold();
    int64_t now = esp_timer_get_time();
    if (now - s_touch9_debug_last_us > 2000 * 1000) {
        s_touch9_debug_last_us = now;
        ESP_LOGI(TAG, "Touch9 raw=%lu base=%lu diff=%lu thresh=%lu",
                 (unsigned long)v, (unsigned long)s_touch_base,
                 (unsigned long)diff, (unsigned long)threshold);
    }
    return diff > threshold;
}

/* ================================================================
 *  功放 / 扬声器 1kHz 自检音
 * ================================================================ */
static void amp_test_tone_task(void *arg)
{
    const char *source = (const char *)arg;
    s_tone_task = xTaskGetCurrentTaskHandle();
    ESP_LOGI(TAG, "Amp test tone requested: source=%s tx=%p tx_enabled=%d volume=%d%%",
             source ? source : "manual", s_tx, (int)s_tx_enabled, sys_get_volume());

    if (s_recording || s_rec_playing || s_playing || s_app_closing) {
        ESP_LOGW(TAG, "Amp test tone skipped: recording=%d rec_playing=%d playing=%d closing=%d",
                 (int)s_recording, (int)s_rec_playing, (int)s_playing, (int)s_app_closing);
        s_tone_task = nullptr;
        vTaskDeleteWithCaps(nullptr);
        return;
    }
    if (!audio_tx_start()) {
        ESP_LOGE(TAG, "Amp test tone failed: I2S TX could not start");
        set_stream_msg("Tone TX fail");
        s_tone_task = nullptr;
        vTaskDeleteWithCaps(nullptr);
        return;
    }

    i2s_set_rate(SAMPLE_RATE);
    set_stream_msg("Amp test 1kHz");

    const int tone_hz = 1000;
    const int duration_ms = 1000;
    const size_t chunk_samples = 256;
    const size_t total_samples = (SAMPLE_RATE * duration_ms) / 1000;
    int16_t *out = (int16_t *)heap_caps_malloc(chunk_samples * 2 * sizeof(int16_t),
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out) out = (int16_t *)malloc(chunk_samples * 2 * sizeof(int16_t));
    if (!out) {
        ESP_LOGE(TAG, "Amp test tone OOM");
        audio_tx_stop();
        s_tone_task = nullptr;
        vTaskDeleteWithCaps(nullptr);
        return;
    }

    float amp = 12000.0f * ((float)sys_get_volume() / 100.0f);
    if (amp < 1200.0f) amp = 1200.0f;
    size_t sent_samples = 0;
    size_t total_written = 0;
    size_t chunks = 0;
    while (sent_samples < total_samples && !s_app_closing && !s_recording && !s_playing) {
        size_t n = total_samples - sent_samples;
        if (n > chunk_samples) n = chunk_samples;
        for (size_t i = 0; i < n; i++) {
            float phase = 2.0f * 3.1415926f * (float)tone_hz *
                          (float)(sent_samples + i) / (float)SAMPLE_RATE;
            int16_t sample = (int16_t)(sinf(phase) * amp);
            out[i * 2] = sample;
            out[i * 2 + 1] = sample;
        }

        size_t bw = 0;
        esp_err_t wr = i2s_channel_write(s_tx, out, n * 2 * sizeof(int16_t), &bw, portMAX_DELAY);
        if (wr != ESP_OK) {
            ESP_LOGE(TAG, "Amp test tone I2S write failed: %s", esp_err_to_name(wr));
            break;
        }
        chunks++;
        total_written += bw;
        if (chunks == 1) {
            log_pcm_stats("Amp test first TX chunk", out, n * 2);
            ESP_LOGI(TAG, "Amp test first write ok: bytes=%u", (unsigned)bw);
        }
        sent_samples += n;
    }

    free(out);
    audio_tx_stop();
    ESP_LOGI(TAG, "Amp test tone done: hz=%d duration=%dms samples=%u chunks=%u bytes=%u",
             tone_hz, duration_ms, (unsigned)sent_samples,
             (unsigned)chunks, (unsigned)total_written);
    if (!s_app_closing && !s_has_rec) set_stream_msg("Idle");
    if (!s_app_closing && s_has_rec) set_stream_msg("Ready (rec)");
    s_tone_task = nullptr;
    vTaskDeleteWithCaps(nullptr);
}

static bool start_amp_test_tone(const char *source)
{
    if (!s_tx) {
        ESP_LOGW(TAG, "%s ignored: audio TX not ready yet", source ? source : "Tone");
        set_stream_msg(s_init_task ? "Audio starting" : "Audio not ready");
        return false;
    }
    if (s_tone_task) {
        ESP_LOGW(TAG, "%s ignored: amp test already running", source ? source : "Tone");
        return false;
    }
    BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
        amp_test_tone_task, "amp_tone", TONE_TASK_STACK, (void *)source, 5,
        &s_tone_task, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
        s_tone_task = nullptr;
        ESP_LOGE(TAG, "%s failed to create amp test tone task", source ? source : "Tone");
        log_heap_state("tone task create failed");
        return false;
    }
    return true;
}

/* ================================================================
 *  播放录音
 * ================================================================ */
static void play_rec_task(void *arg)
{
    s_play_task = xTaskGetCurrentTaskHandle();
    ESP_LOGI(TAG, "Record playback requested: has_rec=%d buf=%p samples=%u tx=%p tx_enabled=%d volume=%d%%",
             (int)s_has_rec, s_rec_buf, (unsigned)s_rec_samples,
             s_tx, (int)s_tx_enabled, sys_get_volume());
    if (!s_has_rec || !s_rec_buf || !s_rec_samples || s_rec_playing) {
        ESP_LOGW(TAG, "Record playback blocked: has_rec=%d buf=%p samples=%u rec_playing=%d",
                 (int)s_has_rec, s_rec_buf, (unsigned)s_rec_samples, (int)s_rec_playing);
        s_play_task = nullptr;
        vTaskDeleteWithCaps(nullptr); return;
    }
    s_rec_playing = true;
    set_stream_msg("Playing record");
    if (s_stream_task && s_paused) {
        i2s_set_rate(SAMPLE_RATE);
        s_stream_rate_dirty = true;
    }
    if (!audio_tx_start()) {
        s_rec_playing = false;
        set_stream_msg("Play TX fail");
        ESP_LOGE(TAG, "Record playback failed: I2S TX could not start");
        s_play_task = nullptr;
        vTaskDeleteWithCaps(nullptr);
        return;
    }
    int16_t *out = (int16_t *)heap_caps_malloc(1024 * 2 * sizeof(int16_t),
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out) out = (int16_t *)malloc(1024 * 2 * sizeof(int16_t));
    if (!out) { s_rec_playing = false; s_play_task = nullptr; vTaskDeleteWithCaps(nullptr); return; }

    int16_t peak = 1;
    for (size_t i = 0; i < s_rec_samples; i++) {
        int16_t v = s_rec_buf[i] < 0 ? -s_rec_buf[i] : s_rec_buf[i];
        if (v > peak) peak = v;
    }
    log_pcm_stats("Record playback input", s_rec_buf, s_rec_samples);
    float gain = (32767.f * 0.9f) / (float)peak;
    if (gain > 64.f) gain = 64.f;
    gain *= sys_get_volume() / 100.f;
    ESP_LOGI(TAG, "Record playback gain: peak=%d gain=%.2f volume=%d%%",
             (int)peak, (double)gain, sys_get_volume());

    size_t bw = 0, off = 0, total_written = 0, chunks = 0, short_writes = 0;
    while (off < s_rec_samples && !s_app_closing && s_rec_playing) {
        size_t n = (s_rec_samples - off > 1024) ? 1024 : (s_rec_samples - off);
        for (size_t i = 0; i < n; i++) {
            int32_t s = (int32_t)((float)s_rec_buf[off + i] * gain);
            int16_t sample = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
            out[i * 2] = sample;
            out[i * 2 + 1] = sample;
        }
        esp_err_t wr = i2s_channel_write(s_tx, out, n * 2 * sizeof(int16_t), &bw, portMAX_DELAY);
        if (wr != ESP_OK) {
            ESP_LOGE(TAG, "Record playback I2S write failed: %s", esp_err_to_name(wr));
            break;
        }
        chunks++;
        total_written += bw;
        if (bw != n * 2 * sizeof(int16_t)) {
            short_writes++;
            ESP_LOGW(TAG, "Record playback short write: want=%u got=%u",
                     (unsigned)(n * 2 * sizeof(int16_t)), (unsigned)bw);
        }
        if (chunks == 1) {
            log_pcm_stats("Record playback first TX chunk mono", out, n * 2);
            ESP_LOGI(TAG, "Record playback first write ok: bytes=%u", (unsigned)bw);
        }
        off += n;
    }
    free(out);
    if (!s_stream_task || !s_paused) {
        audio_tx_stop();
    }
    s_rec_playing = false;
    ESP_LOGI(TAG, "Record playback done: samples=%u chunks=%u bytes=%u short_writes=%u stopped=%d closing=%d",
             (unsigned)off, (unsigned)chunks, (unsigned)total_written,
             (unsigned)short_writes, (int)!s_rec_playing, (int)s_app_closing);
    if (!s_app_closing) set_stream_msg("Ready (rec)");
    s_play_task = nullptr;
    vTaskDeleteWithCaps(nullptr);
}

/* ================================================================
 *  录音
 * ================================================================ */
static void record_task(void *arg)
{
    s_record_task = xTaskGetCurrentTaskHandle();
    ESP_LOGI(TAG, "Record task start: rx=%p tx=%p tx_enabled=%d heap_internal=%u dma=%u",
             s_rx, s_tx, (int)s_tx_enabled,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    if (s_recording || !ensure_record_buffer()) {
        ESP_LOGW(TAG, "Record task blocked: recording=%d rec_buf=%p", (int)s_recording, s_rec_buf);
        s_record_task = nullptr;
        vTaskDeleteWithCaps(nullptr);
        return;
    }
    /* 懒加载：仅在录音时初始化 RX，避免长期占用内部 DMA RAM */
    if (!s_rx) {
        audio_init_rx();
    }
    if (!s_rx) {
        ESP_LOGE(TAG, "Record failed: I2S RX channel is null");
        set_stream_msg("RX not ready");
        release_record_buffer_if_idle();
        s_record_task = nullptr;
        vTaskDeleteWithCaps(nullptr);
        return;
    }
    s_recording = true; s_has_rec = false; s_rec_samples = 0;
    set_stream_msg("Recording...");
    int32_t *tmp = (int32_t *)heap_caps_malloc(512 * sizeof(int32_t),
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tmp) tmp = (int32_t *)malloc(512 * sizeof(int32_t));
    if (!tmp) {
        ESP_LOGE(TAG, "Record failed: temp buffer OOM");
        s_recording = false;
        s_record_task = nullptr;
        vTaskDeleteWithCaps(nullptr);
        return;
    }
    int64_t t0 = esp_timer_get_time();
    size_t read_calls = 0, read_bytes = 0, empty_reads = 0, read_errors = 0;
    int32_t raw_min = INT32_MAX;
    int32_t raw_max = INT32_MIN;
    int32_t raw_peak = 0;
    bool first_rx_logged = false;
    while (s_recording && !s_app_closing && s_rec_samples < RECORD_BUF_SIZE) {
        size_t bw = 0;
        esp_err_t rd = i2s_channel_read(s_rx, tmp, 512 * sizeof(int32_t), &bw, 100);
        if (rd == ESP_OK && bw) {
            read_calls++;
            read_bytes += bw;
            size_t n = bw / sizeof(int32_t);
            if (!first_rx_logged && n >= 4) {
                first_rx_logged = true;
                ESP_LOGI(TAG, "Record first RX: bytes=%u raw[0..3]=0x%08lx 0x%08lx 0x%08lx 0x%08lx",
                         (unsigned)bw,
                         (unsigned long)tmp[0], (unsigned long)tmp[1],
                         (unsigned long)tmp[2], (unsigned long)tmp[3]);
            }
            for (size_t i = 1; i < n && s_rec_samples < (size_t)RECORD_BUF_SIZE; i += 2) {
                int32_t raw = tmp[i];
                int32_t av = raw < 0 ? -raw : raw;
                if (raw < raw_min) raw_min = raw;
                if (raw > raw_max) raw_max = raw;
                if (av > raw_peak) raw_peak = av;
                int16_t s = (int16_t)(tmp[i] >> 16);
                s_rec_buf[s_rec_samples++] = s;
            }
        } else if (rd == ESP_OK) {
            empty_reads++;
        } else {
            read_errors++;
            if (read_errors <= 3) {
                ESP_LOGW(TAG, "Record RX read failed: %s", esp_err_to_name(rd));
            }
        }
    }
    free(tmp);
    s_recording = false;
    /* 录音结束立即释放 RX，归还内部 DMA RAM 给流式播放 */
    audio_deinit_rx();
    s_has_rec = (!s_app_closing && s_rec_samples > 0);
    if (!s_app_closing) set_stream_msg(s_has_rec ? "Ready (rec)" : "Record failed");
    ESP_LOGI(TAG, "Record summary: duration=%.2f s samples=%u read_calls=%u bytes=%u empty=%u errors=%u raw_min=%ld raw_max=%ld raw_peak=%ld",
             (esp_timer_get_time() - t0) / 1e6f,
             (unsigned)s_rec_samples, (unsigned)read_calls, (unsigned)read_bytes,
             (unsigned)empty_reads, (unsigned)read_errors,
             (long)(raw_min == INT32_MAX ? 0 : raw_min),
             (long)(raw_max == INT32_MIN ? 0 : raw_max),
             (long)raw_peak);
    if (s_has_rec) {
        log_pcm_stats("Recorded buffer", s_rec_buf, s_rec_samples);
    }
    if (!s_has_rec) release_record_buffer_if_idle();
    if (s_has_rec) {
        vTaskDelay(pdMS_TO_TICKS(300));
        BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
            play_rec_task, "play", PLAY_TASK_STACK, nullptr, 5, &s_play_task, 0,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (ok != pdPASS) {
            ESP_LOGE(TAG, "Failed to create play task");
            set_stream_msg("Play task fail");
        }
    }
    s_record_task = nullptr;
    vTaskDeleteWithCaps(nullptr);
}

/* ================================================================
 *  在线 MP3 流播放
 * ================================================================ */
typedef struct {
    esp_http_client_handle_t c;
    StreamBufferHandle_t sb;
    uint8_t *sb_storage;
    StaticStreamBuffer_t *sb_static;
    volatile bool done;
} http_ctx_t;

static void http_rd_task(void *arg)
{
    s_http_task = xTaskGetCurrentTaskHandle();
    http_ctx_t *ctx = (http_ctx_t *)arg;
    uint8_t *buf = (uint8_t *)heap_caps_malloc(1024, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buf) buf = (uint8_t *)heap_caps_malloc(1024, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) buf = (uint8_t *)malloc(1024);
    if (!buf) {
        ESP_LOGE(TAG, "HTTP reader OOM");
        ctx->done = true;
        s_http_task = nullptr;
        vTaskDeleteWithCaps(nullptr);
        return;
    }

    size_t total = 0;
    while (!s_app_closing) {
        int got = esp_http_client_read(ctx->c, (char *)buf, 1024);
        if (got <= 0) {
            ESP_LOGI(TAG, "HTTP reader EOF total=%u", (unsigned)total);
            break;
        }
        total += (size_t)got;
        size_t off = 0;
        while (off < (size_t)got && !s_app_closing) {
            size_t sent = xStreamBufferSend(ctx->sb, buf + off, (size_t)got - off, pdMS_TO_TICKS(100));
            if (sent == 0) {
                continue;
            }
            off += sent;
        }
        if (off < (size_t)got) {
            ESP_LOGE(TAG, "HTTP reader send timeout");
            break;
        }
    }
    s_last_http_bytes = (uint32_t)total;
    ESP_LOGI(TAG, "HTTP reader done, bytes=%u", (unsigned)s_last_http_bytes);
    free(buf); ctx->done = true; s_http_task = nullptr; vTaskDeleteWithCaps(nullptr);
}

static void i2s_set_rate(uint32_t rate)
{
    if (!s_tx) {
        ESP_LOGE(TAG, "I2S set rate failed: channel is null");
        return;
    }
    if (s_tx_enabled) {
        i2s_channel_disable(s_tx);
        s_tx_enabled = false;
    }
    i2s_std_clk_config_t  clk = I2S_STD_CLK_DEFAULT_CONFIG(rate);
    i2s_std_slot_config_t sl  = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(((i2s_data_bit_width_t)16), I2S_SLOT_MODE_STEREO);
    esp_err_t err = i2s_channel_reconfig_std_clock(s_tx, &clk);
    if (err != ESP_OK) ESP_LOGE(TAG, "I2S clock reconfig failed: %s", esp_err_to_name(err));
    err = i2s_channel_reconfig_std_slot(s_tx, &sl);
    if (err != ESP_OK) ESP_LOGE(TAG, "I2S slot reconfig failed: %s", esp_err_to_name(err));
    err = i2s_channel_enable(s_tx);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "I2S enable after rate failed: %s", esp_err_to_name(err));
    } else {
        s_tx_enabled = true;
    }
}

static int mp3_sync(const uint8_t *b, int n)
{
    for (int i = 0; i < n - 1; i++)
        if (b[i] == 0xFF && (b[i+1] & 0xE0) == 0xE0) return i;
    return -1;
}

static void stream_mp3_task(void *arg)
{
    s_stream_task = xTaskGetCurrentTaskHandle();
    if (s_playing) { s_stream_task = nullptr; vTaskDeleteWithCaps(nullptr); return; }
    s_playing = true;
    ESP_LOGI(TAG, "Streaming: %s", TOUCH9_URL);
    set_stream_msg("MP3: connecting");
    if (!audio_tx_start()) {
        set_stream_msg("MP3: I2S unavailable");
        ESP_LOGE(TAG, "Abort stream: I2S TX is unavailable");
        s_playing = false;
        s_stream_task = nullptr;
        vTaskDeleteWithCaps(nullptr);
        return;
    }
    s_last_http_bytes = 0;
    s_last_mp3_frames = 0;
    s_stream_volume_x100 = 0;
    log_heap_state("stream start");

    uint8_t   *ring = (uint8_t *)heap_caps_malloc(URL_RING_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!ring)  ring = (uint8_t *)malloc(URL_RING_SIZE);
    int16_t   *pcm  = (int16_t *)heap_caps_malloc(MINIMP3_MAX_SAMPLES_PER_FRAME * 2 * sizeof(int16_t),
                                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pcm) pcm = (int16_t *)heap_caps_malloc(MINIMP3_MAX_SAMPLES_PER_FRAME * 2 * sizeof(int16_t),
                                                MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!pcm) pcm = (int16_t *)malloc(MINIMP3_MAX_SAMPLES_PER_FRAME * 2 * sizeof(int16_t));
    mp3dec_t  *dec  = (mp3dec_t *)heap_caps_calloc(1, sizeof(mp3dec_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!dec) dec = (mp3dec_t *)heap_caps_calloc(1, sizeof(mp3dec_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!dec) dec = (mp3dec_t *)calloc(1, sizeof(mp3dec_t));
    http_ctx_t *ctx = (http_ctx_t *)malloc(sizeof(http_ctx_t));
    if (ctx) {
        memset(ctx, 0, sizeof(*ctx));
        ctx->done = true;
    }
    bool connected = false;
    BaseType_t http_ok = pdFAIL;
    if (!ring || !pcm || !dec || !ctx) {
        set_stream_msg("MP3: OOM");
        ESP_LOGE(TAG, "OOM ring=%p pcm=%p dec=%p ctx=%p", ring, pcm, dec, ctx);
        goto done;
    }

    {
        esp_http_client_config_t hcfg = {};
        hcfg.url = TOUCH9_URL;
        hcfg.method = HTTP_METHOD_GET;
        hcfg.timeout_ms = 15000;
        hcfg.buffer_size = 1024;
        hcfg.max_redirection_count = 5;
        hcfg.skip_cert_common_name_check = true;
        ctx->c = esp_http_client_init(&hcfg);
        s_stream_client = ctx->c;
    }

    if (!ctx->c) {
        set_stream_msg("MP3: client init fail");
        ESP_LOGE(TAG, "HTTP client init failed");
        goto done;
    }

    for (int r = 0; r < 5; r++) {
        esp_err_t err = esp_http_client_open(ctx->c, 0);
        if (err != ESP_OK) {
            set_stream_msg("MP3: open failed");
            ESP_LOGE(TAG, "HTTP open failed: %s", esp_err_to_name(err));
            goto cl;
        }
        esp_http_client_fetch_headers(ctx->c);
        int st = esp_http_client_get_status_code(ctx->c);
        int64_t clen = esp_http_client_get_content_length(ctx->c);
        ESP_LOGI(TAG, "HTTP status %d", st);
        ESP_LOGI(TAG, "HTTP content-length=%lld", (long long)clen);
        if (st >= 300 && st < 400) {
            ESP_LOGW(TAG, "HTTP redirect, retry=%d", r + 1);
            esp_http_client_set_redirection(ctx->c);
            esp_http_client_close(ctx->c);
        } else {
            connected = (st == 200);
            break;
        }
    }
    if (!connected) {
        set_stream_msg("MP3: HTTP not 200");
        ESP_LOGE(TAG, "HTTP not 200");
        goto cl;
    }
    set_stream_msg("MP3: buffering");

    ctx->sb_storage = (uint8_t *)heap_caps_malloc(URL_STREAM_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!ctx->sb_storage) ctx->sb_storage = (uint8_t *)malloc(URL_STREAM_SIZE);
    ctx->sb_static = (StaticStreamBuffer_t *)calloc(1, sizeof(StaticStreamBuffer_t));
    ctx->sb = (ctx->sb_storage && ctx->sb_static)
        ? xStreamBufferCreateStatic(URL_STREAM_SIZE, 1, ctx->sb_storage, ctx->sb_static)
        : nullptr;
    if (!ctx->sb) {
        set_stream_msg("MP3: buffer fail");
        ESP_LOGE(TAG, "Stream buffer create failed");
        goto cl;
    }
    ctx->done = false;
    http_ok = xTaskCreatePinnedToCoreWithCaps(
        http_rd_task, "hrd", HTTP_TASK_STACK, ctx, 7, nullptr, 0,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (http_ok != pdPASS) {
        set_stream_msg("MP3: reader fail");
        ESP_LOGE(TAG, "HTTP reader task create failed");
        ctx->done = true;
        goto cl;
    }
    mp3dec_init(dec);
    {
        size_t fill = 0; int last_hz = 0;
        uint32_t decode_loops = 0;
        while (!s_app_closing) {
            if (s_paused) {
                if (strcmp(s_stream_msg, "MP3: paused") != 0) {
                    set_stream_msg("MP3: paused");
                    ESP_LOGI(TAG, "Stream paused");
                }
                if (!s_rec_playing) {
                    size_t w = 0;
                    i2s_channel_write(s_tx, s_silence_buf, sizeof(s_silence_buf), &w, pdMS_TO_TICKS(50));
                }
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            } else if (strcmp(s_stream_msg, "MP3: paused") == 0) {
                set_stream_msg("MP3: streaming");
                ESP_LOGI(TAG, "Stream resumed");
            }
            if (fill < URL_RING_SIZE) {
                size_t got = xStreamBufferReceive(ctx->sb, ring + fill,
                                                   URL_RING_SIZE - fill, pdMS_TO_TICKS(300));
                fill += got;
                if (got > 0 && decode_loops == 0) {
                    ESP_LOGI(TAG, "Stream buffer got %u bytes", (unsigned)got);
                }
                if (!got && ctx->done && xStreamBufferIsEmpty(ctx->sb)) break;
            }
            if (!fill) continue;
            decode_loops++;
            mp3dec_frame_info_t info;
            int samp = mp3dec_decode_frame(dec, ring, (int)fill, pcm, &info);
            if (!info.frame_bytes) {
                if ((decode_loops % 20) == 0) {
                    ESP_LOGW(TAG, "MP3 sync not found yet, ring_fill=%u", (unsigned)fill);
                }
                int sk = mp3_sync(ring + 1, (int)fill - 1);
                if (sk >= 0) { memmove(ring, ring + sk + 1, fill - sk - 1); fill -= sk + 1; }
                else { ring[0] = ring[fill-1]; fill = 1; }
                continue;
            }
            if (info.frame_bytes > (int)fill) {
                int to_skip = info.frame_bytes - (int)fill;
                fill = 0;
                uint8_t tmp[512];
                while (to_skip > 0) {
                    int want = (to_skip < (int)sizeof(tmp)) ? to_skip : (int)sizeof(tmp);
                    size_t got = xStreamBufferReceive(ctx->sb, tmp, (size_t)want, pdMS_TO_TICKS(5000));
                    if (got == 0) break;
                    to_skip -= (int)got;
                }
                continue;
            }
            memmove(ring, ring + info.frame_bytes, fill - info.frame_bytes);
            fill -= info.frame_bytes;
            if (samp <= 0) continue;
            s_last_mp3_frames++;
            if (strcmp(s_stream_msg, "MP3: streaming") != 0) set_stream_msg("MP3: streaming");
            if (s_stream_rate_dirty) {
                last_hz = 0;
                s_stream_rate_dirty = false;
            }
            if (info.hz > 0 && info.hz != last_hz) {
                ESP_LOGI(TAG, "MP3 frame hz=%d ch=%d samples=%d", info.hz, info.channels, samp);
                log_heap_state("before I2S rate switch");
                i2s_set_rate(info.hz); last_hz = info.hz;
                log_heap_state("after I2S rate switch");
            }
            int target_vol_x100 = sys_get_volume() * 100;
            int total_samples = samp * info.channels;
            int32_t vol_step = total_samples > 0 ? (target_vol_x100 - s_stream_volume_x100) / total_samples : 0;
            if (vol_step == 0 && target_vol_x100 != s_stream_volume_x100) {
                vol_step = (target_vol_x100 > s_stream_volume_x100) ? 1 : -1;
            }
            for (int i = 0; i < total_samples; i++) {
                if (s_stream_volume_x100 != target_vol_x100) {
                    int32_t next = s_stream_volume_x100 + vol_step;
                    if ((vol_step > 0 && next > target_vol_x100) ||
                        (vol_step < 0 && next < target_vol_x100)) {
                        next = target_vol_x100;
                    }
                    s_stream_volume_x100 = next;
                }
                int32_t s = (int32_t)pcm[i] * s_stream_volume_x100 / 10000;
                pcm[i] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
            }
            if (info.channels == 1)
                for (int i = samp - 1; i >= 0; i--) pcm[i*2+1] = pcm[i*2] = pcm[i];
            size_t w = 0;
            esp_err_t wr = i2s_channel_write(s_tx, pcm, (size_t)(samp*2*2), &w, portMAX_DELAY);
            if (wr != ESP_OK) {
                set_stream_msg("MP3: I2S write fail");
                ESP_LOGE(TAG, "I2S write failed: %s, bytes=%u",
                         esp_err_to_name(wr), (unsigned)(samp * 2 * 2));
                break;
            }
            if (s_last_mp3_frames == 1) {
                ESP_LOGI(TAG, "First MP3 PCM written, bytes=%u", (unsigned)w);
            }
        }
        s_paused = false;
        if (s_app_closing && ctx->c) {
            esp_http_client_close(ctx->c);
        }
        int wait_ms = 0;
        while (!ctx->done && wait_ms < 2500) {
            vTaskDelay(pdMS_TO_TICKS(10));
            wait_ms += 10;
        }
        if (!ctx->done) {
            ESP_LOGW(TAG, "HTTP reader still stopping; skip stream buffer free to avoid race");
        }
    }
    i2s_set_rate(SAMPLE_RATE);
cl:
    if (ctx && ctx->c) {
        esp_http_client_close(ctx->c);
    }
done:
    if (s_last_http_bytes == 0 && strcmp(s_stream_msg, "MP3: connecting") == 0) {
        set_stream_msg("MP3: no data");
        ESP_LOGE(TAG, "No HTTP audio data received");
    } else if (s_last_http_bytes > 0 && s_last_mp3_frames == 0) {
        set_stream_msg("MP3: no frames");
        ESP_LOGE(TAG, "Received %u bytes but decoded 0 MP3 frames",
                 (unsigned)s_last_http_bytes);
    }
    bool reader_done = (!ctx || ctx->done);
    if (ctx && ctx->c && reader_done && s_stream_client == ctx->c) {
        esp_http_client_cleanup(ctx->c);
        s_stream_client = nullptr;
    }
    if (ctx && ctx->sb && reader_done) {
        vStreamBufferDelete(ctx->sb);
        ctx->sb = nullptr;
    }
    if (ctx && reader_done) {
        free(ctx->sb_storage);
        free(ctx->sb_static);
    }
    free(dec); free(ring); free(pcm);
    if (reader_done) {
        free(ctx);
    } else {
        ESP_LOGW(TAG, "Leaking HTTP context for safety; reader did not stop in time");
    }
    audio_tx_stop();
    s_playing = false;
    if (!s_has_rec) release_record_buffer_if_idle();
    s_stream_task = nullptr;
    if (!s_app_closing && !s_has_rec && strcmp(s_stream_msg, "MP3: streaming") == 0) set_stream_msg("Idle");
    ESP_LOGI(TAG, "Stream done, http_bytes=%u, mp3_frames=%u, volume=%d%%",
             (unsigned)s_last_http_bytes, (unsigned)s_last_mp3_frames, sys_get_volume());
    vTaskDeleteWithCaps(nullptr);
}

/* ================================================================
 *  按钮任务
 * ================================================================ */
static bool start_online_stream_from(const char *source)
{
    ESP_LOGI(TAG, "%s -> start online stream", source ? source : "GPIO");
    if (!sys_is_wifi_connected()) {
        set_stream_msg("WiFi not connected");
        ESP_LOGE(TAG, "%s stream blocked: WiFi not connected", source ? source : "GPIO");
        return false;
    }
    if (s_recording) {
        set_stream_msg("Busy: recording");
        ESP_LOGW(TAG, "%s ignored: recording active", source ? source : "GPIO");
        return false;
    }
    if (s_playing || s_stream_task) {
        ESP_LOGW(TAG, "%s ignored: stream already active", source ? source : "GPIO");
        return false;
    }

    log_heap_state("before stream task");
    BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
        stream_mp3_task, "mp3", STREAM_TASK_STACK, nullptr, 5,
        &s_stream_task, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
        set_stream_msg("MP3: task create fail");
        s_stream_task = nullptr;
        ESP_LOGE(TAG, "%s failed to create stream task", source ? source : "GPIO");
        log_heap_state("stream task create failed");
        return false;
    }
    return true;
}

static void play_button_action(const char *source)
{
    if (s_rec_playing || s_recording) {
        ESP_LOGW(TAG, "%s ignored: recorder busy", source ? source : "GPIO18");
        set_stream_msg("Busy: recorder");
        return;
    }
    if (s_playing) {
        s_paused = !s_paused;
        ESP_LOGI(TAG, "%s -> %s", source ? source : "GPIO18", s_paused ? "pause" : "resume");
    }
    else {
        start_online_stream_from(source ? source : "GPIO18");
    }
}

static void btn_task(void *arg)
{
    ESP_LOGI(TAG, "Button task starting");
    gpio_config_t bc = {
        .pin_bit_mask = (1ULL << BTN_WAKE_PIN) | (1ULL << BTN_PLAY_PIN),
        .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE, .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&bc);
    bool touch_ready = touch9_init();

    bool lw = false, lv = false, lt = touch_ready && touch9_pressed();
    uint8_t touch_stable = lt ? 2 : 0;
    if (lt) {
        ESP_LOGW(TAG, "GPIO9 is active at startup; wait for release before triggering stream");
    }
    while (!s_app_closing) {
        bool w = !gpio_get_level(BTN_WAKE_PIN);
        bool v = !gpio_get_level(BTN_PLAY_PIN);
        bool t_raw = touch_ready && touch9_pressed();
        if (t_raw) {
            if (touch_stable < 3) touch_stable++;
        } else {
            touch_stable = 0;
        }
        bool t = (touch_stable >= 2);

        if (w && !lw) {
            ESP_LOGI(TAG, "GPIO0 -> record request");
            if (s_rec_playing || s_recording || s_record_task) {
                ESP_LOGW(TAG, "GPIO0 ignored: recorder busy");
                set_stream_msg("Busy: recorder");
            } else {
                if (s_stream_task && s_playing && !s_paused) {
                    s_paused = true;
                    ESP_LOGI(TAG, "GPIO0 priority: pause online music for recording");
                }
                BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
                    record_task, "rec", RECORD_TASK_STACK, nullptr, 5, &s_record_task, 0,
                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (ok != pdPASS) {
                    ESP_LOGE(TAG, "Failed to create record task");
                    set_stream_msg("Record task fail");
                    log_heap_state("record task create failed");
                }
            }
        }
        if (!w && lw && s_recording) { s_recording = false; }

        if (v && !lv) {
            play_button_action("GPIO18");
        }

        if (t && !lt) {
            int64_t now = esp_timer_get_time();
            if (now - s_touch9_last_us < 1200 * 1000) {
                lt = t;
                vTaskDelay(pdMS_TO_TICKS(50));
                continue;
            }
            s_touch9_last_us = now;
            ESP_LOGI(TAG, "GPIO9 touched → start stream");
            s_gpio9_hit = true;  /* 通知 LVGL 更新 UI */
            start_online_stream_from("GPIO9");
        }

        lw = w; lv = v; lt = t;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    s_btn_task = nullptr;
    vTaskDeleteWithCaps(nullptr);
}

/* ================================================================
 *  HTTP 服务（默认禁用，节省约 10KB 内部 RAM；需要时设 ENABLE_HTTP_WAV_SERVER=1）
 * ================================================================ */
#if ENABLE_HTTP_WAV_SERVER
static esp_err_t wav_handler(httpd_req_t *req)
{
    if (!s_has_rec || !s_rec_buf || !s_rec_samples) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "No recording"); return ESP_OK;
    }
    int16_t peak = 1;
    for (size_t i = 0; i < s_rec_samples; i++) {
        int16_t v = s_rec_buf[i] < 0 ? -s_rec_buf[i] : s_rec_buf[i];
        if (v > peak) peak = v;
    }
    float g = (32767.f * 0.9f) / peak;
    if (g > 64.f) g = 64.f;
    g *= sys_get_volume() / 100.f;
    uint32_t dsz = (uint32_t)(s_rec_samples * sizeof(int16_t));
    struct __attribute__((packed)) { char r[4]; uint32_t fs; char w[4], f[4]; uint32_t fz;
        uint16_t af, ch; uint32_t sr, br; uint16_t ba, bps; char d[4]; uint32_t ds; } hdr = {
        {'R','I','F','F'}, 36+dsz, {'W','A','V','E'}, {'f','m','t',' '}, 16,
        1, 1, SAMPLE_RATE, SAMPLE_RATE*2, 2, 16, {'d','a','t','a'}, dsz };
    httpd_resp_set_type(req, "audio/wav");
    char ls[24]; snprintf(ls, sizeof(ls), "%lu", (unsigned long)(sizeof(hdr)+dsz));
    httpd_resp_set_hdr(req, "Content-Length", ls);
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"rec.wav\"");
    httpd_resp_send_chunk(req, (const char *)&hdr, sizeof(hdr));
    int16_t *buf = (int16_t *)heap_caps_malloc(512 * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) buf = (int16_t *)malloc(512 * 2);
    if (buf) {
        for (size_t off = 0; off < s_rec_samples; ) {
            size_t n = (s_rec_samples - off > 512) ? 512 : (s_rec_samples - off);
            for (size_t i = 0; i < n; i++) {
                int32_t s = (int32_t)((float)s_rec_buf[off + i] * g);
                buf[i] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
            }
            httpd_resp_send_chunk(req, (const char *)buf, n * 2);
            off += n;
        }
        free(buf);
    }
    httpd_resp_send_chunk(req, nullptr, 0);
    return ESP_OK;
}
static esp_err_t idx_handler(httpd_req_t *req)
{
    char html[300];
    snprintf(html, sizeof(html),
        "<html><meta charset='utf-8'><body style='text-align:center;padding:20px'>"
        "<h2>Recorder</h2>%s<br>"
        "<a href='/rec.wav'>&#11015; Download WAV</a>"
        "</body></html>",
        s_has_rec ? "&#9989; Ready" : "&#9888; No recording");
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_sendstr(req, html);
}
static void http_start(void)
{
    if (s_http_srv) return;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    if (httpd_start(&s_http_srv, &cfg) == ESP_OK) {
        httpd_uri_t u1 = { "/",       HTTP_GET, idx_handler, nullptr };
        httpd_uri_t u2 = { "/rec.wav", HTTP_GET, wav_handler, nullptr };
        httpd_register_uri_handler(s_http_srv, &u1);
        httpd_register_uri_handler(s_http_srv, &u2);
        ESP_LOGI(TAG, "HTTP server started");
    }
}
#endif /* ENABLE_HTTP_WAV_SERVER */

/* ================================================================
 *  初始化任务（独立运行，不阻塞 LVGL）
 * ================================================================ */
void AudioRecorderApp::audio_main_task(void *arg)
{
    s_init_task = xTaskGetCurrentTaskHandle();
    ESP_LOGI(TAG, "Audio init task start: heap_internal=%u dma=%u psram=%u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    if (s_app_closing) {
        ESP_LOGW(TAG, "Audio init aborted: app closing");
        s_init_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }
    set_stream_msg("Audio init");
    if (!audio_resource_acquire(TAG, AUDIO_RESOURCE_TX_RX, 200)) {
        set_stream_msg("Audio busy");
        s_init_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }
    if (!audio_init_tx()) goto done;
    if (s_app_closing) goto done;
    audio_tx_stop();
    /* I2S RX 和 HTTP 服务器延迟初始化，避免浪费内部 RAM */
    if (!s_app_closing) {
        BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
            btn_task, "audio_btn", BTN_TASK_STACK, nullptr, 4, &s_btn_task, 0,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (ok != pdPASS) {
            s_btn_task = nullptr;
            ESP_LOGE(TAG, "Failed to create button task");
            set_stream_msg("Button task fail");
            log_heap_state("button task create failed");
        }
    }
    if (!s_app_closing) {
        vTaskDelay(pdMS_TO_TICKS(250));
        start_amp_test_tone("Recorder init");
    }
done:
    /* RX 现在是懒加载，只要 TX 失败才需要归还 resource */
    if (!s_tx) {
        audio_resource_release(TAG, AUDIO_RESOURCE_TX_RX);
    }
    ESP_LOGI(TAG, "Audio init task done: tx=%p rx=%p closing=%d",
             s_tx, s_rx, (int)s_app_closing);
    s_init_task = nullptr;
    vTaskDelete(nullptr);
}

/* ================================================================
 *  音量 touch 轮询（LVGL 定时器，30ms）
 *  用轮询 indev 代替透明 overlay（Brookesia 的 gesture 层在 layer_top 会拦截事件）
 * ================================================================ */
static bool    s_swipe_active   = false;
static bool    s_swipe_locked   = false;
static bool    s_swipe_horiz    = false;
static int32_t s_swipe_start_x  = 0;
static int32_t s_swipe_start_y  = 0;
static int32_t s_swipe_prev_x   = 0;
static int32_t s_swipe_prev_y   = 0;
static int     s_last_vol_pct   = -1;
static int64_t s_last_vol_us    = 0;
#if ENABLE_RECORDER_BRIGHTNESS_SWIPE
static int     s_last_bri_pct   = -1;
static int64_t s_last_bri_us    = 0;
#endif

static void touch_poll_cb(lv_timer_t *)
{
    /* 找到 POINTER 类型 indev */
    lv_indev_t *indev = nullptr;
    lv_indev_t *p = lv_indev_get_next(nullptr);
    while (p) {
        if (lv_indev_get_type(p) == LV_INDEV_TYPE_POINTER) { indev = p; break; }
        p = lv_indev_get_next(p);
    }
    if (!indev) return;

    lv_indev_state_t st = lv_indev_get_state(indev);
    lv_point_t pt;
    lv_indev_get_point(indev, &pt);

    if (st == LV_INDEV_STATE_PRESSED) {
        if (!s_swipe_active) {
            s_swipe_active  = true;
            s_swipe_locked  = false;
            s_swipe_start_x = s_swipe_prev_x = pt.x;
            s_swipe_start_y = s_swipe_prev_y = pt.y;
            return;
        }
        /* 位置没变：跳过（Brookesia reset 后坐标不变但 state 可能复位） */
        if (pt.x == s_swipe_prev_x && pt.y == s_swipe_prev_y) return;
        s_swipe_prev_x = pt.x;
        s_swipe_prev_y = pt.y;

        int dx  = (int)pt.x - (int)s_swipe_start_x;
        int dy  = (int)pt.y - (int)s_swipe_start_y;
        int adx = dx < 0 ? -dx : dx;
        int ady = dy < 0 ? -dy : dy;

        if (!s_swipe_locked && (adx > 15 || ady > 15)) {
            s_swipe_horiz  = (adx >= ady);
            s_swipe_locked = true;
        }
        if (!s_swipe_locked) return;

        if (!s_swipe_horiz) {
#if ENABLE_RECORDER_BRIGHTNESS_SWIPE
            /* 上下滑 → 亮度（上=亮 下=暗），当前默认禁用 */
            int h   = lv_display_get_vertical_resolution(lv_display_get_default());
            int pct = (h - (int)pt.y) * 100 / h;
            int64_t now = esp_timer_get_time();
            if (pct != s_last_bri_pct && now - s_last_bri_us > 80000) {
                s_last_bri_pct = pct;
                s_last_bri_us = now;
                sys_set_brightness(pct);
                if (s_bri_lbl) {
                    char buf[20];
                    snprintf(buf, sizeof(buf), LV_SYMBOL_IMAGE " %d%%", pct);
                    lv_label_set_text(s_bri_lbl, buf);
                    lv_obj_remove_flag(s_bri_lbl, LV_OBJ_FLAG_HIDDEN);
                }
            }
#endif
        } else {
            /* 左右滑 → 音量 */
            int w   = lv_display_get_horizontal_resolution(lv_display_get_default());
            int vol = (int)pt.x * 100 / w;
            int64_t now = esp_timer_get_time();
            int delta = vol - s_last_vol_pct;
            if ((delta >= 5 || delta <= -5) && now - s_last_vol_us > 180000) {
                s_last_vol_pct = vol;
                s_last_vol_us = now;
                sys_set_volume(vol);
                if (s_vol_lbl) {
                    char buf[20];
                    snprintf(buf, sizeof(buf), LV_SYMBOL_VOLUME_MAX " %d%%", vol);
                    lv_label_set_text(s_vol_lbl, buf);
                    lv_obj_remove_flag(s_vol_lbl, LV_OBJ_FLAG_HIDDEN);
                }
            }
        }
    } else {
        if (s_swipe_active) {
            s_swipe_active = false;
            if (s_bri_lbl) lv_obj_add_flag(s_bri_lbl, LV_OBJ_FLAG_HIDDEN);
            if (s_vol_lbl) lv_obj_add_flag(s_vol_lbl, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

/* ================================================================
 *  LVGL UI — 500ms 更新
 * ================================================================ */
void AudioRecorderApp::ui_update_cb(lv_timer_t *t)
{
    /* 状态 */
    if (s_status_lbl) {
        const char *st; lv_color_t col;
        if (s_gpio9_hit && !s_playing) {
            st = s_stream_msg; col = lv_color_hex(0x00AAFF);
            s_gpio9_hit = false;
        } else if (s_recording) {
            st = LV_SYMBOL_STOP " Recording...";  col = lv_color_hex(0xFF4444);
        } else if (s_rec_playing) {
            st = LV_SYMBOL_PLAY " Playing record"; col = lv_color_hex(0xFFFF44);
        } else if (s_playing && s_paused) {
            st = LV_SYMBOL_PAUSE " Paused";        col = lv_color_hex(0xFFAA00);
        } else if (s_playing) {
            st = s_stream_msg;                     col = lv_color_hex(0x00FF88);
        } else if (s_has_rec) {
            st = LV_SYMBOL_OK " Ready (rec)";      col = lv_color_hex(0xFFFF44);
        } else if (strcmp(s_stream_msg, "Idle") != 0) {
            st = s_stream_msg;                     col = lv_color_hex(0x00AAFF);
        } else {
            st = LV_SYMBOL_AUDIO " Idle";           col = lv_color_hex(0xAAAAAA);
        }
        lv_label_set_text(s_status_lbl, st);
        lv_obj_set_style_text_color(s_status_lbl, col, 0);
    }

    /* WiFi */
    if (s_wifi_lbl) {
        if (sys_is_wifi_connected()) {
            esp_netif_ip_info_t ip = {};
            esp_netif_t *ni = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
            if (ni) esp_netif_get_ip_info(ni, &ip);
            char buf[32];
            snprintf(buf, sizeof(buf), LV_SYMBOL_WIFI " %d.%d.%d.%d",
                     (int)(ip.ip.addr & 0xFF), (int)(ip.ip.addr >> 8 & 0xFF),
                     (int)(ip.ip.addr >> 16 & 0xFF), (int)(ip.ip.addr >> 24 & 0xFF));
            lv_label_set_text(s_wifi_lbl, buf);
            lv_obj_set_style_text_color(s_wifi_lbl, lv_color_hex(0x00FF66), 0);
        } else {
            lv_label_set_text(s_wifi_lbl, sys_get_wifi_status());
            lv_obj_set_style_text_color(s_wifi_lbl, lv_color_hex(0xFFAA33), 0);
        }
    }
}

static void status_click_cb(lv_event_t *e)
{
    (void)e;
    if (s_playing) {
        play_button_action("Status Label");
    } else if (!s_recording && !s_rec_playing) {
        start_amp_test_tone("Status Label");
    }
}

/* ================================================================
 *  build_ui — 466×466 圆形屏安全区 (x=68~398, y=68~398)
 * ================================================================ */
void AudioRecorderApp::build_ui(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x1A1A2E), 0);

    /* ---- 标题（安全区顶部）---- */
    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, LV_SYMBOL_AUDIO " Audio Recorder");
    lv_obj_set_style_text_color(title, lv_color_hex(0x00D4FF), 0);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_18, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, SAFE_Y + 10);

    /* ---- WiFi 状态（右上角安全区内）---- */
    s_wifi_lbl = lv_label_create(scr);
    lv_label_set_text(s_wifi_lbl, LV_SYMBOL_WIFI " --");
    lv_obj_set_style_text_color(s_wifi_lbl, lv_color_hex(0xFF3333), 0);
    lv_obj_set_style_text_font(s_wifi_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_pos(s_wifi_lbl, SAFE_X + SAFE_W - 120, SAFE_Y + 12);

    /* ---- 播放状态标签（居中）---- */
    s_status_lbl = lv_label_create(scr);
    lv_label_set_text(s_status_lbl, LV_SYMBOL_AUDIO " Idle");
    lv_obj_set_style_text_color(s_status_lbl, lv_color_hex(0xAAAAAA), 0);
    lv_obj_set_style_text_font(s_status_lbl, &lv_font_montserrat_24, 0);
    lv_obj_align(s_status_lbl, LV_ALIGN_CENTER, 0, -30);
    lv_obj_add_flag(s_status_lbl, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_status_lbl, status_click_cb, LV_EVENT_CLICKED, nullptr);

    /* ---- 使用说明（安全区内）---- */
    lv_obj_t *info = lv_label_create(scr);
    lv_label_set_text(info,
        "GPIO0 : Hold→Record\n"
        "GPIO18: Play / Pause\n"
        "GPIO9 : " LV_SYMBOL_AUDIO " Stream MP3\n"
        "Tap Status: 1kHz Test\n"
        LV_SYMBOL_LEFT LV_SYMBOL_RIGHT " Swipe: Volume");
    lv_obj_set_style_text_color(info, lv_color_hex(0xAAAAAA), 0);
    lv_obj_set_style_text_font(info, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_align(info, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(info, SAFE_W);
    lv_obj_align(info, LV_ALIGN_CENTER, 0, 50);

    /* ---- 亮度提示（安全区左侧）---- */
    s_bri_lbl = lv_label_create(scr);
    lv_label_set_text(s_bri_lbl, "");
    lv_obj_set_style_text_color(s_bri_lbl, lv_color_hex(0xFFFF00), 0);
    lv_obj_set_style_text_font(s_bri_lbl, &lv_font_montserrat_18, 0);
    lv_obj_set_pos(s_bri_lbl, SAFE_X, 220);
    lv_obj_add_flag(s_bri_lbl, LV_OBJ_FLAG_HIDDEN);

    /* ---- 音量提示（安全区底部）---- */
    s_vol_lbl = lv_label_create(scr);
    lv_label_set_text(s_vol_lbl, "");
    lv_obj_set_style_text_color(s_vol_lbl, lv_color_hex(0x00FF88), 0);
    lv_obj_set_style_text_font(s_vol_lbl, &lv_font_montserrat_18, 0);
    lv_obj_align(s_vol_lbl, LV_ALIGN_BOTTOM_MID, 0, -(466 - SAFE_Y - SAFE_H + 15));
    lv_obj_add_flag(s_vol_lbl, LV_OBJ_FLAG_HIDDEN);

    /* ---- 定时器 ---- */
    if (!s_ui_timer) {
        s_ui_timer = lv_timer_create(ui_update_cb, 500, this);
    }
    if (!s_poll_timer) {
        s_poll_timer = lv_timer_create(touch_poll_cb, 30, nullptr);
    }
}

void AudioRecorderApp::stop_runtime(bool clear_ui)
{
    if (s_ui_timer) {
        lv_timer_delete(s_ui_timer);
        s_ui_timer = nullptr;
    }
    if (s_poll_timer) {
        lv_timer_delete(s_poll_timer);
        s_poll_timer = nullptr;
    }

    s_swipe_active = false;
    s_swipe_locked = false;
    s_app_closing = true;
    s_recording = false;
    s_rec_playing = false;
    s_playing = false;
    s_paused = false;

    if (s_stream_client) {
        esp_http_client_close(s_stream_client);
    }

    vTaskDelay(pdMS_TO_TICKS(100));
    audio_tx_stop();

    int wait_ms = 0;
    while (s_init_task && wait_ms < 500) {
        vTaskDelay(pdMS_TO_TICKS(20));
        wait_ms += 20;
    }
    if (s_init_task) {
        ESP_LOGW(TAG, "force delete audio init task");
        vTaskDelete(s_init_task);
        s_init_task = nullptr;
    }
    wait_ms = 0;
    while ((s_stream_task || s_http_task) && wait_ms < 3000) {
        vTaskDelay(pdMS_TO_TICKS(20));
        wait_ms += 20;
    }
    bool stream_still_running = (s_stream_task || s_http_task);
    if (stream_still_running) {
        ESP_LOGW(TAG, "audio stream still stopping after %d ms; force delete and release resources", wait_ms);
        if (s_http_task) { vTaskDelete(s_http_task); s_http_task = nullptr; }
        if (s_stream_task) { vTaskDeleteWithCaps(s_stream_task); s_stream_task = nullptr; }
        if (s_stream_client) { esp_http_client_cleanup(s_stream_client); s_stream_client = nullptr; }
    }
    if (s_play_task) { vTaskDeleteWithCaps(s_play_task); s_play_task = nullptr; }
    if (s_record_task) { vTaskDeleteWithCaps(s_record_task); s_record_task = nullptr; }
    if (s_tone_task) { vTaskDeleteWithCaps(s_tone_task); s_tone_task = nullptr; }
    if (s_btn_task) { vTaskDelete(s_btn_task); s_btn_task = nullptr; }
#if ENABLE_HTTP_WAV_SERVER
    if (s_http_srv) { httpd_stop(s_http_srv); s_http_srv = nullptr; }
#endif

    // Always release all I2S resources — even if stream tasks were force-deleted.
    // audio_deinit() is idempotent (checks s_tx != nullptr, s_rx != nullptr).
    audio_deinit();
    set_stream_msg("Idle");

    if (clear_ui) {
        s_status_lbl = nullptr;
        s_bri_lbl = nullptr;
        s_vol_lbl = nullptr;
        s_wifi_lbl = nullptr;
    }

    log_heap_state(clear_ui ? "audio close" : "audio pause");
}

void AudioRecorderApp::start_runtime(void)
{
    s_app_closing = false;
    s_recording = false;
    s_rec_playing = false;
    s_playing = false;
    s_paused = false;
    s_gpio9_hit = false;
    s_swipe_active = false;
    s_swipe_locked = false;
    s_last_vol_pct = -1;
#if ENABLE_RECORDER_BRIGHTNESS_SWIPE
    s_last_bri_pct = -1;
#endif
    s_touch9_last_us = 0;
    s_touch9_debug_last_us = 0;

    if (s_init_task) {
        ESP_LOGW(TAG, "audio init already running");
        return;
    }
    if (s_status_lbl && !s_ui_timer) {
        s_ui_timer = lv_timer_create(ui_update_cb, 500, nullptr);
    }
    if (s_status_lbl && !s_poll_timer) {
        s_poll_timer = lv_timer_create(touch_poll_cb, 30, nullptr);
    }
    ESP_LOGI(TAG, "Starting audio runtime");
    BaseType_t ok = xTaskCreatePinnedToCoreWithCaps(
        audio_main_task, "audio_init", INIT_TASK_STACK, nullptr, 5, &s_init_task, 0,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (ok != pdPASS) {
        s_init_task = nullptr;
        ESP_LOGW(TAG, "audio init task create with PSRAM stack failed, retry internal stack");
        ok = xTaskCreate(audio_main_task, "audio_init", INIT_TASK_STACK, nullptr, 5, &s_init_task);
    }
    if (ok != pdPASS) {
        s_init_task = nullptr;
        set_stream_msg("Audio init task fail");
        ESP_LOGE(TAG, "Failed to create audio init task");
        log_heap_state("audio init task create failed");
    }
}

/* ================================================================
 *  PhoneApp 接口
 * ================================================================ */
AudioRecorderApp::AudioRecorderApp()
    : ESP_Brookesia_PhoneApp("Recorder", &app_icon_recorder, true, false, false)
{}

bool AudioRecorderApp::run(void)
{
    printf("[AudioApp] run\n");
    s_playing = false; s_rec_playing = false; s_recording = false; s_paused = false; s_app_closing = false;
    s_has_rec = false; s_gpio9_hit = false;
    s_touch9_last_us = 0;
    s_init_task = nullptr; s_btn_task = nullptr; s_record_task = nullptr; s_play_task = nullptr; s_tone_task = nullptr;
    s_stream_task = nullptr; s_http_task = nullptr; s_ui_timer = nullptr; s_poll_timer = nullptr;
    s_swipe_active = false;
    set_stream_msg("Idle");
    build_ui(lv_scr_act());
    start_runtime();
    return true;
}

bool AudioRecorderApp::back(void)
{
    printf("[AudioApp] back\n");
    stop_runtime(true);
    notifyCoreClosed();
    return true;
}

bool AudioRecorderApp::pause(void)
{
    ESP_LOGI(TAG, "pause");
    stop_runtime(false);
    return true;
}

bool AudioRecorderApp::resume(void)
{
    ESP_LOGI(TAG, "resume");
    if (!s_status_lbl) {
        build_ui(lv_scr_act());
    }
    start_runtime();
    return true;
}

bool AudioRecorderApp::close(void)
{
    ESP_LOGI(TAG, "close");
    stop_runtime(true);
    return true;
}
