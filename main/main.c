/*
 * CO5300 QSPI LCD + CST9217 Touch + MAX98357A Speaker + Mic + WiFi
 *
 * LCD:
 * LEDK = GPIO20
 * LEDA = GPIO42
 * RST  = GPIO2
 * D3   = GPIO12
 * D2   = GPIO11
 * D1   = GPIO13
 * D0   = GPIO1
 * CS   = GPIO14
 * SCL  = GPIO18
 * TE   = GPIO10
 *
 * TOUCH (CST9217 I2C):
 * SCL   = GPIO38
 * SDA   = GPIO39
 * RESET = GPIO17
 * INT   = GPIO8
 *
 * TOUCH_PAD (capacitive):
 * GPIO9 = TOUCH_PAD_NUM9
 *
 * AUDIO:
 * Speaker (MAX98357A) I2S TX: DIN=GPIO7  BCLK=GPIO15  LRCK=GPIO16
 * Mic     (I2S RX)         : SCK=GPIO5  SD=GPIO6    WS=GPIO4
 *
 * Buttons:
 *   GPIO0  : press-and-hold to record, release to stop
 *   GPIO40 : play recording (or pause/resume online stream)
 *   GPIO9  : capacitive touch → stream online MP3
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <math.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"

#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "driver/i2s_std.h"
#include "driver/touch_pad.h"

#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"

#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"

#include "esp_heap_caps.h"
#include "nvs_flash.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_http_server.h"
#include "esp_http_client.h"
#include "lwip/inet.h"

#include "esp_lcd_co5300.h"
#include "esp_lcd_touch.h"
#include "esp_lcd_touch_cst9217.h"

static const char *TAG = "lcd_touch_audio";

/* -------------------------  LCD / Touch Pins  ------------------------- */

#define LCD_HOST                        SPI2_HOST

#define EXAMPLE_PIN_NUM_TOUCH_SCL       38
#define EXAMPLE_PIN_NUM_TOUCH_SDA       39
#define EXAMPLE_PIN_NUM_TOUCH_RST       17
#define EXAMPLE_PIN_NUM_TOUCH_INT       8

#define EXAMPLE_PIN_NUM_LCD_PCLK        18
#define EXAMPLE_PIN_NUM_LCD_DATA0       1
#define EXAMPLE_PIN_NUM_LCD_DATA1       13
#define EXAMPLE_PIN_NUM_LCD_DATA2       11
#define EXAMPLE_PIN_NUM_LCD_DATA3       12
#define EXAMPLE_PIN_NUM_LCD_CS          14
#define EXAMPLE_PIN_NUM_LCD_RST         2
#define EXAMPLE_PIN_NUM_LCD_TE          10

#define EXAMPLE_PIN_NUM_BK_LIGHT_LEDA   42
#define EXAMPLE_PIN_NUM_BK_LIGHT_LEDK   20

/* GPIO9 = TOUCH_PAD_NUM9 — ESP32-S3 built-in capacitive touch (not a plain GPIO).
 * Raw count rises when touched; delta > threshold triggers press. */
#define TOUCH_BUTTON_CHANNEL            TOUCH_PAD_NUM9
#define TOUCH_BUTTON_SENSITIVITY        0.1f

/* -------------------------  Audio Pins  ------------------------- */

#define I2S_TX_DIN_PIN                  7
#define I2S_TX_BCLK_PIN                 15
#define I2S_TX_LRCK_PIN                 16

#define I2S_RX_SCK_PIN                  5
#define I2S_RX_SD_PIN                   6
#define I2S_RX_WS_PIN                   4

/* -------------------------  Wi-Fi  ------------------------- */

#define WIFI_SSID       "Rayku"
#define WIFI_PASSWORD   "rayku19161916"
#define WIFI_MAX_RETRY  10

/* -------------------------  Button Pins  ------------------------- */

#define BTN_WAKE_PIN                    0   /* hold to record */
#define BTN_VOL_UP_PIN                  40  /* play recording */

/* -------------------------  LCD Parameters  ------------------------- */

#define EXAMPLE_LCD_H_RES               466
#define EXAMPLE_LCD_V_RES               466
#define EXAMPLE_LCD_BIT_PER_PIXEL       16

#define EXAMPLE_TOUCH_I2C_NUM           0
#define EXAMPLE_TOUCH_I2C_CLK_HZ        400000

#define TOUCH_SWAP_XY   0
#define TOUCH_MIRROR_X  1
#define TOUCH_MIRROR_Y  1

/* -------------------------  Audio Parameters  ------------------------- */

#define I2S_SAMPLE_RATE                 16000
#define I2S_SAMPLE_BITS                 16
#define I2S_RX_SAMPLE_BITS              I2S_DATA_BIT_WIDTH_32BIT
#define I2S_RX_SLOT_MODE                I2S_SLOT_MODE_STEREO

#define RECORD_TIME_SECONDS             3
#define RECORD_BUFFER_SIZE              (I2S_SAMPLE_RATE * RECORD_TIME_SECONDS * 2)

#define SWIPE_THRESHOLD                 40

#define DEFAULT_BRIGHTNESS              100
#define DEFAULT_VOLUME                  100

/* GPIO9 capacitive touch action:
 *   1 = play last recording
 *   3 = stream online MP3 from TOUCH9_URL */
#define TOUCH9_ACTION                   3
#define TOUCH9_URL  "http://192.168.11.92:8007/dukou.mp3"

typedef enum {
    BRI_MODE_STEP   = 0,
    BRI_MODE_DIRECT = 1,
} bri_mode_t;

static bri_mode_t g_bri_mode = BRI_MODE_DIRECT;

#define HUD_BAR_W                       20
#define HUD_BAR_H                       100
#define HUD_BRI_X                       30
#define HUD_BRI_Y                       183
#define HUD_VOL_X                       416
#define HUD_VOL_Y                       183

#define COLOR_DARK_GRAY                 0x4208
#define COLOR_YELLOW                    0xFFE0
#define COLOR_GREEN                     0x07E0

/* -------------------------  Global Handles  ------------------------- */

static esp_lcd_touch_handle_t      touch_handle   = NULL;
static SemaphoreHandle_t           touch_mux      = NULL;
static esp_lcd_panel_io_handle_t   g_io_handle    = NULL;
static esp_lcd_panel_handle_t      g_panel_handle = NULL;

static int  g_brightness = DEFAULT_BRIGHTNESS;
static int  g_volume     = DEFAULT_VOLUME;

static i2s_chan_handle_t tx_handle = NULL;
static i2s_chan_handle_t rx_handle = NULL;

static int16_t *record_buffer    = NULL;
static size_t   recorded_samples = 0;
static bool     is_recording     = false;
static bool     has_recording    = false;
static volatile bool is_playing      = false;
static volatile bool g_stream_paused = false;

/* -------------------------  CO5300 Init Commands  ------------------------- */

static const co5300_lcd_init_cmd_t lcd_init_cmds[] = {
    {0xFE, (uint8_t[]){0x00}, 1, 0},
    {0xC4, (uint8_t[]){0x80}, 1, 0},                   /* QSPI mode */
    {0x3A, (uint8_t[]){0x55}, 1, 0},                   /* RGB565 */
    {0x35, (uint8_t[]){0x00}, 1, 0},
    {0x53, (uint8_t[]){0x20}, 1, 0},
    {0x51, (uint8_t[]){0xFF}, 1, 0},
    {0x63, (uint8_t[]){0xFF}, 1, 0},
    {0x2A, (uint8_t[]){0x00, 0x06, 0x01, 0xD7}, 4, 0}, /* Column 6~471 */
    {0x2B, (uint8_t[]){0x00, 0x00, 0x01, 0xD1}, 4, 0}, /* Row   0~465 */
    {0x11, (uint8_t[]){0x00}, 0, 60},                  /* Sleep out */
    {0x29, (uint8_t[]){0x00}, 0, 0},                   /* Display on */
};

/* -------------------------  Helpers  ------------------------- */

static bool example_on_color_trans_done(esp_lcd_panel_io_handle_t panel_io,
                                        esp_lcd_panel_io_event_data_t *edata,
                                        void *user_ctx)
{
    return false;
}

static void lcd_fill_color(esp_lcd_panel_handle_t panel_handle, uint16_t color)
{
    const int lines = 20;
    uint16_t *buf = heap_caps_malloc(
        EXAMPLE_LCD_H_RES * lines * sizeof(uint16_t), MALLOC_CAP_DMA);
    if (!buf) { ESP_LOGE(TAG, "lcd_fill: OOM"); return; }

    for (int i = 0; i < EXAMPLE_LCD_H_RES * lines; i++) buf[i] = color;

    for (int y = 0; y < EXAMPLE_LCD_V_RES; y += lines) {
        int cur = (y + lines > EXAMPLE_LCD_V_RES) ? (EXAMPLE_LCD_V_RES - y) : lines;
        esp_lcd_panel_draw_bitmap(panel_handle, 0, y, EXAMPLE_LCD_H_RES, y + cur, buf);
    }
    heap_caps_free(buf);
}

/* -------------------------  Touch Dot Drawing  ------------------------- */

#define TOUCH_DOT_RADIUS  20
#define TOUCH_DOT_COLOR   0x07E0   /* RGB565 green */
#define TOUCH_BG_COLOR    0xF800   /* RGB565 red   */
#define TOUCH_MAX_POINTS  5

static int16_t g_dot_x[TOUCH_MAX_POINTS];
static int16_t g_dot_y[TOUCH_MAX_POINTS];
static bool    g_dot_active[TOUCH_MAX_POINTS];

static void draw_filled_circle(int cx, int cy, int r, uint16_t fg, uint16_t bg)
{
    int size = 2 * r + 1;
    uint16_t *buf = heap_caps_malloc(size * size * sizeof(uint16_t), MALLOC_CAP_DMA);
    if (!buf) return;

    for (int py = 0; py < size; py++)
        for (int px = 0; px < size; px++) {
            int dx = px - r, dy = py - r;
            buf[py * size + px] = (dx*dx + dy*dy <= r*r) ? fg : bg;
        }

    int x0 = cx - r, y0 = cy - r;
    int x1 = cx + r, y1 = cy + r;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= EXAMPLE_LCD_H_RES) x1 = EXAMPLE_LCD_H_RES - 1;
    if (y1 >= EXAMPLE_LCD_V_RES) y1 = EXAMPLE_LCD_V_RES - 1;

    esp_lcd_panel_draw_bitmap(g_panel_handle, x0, y0, x1 + 1, y1 + 1, buf);
    heap_caps_free(buf);
}

static void erase_touch_dot(int cx, int cy)
{
    draw_filled_circle(cx, cy, TOUCH_DOT_RADIUS + 2, TOUCH_BG_COLOR, TOUCH_BG_COLOR);
}

static void set_brightness(int pct)
{
    if (pct < 0)   pct = 0;
    if (pct > 100) pct = 100;
    g_brightness = pct;
    if (g_panel_handle)
        esp_lcd_panel_co5300_set_brightness(g_panel_handle, (uint8_t)pct);
    ESP_LOGI(TAG, "Brightness -> %d%%", pct);
}

static void draw_bar_icon(int x, int y, int w, int h, uint8_t level, uint16_t fill_color)
{
    uint16_t *buf = heap_caps_malloc(w * h * sizeof(uint16_t), MALLOC_CAP_DMA);
    if (!buf) return;

    int filled = (int)((uint32_t)level * h / 255);
    for (int row = 0; row < h; row++) {
        uint16_t c = (row >= h - filled) ? fill_color : COLOR_DARK_GRAY;
        for (int col = 0; col < w; col++) buf[row * w + col] = c;
    }
    esp_lcd_panel_draw_bitmap(g_panel_handle, x, y, x + w, y + h, buf);
    heap_caps_free(buf);
}

static void update_hud(void)
{
    draw_bar_icon(HUD_BRI_X, HUD_BRI_Y, HUD_BAR_W, HUD_BAR_H,
                  (uint8_t)(g_brightness * 255 / 100), COLOR_YELLOW);
    draw_bar_icon(HUD_VOL_X, HUD_VOL_Y, HUD_BAR_W, HUD_BAR_H,
                  (uint8_t)(g_volume * 255 / 100), COLOR_GREEN);
}

/* -------------------------  Font  ------------------------- */

static const uint8_t font8x8_A[8] = {
    0x3C, 0x66, 0xC3, 0xC3, 0xFF, 0xC3, 0xC3, 0x00,
};

static void draw_letter_A(int cx, int cy, int scale, uint16_t fg, uint16_t bg)
{
    int w  = 8 * scale;
    int x0 = cx - w / 2;
    int y0 = cy - (8 * scale) / 2;

    uint16_t *buf = heap_caps_malloc(w * scale * sizeof(uint16_t), MALLOC_CAP_DMA);
    if (!buf) return;

    for (int row = 0; row < 8; row++) {
        uint8_t bits = font8x8_A[row];
        for (int sr = 0; sr < scale; sr++) {
            for (int col = 0; col < 8; col++) {
                uint16_t c = ((bits >> (7 - col)) & 1) ? fg : bg;
                for (int sc = 0; sc < scale; sc++)
                    buf[sr * w + col * scale + sc] = c;
            }
        }
        esp_lcd_panel_draw_bitmap(g_panel_handle,
                                  x0, y0 + row * scale,
                                  x0 + w, y0 + (row + 1) * scale, buf);
    }
    heap_caps_free(buf);
}

/* -------------------------  Touch  ------------------------- */

static void example_touch_callback(esp_lcd_touch_handle_t tp)
{
    BaseType_t woken = pdFALSE;
    if (touch_mux) xSemaphoreGiveFromISR(touch_mux, &woken);
    if (woken) portYIELD_FROM_ISR();
}

static void example_touch_task(void *arg)
{
    for (int i = 0; i < TOUCH_MAX_POINTS; i++) {
        g_dot_active[i] = false;
        g_dot_x[i] = g_dot_y[i] = -1;
    }

    uint16_t start_x = 0, start_y = 0, cur_x = 0, cur_y = 0;
    bool touching = false, dir_locked = false, is_horiz = false;

    while (1) {
        if (xSemaphoreTake(touch_mux, portMAX_DELAY) != pdTRUE) continue;

        uint8_t point_num = 0;
        if (esp_lcd_touch_read_data(touch_handle) != ESP_OK) continue;

        esp_lcd_touch_point_data_t pts[TOUCH_MAX_POINTS] = {0};
        esp_err_t ret = esp_lcd_touch_get_data(touch_handle, pts, &point_num, TOUCH_MAX_POINTS);

        /* Erase old dots */
        for (int i = 0; i < TOUCH_MAX_POINTS; i++) {
            if (g_dot_active[i]) {
                erase_touch_dot(g_dot_x[i], g_dot_y[i]);
                g_dot_active[i] = false;
            }
        }
        /* Draw new dots */
        if (ret == ESP_OK && point_num > 0) {
            for (int i = 0; i < point_num && i < TOUCH_MAX_POINTS; i++) {
                draw_filled_circle(pts[i].x, pts[i].y,
                                   TOUCH_DOT_RADIUS, TOUCH_DOT_COLOR, TOUCH_BG_COLOR);
                g_dot_x[i] = (int16_t)pts[i].x;
                g_dot_y[i] = (int16_t)pts[i].y;
                g_dot_active[i] = true;
                ESP_LOGI(TAG, "Touch[%d]: x=%u y=%u", i, pts[i].x, pts[i].y);
            }
        }

        /* Gesture recognition on first point */
        if (ret == ESP_OK && point_num > 0) {
            if (!touching) {
                start_x = pts[0].x; start_y = pts[0].y;
                touching = true; dir_locked = false;
            }
            cur_x = pts[0].x; cur_y = pts[0].y;

            if (!dir_locked) {
                int adx = abs((int)cur_x - (int)start_x);
                int ady = abs((int)cur_y - (int)start_y);
                if (adx > 15 || ady > 15) {
                    is_horiz = (adx >= ady);
                    dir_locked = true;
                }
            }

            if (dir_locked && !is_horiz && g_bri_mode == BRI_MODE_DIRECT) {
                int pct = (EXAMPLE_LCD_V_RES - (int)cur_y) * 100 / EXAMPLE_LCD_V_RES;
                if (pct != g_brightness) { set_brightness(pct); update_hud(); }
            }
        } else if (touching) {
            touching = false; dir_locked = false;

            int dx  = (int)cur_x - (int)start_x;
            int dy  = (int)cur_y - (int)start_y;
            int adx = abs(dx), ady = abs(dy);

            if (adx >= SWIPE_THRESHOLD || ady >= SWIPE_THRESHOLD) {
                if (!is_horiz) {
                    if (g_bri_mode == BRI_MODE_STEP) {
                        set_brightness(g_brightness + (dy < 0 ? 10 : -10));
                        update_hud();
                    }
                } else {
                    g_volume = (dx > 0)
                        ? ((g_volume > 90) ? 100 : g_volume + 10)
                        : ((g_volume < 10) ? 0   : g_volume - 10);
                    ESP_LOGI(TAG, "Volume -> %d%%", g_volume);
                    update_hud();
                }
            }
        }
    }
}

/* -------------------------  PSRAM / heap info  ------------------------- */

static void print_psram_info(void)
{
    size_t total = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    size_t free  = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);

    ESP_LOGI(TAG, "============= PSRAM =============");
    if (total == 0) {
        ESP_LOGW(TAG, "PSRAM not found – recording needs PSRAM enabled in menuconfig");
        ESP_LOGI(TAG, "=================================");
        return;
    }
    ESP_LOGI(TAG, "Total: %u KB  Free: %u KB  Used: %.1f%%",
             (unsigned)(total / 1024), (unsigned)(free / 1024),
             (float)(total - free) * 100.f / (float)total);

    uint8_t *t = heap_caps_malloc(1024, MALLOC_CAP_SPIRAM);
    if (t) { memset(t, 0xA5, 1024); heap_caps_free(t); }
    ESP_LOGI(TAG, "1 KB PSRAM test: %s", t ? "OK" : "FAIL");
    ESP_LOGI(TAG, "=================================");
}

/* -------------------------  Touch I2C init  ------------------------- */

static void init_touch_cst9217(void)
{
    ESP_LOGI(TAG, "Init CST9217 touch");
    touch_mux = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(touch_mux ? ESP_OK : ESP_ERR_NO_MEM);

    i2c_master_bus_config_t i2c_cfg = {
        .i2c_port             = EXAMPLE_TOUCH_I2C_NUM,
        .sda_io_num           = EXAMPLE_PIN_NUM_TOUCH_SDA,
        .scl_io_num           = EXAMPLE_PIN_NUM_TOUCH_SCL,
        .clk_source           = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt    = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t i2c_bus = NULL;
    ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_cfg, &i2c_bus));

    esp_lcd_panel_io_handle_t tp_io = NULL;
    esp_lcd_panel_io_i2c_config_t tp_io_cfg = ESP_LCD_TOUCH_IO_I2C_CST9217_CONFIG();
    tp_io_cfg.scl_speed_hz = EXAMPLE_TOUCH_I2C_CLK_HZ;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(i2c_bus, &tp_io_cfg, &tp_io));

    esp_lcd_touch_config_t tp_cfg = {
        .x_max = EXAMPLE_LCD_H_RES,
        .y_max = EXAMPLE_LCD_V_RES,
        .rst_gpio_num = EXAMPLE_PIN_NUM_TOUCH_RST,
        .int_gpio_num = EXAMPLE_PIN_NUM_TOUCH_INT,
        .levels = { .reset = 0, .interrupt = 0 },
        .flags  = {
            .swap_xy  = TOUCH_SWAP_XY,
            .mirror_x = TOUCH_MIRROR_X,
            .mirror_y = TOUCH_MIRROR_Y,
        },
        .interrupt_callback = example_touch_callback,
    };
    ESP_ERROR_CHECK(esp_lcd_touch_new_i2c_cst9217(tp_io, &tp_cfg, &touch_handle));

    ESP_LOGI(TAG, "CST9217 ready: SCL=%d SDA=%d RST=%d INT=%d",
             EXAMPLE_PIN_NUM_TOUCH_SCL, EXAMPLE_PIN_NUM_TOUCH_SDA,
             EXAMPLE_PIN_NUM_TOUCH_RST, EXAMPLE_PIN_NUM_TOUCH_INT);

    xTaskCreate(example_touch_task, "touch_task", 4096, NULL, 5, NULL);
}

/* -------------------------  I2S Audio  ------------------------- */

static int16_t mic_raw_to_pcm16(int32_t raw) { return (int16_t)(raw >> 16); }

static void init_i2s_tx(void)
{
    ESP_LOGI(TAG, "Init I2S TX (MAX98357A)");
    i2s_chan_config_t tx_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    ESP_ERROR_CHECK(i2s_new_channel(&tx_cfg, &tx_handle, NULL));

    i2s_std_config_t tx_std = {
        .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(I2S_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_SAMPLE_BITS, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = I2S_TX_BCLK_PIN,
            .ws   = I2S_TX_LRCK_PIN,
            .dout = I2S_TX_DIN_PIN,
            .din  = I2S_GPIO_UNUSED,
            .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false },
        },
    };
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx_handle, &tx_std));
    ESP_ERROR_CHECK(i2s_channel_enable(tx_handle));
}

static void init_i2s_rx(void)
{
    ESP_LOGI(TAG, "Init I2S RX (mic)");
    i2s_chan_config_t rx_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    ESP_ERROR_CHECK(i2s_new_channel(&rx_cfg, NULL, &rx_handle));

    i2s_std_config_t rx_std = {
        .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(I2S_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_RX_SAMPLE_BITS, I2S_RX_SLOT_MODE),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = I2S_RX_SCK_PIN,
            .ws   = I2S_RX_WS_PIN,
            .dout = I2S_GPIO_UNUSED,
            .din  = I2S_RX_SD_PIN,
            .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false },
        },
    };
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(rx_handle, &rx_std));
    ESP_ERROR_CHECK(i2s_channel_enable(rx_handle));

    size_t buf_bytes = RECORD_BUFFER_SIZE * sizeof(int16_t);
    record_buffer = (int16_t *)malloc(buf_bytes);
    if (!record_buffer)
        record_buffer = (int16_t *)heap_caps_malloc(buf_bytes, MALLOC_CAP_SPIRAM);
    if (!record_buffer)
        ESP_LOGE(TAG, "Record buffer alloc failed – enable PSRAM in menuconfig");
    else
        ESP_LOGI(TAG, "Record buffer: %u bytes", (unsigned)buf_bytes);
}

static void play_test_tone(uint32_t duration_ms)
{
    const int freq = 1000, buf_sz = 512;
    const int spc  = I2S_SAMPLE_RATE / freq;
    const int total = (int)((int64_t)I2S_SAMPLE_RATE * duration_ms / 1000);

    int16_t *ab = malloc(buf_sz * 2 * sizeof(int16_t));
    if (!ab) return;

    size_t bw = 0;
    for (int idx = 0; idx < total; ) {
        int n = (total - idx > buf_sz) ? buf_sz : (total - idx);
        for (int i = 0; i < n; i++) {
            float a = 2.f * (float)M_PI * ((idx + i) % spc) / spc;
            int16_t s = (int16_t)(sinf(a) * 29000);
            ab[i * 2] = ab[i * 2 + 1] = s;
        }
        i2s_channel_write(tx_handle, ab, n * 2 * sizeof(int16_t), &bw, portMAX_DELAY);
        idx += n;
    }
    memset(ab, 0, buf_sz * 2 * sizeof(int16_t));
    i2s_channel_write(tx_handle, ab, buf_sz * 2 * sizeof(int16_t), &bw, portMAX_DELAY);
    free(ab);
}

/* -------------------------  Online MP3 Streaming  ------------------------- */

#define URL_RING_SIZE       (16 * 1024)
#define URL_STREAM_BUF_SIZE (16 * 1024)

static int mp3_find_sync(const uint8_t *buf, int len)
{
    for (int i = 0; i < len - 1; i++)
        if (buf[i] == 0xFF && (buf[i + 1] & 0xE0) == 0xE0) return i;
    return -1;
}

static void i2s_set_sample_rate(uint32_t rate, uint16_t bits, i2s_slot_mode_t slot)
{
    ESP_ERROR_CHECK(i2s_channel_disable(tx_handle));
    i2s_std_clk_config_t  clk = I2S_STD_CLK_DEFAULT_CONFIG(rate);
    i2s_std_slot_config_t slc = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(bits, slot);
    ESP_ERROR_CHECK(i2s_channel_reconfig_std_clock(tx_handle, &clk));
    ESP_ERROR_CHECK(i2s_channel_reconfig_std_slot(tx_handle, &slc));
    ESP_ERROR_CHECK(i2s_channel_enable(tx_handle));
}

typedef struct {
    esp_http_client_handle_t client;
    StreamBufferHandle_t     stream_buf;
    volatile bool            done;
} http_reader_ctx_t;

static void http_reader_task(void *arg)
{
    http_reader_ctx_t *ctx = (http_reader_ctx_t *)arg;
    uint8_t *buf = malloc(2048);
    if (!buf) { ctx->done = true; vTaskDelete(NULL); return; }

    size_t total = 0;
    while (1) {
        int got = esp_http_client_read(ctx->client, (char *)buf, 2048);
        if (got <= 0) { ESP_LOGI(TAG, "http_rd: EOF total=%u", (unsigned)total); break; }
        total += (size_t)got;
        size_t sent = xStreamBufferSend(ctx->stream_buf, buf, (size_t)got, pdMS_TO_TICKS(10000));
        if (sent == 0) { ESP_LOGE(TAG, "http_rd: send timeout"); break; }
    }
    free(buf);
    ctx->done = true;
    vTaskDelete(NULL);
}

static void play_recording_task(void *arg); /* forward */

static void play_url_mp3_task(void *arg)
{
    if (is_playing) { vTaskDelete(NULL); return; }
    is_playing = true;
    ESP_LOGI(TAG, "Streaming: %s", TOUCH9_URL);

    mp3dec_t          *dec = NULL;
    uint8_t           *ring = NULL;
    int16_t           *pcm  = NULL;
    http_reader_ctx_t *ctx  = NULL;
    int last_hz = 0;

    /* ring: try PSRAM first, fall back to internal RAM */
    ring = heap_caps_malloc(URL_RING_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!ring) ring = malloc(URL_RING_SIZE);

    pcm  = heap_caps_malloc(MINIMP3_MAX_SAMPLES_PER_FRAME * 2 * sizeof(int16_t),
                            MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    dec  = malloc(sizeof(mp3dec_t));
    ctx  = malloc(sizeof(http_reader_ctx_t));

    if (!ring || !pcm || !dec || !ctx) { ESP_LOGE(TAG, "OOM"); goto done; }

    {
        esp_http_client_config_t hcfg = {
            .url                         = TOUCH9_URL,
            .method                      = HTTP_METHOD_GET,
            .timeout_ms                  = 15000,
            .buffer_size                 = 4096,
            .max_redirection_count       = 5,
            .skip_cert_common_name_check = true,
        };
        ctx->client = esp_http_client_init(&hcfg);
    }

    bool connected = false;
    for (int r = 0; r < 5; r++) {
        if (esp_http_client_open(ctx->client, 0) != ESP_OK) goto cleanup;
        esp_http_client_fetch_headers(ctx->client);
        int st = esp_http_client_get_status_code(ctx->client);
        if (st >= 300 && st < 400) {
            esp_http_client_set_redirection(ctx->client);
            esp_http_client_close(ctx->client);
        } else { connected = (st == 200); break; }
    }
    if (!connected) { ESP_LOGE(TAG, "HTTP not 200"); goto cleanup; }

    ctx->stream_buf = xStreamBufferCreate(URL_STREAM_BUF_SIZE, 1);
    ctx->done = false;
    if (!ctx->stream_buf) goto cleanup;

    xTaskCreate(http_reader_task, "http_rd", 8192, ctx, 7, NULL);

    mp3dec_init(dec);
    size_t fill = 0;
    while (1) {
        if (fill < URL_RING_SIZE) {
            size_t got = xStreamBufferReceive(ctx->stream_buf, ring + fill,
                                              URL_RING_SIZE - fill, pdMS_TO_TICKS(200));
            fill += got;
            if (got == 0 && ctx->done && xStreamBufferIsEmpty(ctx->stream_buf)) break;
        }
        if (fill == 0) continue;

        mp3dec_frame_info_t info;
        int samples = mp3dec_decode_frame(dec, ring, (int)fill, pcm, &info);

        if (info.frame_bytes == 0) {
            int sync = mp3_find_sync(ring + 1, (int)fill - 1);
            if (sync >= 0) {
                int skip = sync + 1;
                memmove(ring, ring + skip, fill - skip);
                fill -= (size_t)skip;
            } else { ring[0] = ring[fill - 1]; fill = 1; }
            continue;
        }
        if (info.frame_bytes > (int)fill) {
            int to_skip = info.frame_bytes - (int)fill;
            fill = 0;
            uint8_t tmp[512];
            while (to_skip > 0) {
                int want = (to_skip < (int)sizeof(tmp)) ? to_skip : (int)sizeof(tmp);
                size_t got = xStreamBufferReceive(ctx->stream_buf, tmp,
                                                  (size_t)want, pdMS_TO_TICKS(5000));
                if (got == 0) break;
                to_skip -= (int)got;
            }
            continue;
        }
        memmove(ring, ring + info.frame_bytes, fill - info.frame_bytes);
        fill -= (size_t)info.frame_bytes;
        if (samples <= 0) continue;

        if (info.hz > 0 && info.hz != last_hz) {
            i2s_set_sample_rate((uint32_t)info.hz, 16, I2S_SLOT_MODE_STEREO);
            last_hz = info.hz;
        }
        for (int i = 0; i < samples * info.channels; i++) {
            int32_t s = (int32_t)pcm[i] * g_volume / 100;
            pcm[i] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
        }
        if (info.channels == 1)
            for (int i = samples - 1; i >= 0; i--)
                pcm[i * 2 + 1] = pcm[i * 2] = pcm[i];

        if (g_stream_paused) {
            int16_t silence[256] = {0};
            size_t w = 0;
            while (g_stream_paused)
                i2s_channel_write(tx_handle, silence, sizeof(silence), &w, pdMS_TO_TICKS(50));
        }
        size_t written = 0;
        i2s_channel_write(tx_handle, pcm,
                          (size_t)(samples * 2 * sizeof(int16_t)), &written, portMAX_DELAY);
    }

    g_stream_paused = false;
    while (!ctx->done) vTaskDelay(pdMS_TO_TICKS(10));

    { int16_t silence[512] = {0}; size_t w = 0;
      i2s_channel_write(tx_handle, silence, sizeof(silence), &w, portMAX_DELAY); }

    vStreamBufferDelete(ctx->stream_buf);
cleanup:
    esp_http_client_close(ctx->client);
    esp_http_client_cleanup(ctx->client);
    i2s_set_sample_rate(I2S_SAMPLE_RATE, I2S_SAMPLE_BITS, I2S_SLOT_MODE_STEREO);
done:
    free(dec); free(ring); free(pcm); free(ctx);
    is_playing = false;
    vTaskDelete(NULL);
}

/* -------------------------  Recording  ------------------------- */

static void start_recording_task(void *arg)
{
    if (!record_buffer) { ESP_LOGE(TAG, "No record buffer"); vTaskDelete(NULL); return; }
    if (is_recording)   { vTaskDelete(NULL); return; }

    ESP_LOGI(TAG, "Recording...");
    is_recording = true; has_recording = false; recorded_samples = 0;

    int32_t *tmp = malloc(512 * sizeof(int32_t));
    if (!tmp) { is_recording = false; vTaskDelete(NULL); return; }

    size_t  bw = 0;
    int64_t t0 = esp_timer_get_time(), t_log = t0;

    while (is_recording && recorded_samples < RECORD_BUFFER_SIZE) {
        if (i2s_channel_read(rx_handle, tmp, 512 * sizeof(int32_t), &bw, 100) == ESP_OK && bw > 0) {
            size_t n = bw / sizeof(int32_t);
            for (size_t i = 1; i < n && recorded_samples < RECORD_BUFFER_SIZE - 1; i += 2) {
                int16_t s = mic_raw_to_pcm16(tmp[i]);
                record_buffer[recorded_samples++] = s;
                record_buffer[recorded_samples++] = s;
            }
        }
        int64_t now = esp_timer_get_time();
        if (now - t_log >= 1000000) {
            ESP_LOGI(TAG, "Recording %.1f s", (now - t0) / 1e6f);
            t_log = now;
        }
    }
    free(tmp);
    is_recording  = false;
    has_recording = (recorded_samples > 0);
    ESP_LOGI(TAG, "Recorded %u samples", (unsigned)recorded_samples);

    if (has_recording) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        xTaskCreate(play_recording_task, "play_task", 8192, NULL, 5, NULL);
    }
    vTaskDelete(NULL);
}

static void play_recording_task(void *arg)
{
    if (!has_recording || !record_buffer || recorded_samples == 0) {
        ESP_LOGW(TAG, "No recording"); vTaskDelete(NULL); return;
    }
    if (is_playing) { vTaskDelete(NULL); return; }
    is_playing = true;

    const size_t chunk = 1024;
    int16_t *out = malloc(chunk * sizeof(int16_t));
    if (!out) { is_playing = false; vTaskDelete(NULL); return; }

    /* Normalize */
    int16_t peak = 1;
    for (size_t i = 0; i < recorded_samples; i++) {
        int16_t v = record_buffer[i] < 0 ? -record_buffer[i] : record_buffer[i];
        if (v > peak) peak = v;
    }
    float norm = (32767.f * 0.9f) / (float)peak;
    if (norm > 64.f) norm = 64.f;
    float gain = norm * g_volume / 100.f;

    size_t bw = 0, off = 0;
    while (off < recorded_samples) {
        size_t n = (recorded_samples - off > chunk) ? chunk : (recorded_samples - off);
        for (size_t i = 0; i < n; i++) {
            int32_t s = (int32_t)((float)record_buffer[off + i] * gain);
            out[i] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
        }
        i2s_channel_write(tx_handle, out, n * sizeof(int16_t), &bw, portMAX_DELAY);
        off += n;
    }
    free(out);

    int16_t silence[1024] = {0};
    for (int i = 0; i < 4; i++)
        i2s_channel_write(tx_handle, silence, sizeof(silence), &bw, portMAX_DELAY);

    i2s_channel_disable(tx_handle);
    vTaskDelay(pdMS_TO_TICKS(50));
    i2s_channel_enable(tx_handle);

    is_playing = false;
    ESP_LOGI(TAG, "Playback done");
    vTaskDelete(NULL);
}

/* -------------------------  Wi-Fi + HTTP Server  ------------------------- */

typedef struct {
    char     riff[4]; uint32_t file_size; char wave[4];
    char     fmt[4];  uint32_t fmt_size;
    uint16_t audio_format; uint16_t num_channels;
    uint32_t sample_rate;  uint32_t byte_rate;
    uint16_t block_align;  uint16_t bits_per_sample;
    char     data[4]; uint32_t data_size;
} __attribute__((packed)) wav_header_t;

static EventGroupHandle_t s_wifi_event_group;
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1

static void wifi_event_handler(void *arg, esp_event_base_t base,
                               int32_t id, void *data)
{
    static int retry = 0;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if (retry++ < WIFI_MAX_RETRY) esp_wifi_connect();
        else xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "WiFi IP: " IPSTR, IP2STR(&ev->ip_info.ip));
        retry = 0;
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

static void wifi_init_sta(void)
{
    s_wifi_event_group = xEventGroupCreate();
    esp_netif_init();
    esp_event_loop_create_default();
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&cfg);

    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                        &wifi_event_handler, NULL, NULL);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                        &wifi_event_handler, NULL, NULL);

    wifi_config_t wc = { .sta = { .ssid = WIFI_SSID, .password = WIFI_PASSWORD } };
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_set_config(WIFI_IF_STA, &wc);
    esp_wifi_start();

    EventBits_t bits = xEventGroupWaitBits(s_wifi_event_group,
        WIFI_CONNECTED_BIT | WIFI_FAIL_BIT, pdFALSE, pdFALSE, pdMS_TO_TICKS(15000));
    if (bits & WIFI_CONNECTED_BIT) ESP_LOGI(TAG, "WiFi ready");
    else                           ESP_LOGE(TAG, "WiFi failed");
}

static esp_err_t index_handler(httpd_req_t *req)
{
    char html[512];
    if (has_recording && recorded_samples > 0) {
        float dur = (float)(recorded_samples / 2) / I2S_SAMPLE_RATE;
        snprintf(html, sizeof(html),
            "<html><meta charset='utf-8'><body style='text-align:center;padding:40px'>"
            "<h2>ESP32-S3 Recorder</h2>"
            "<p>&#10004; Recording: <b>%.1f s</b></p>"
            "<a href='/record.wav' style='padding:12px 24px;background:#4CAF50;color:white;"
            "border-radius:8px;text-decoration:none'>&#11015; Download WAV</a>"
            "</body></html>", dur);
    } else {
        snprintf(html, sizeof(html),
            "<html><meta charset='utf-8'><body style='text-align:center;padding:40px'>"
            "<h2>ESP32-S3 Recorder</h2><p>No recording yet.</p>"
            "<p>Hold <b>GPIO0</b> to record, release to stop.</p>"
            "</body></html>");
    }
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_sendstr(req, html);
}

static esp_err_t wav_download_handler(httpd_req_t *req)
{
    if (!has_recording || !record_buffer || recorded_samples == 0) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "No recording"); return ESP_OK;
    }
    int16_t peak = 1;
    for (size_t i = 0; i < recorded_samples; i++) {
        int16_t v = record_buffer[i] < 0 ? -record_buffer[i] : record_buffer[i];
        if (v > peak) peak = v;
    }
    float norm = (32767.f * 0.9f) / (float)peak;
    if (norm > 64.f) norm = 64.f;
    float gain = norm * g_volume / 100.f;

    size_t mono = recorded_samples / 2;
    uint32_t dsz = (uint32_t)(mono * sizeof(int16_t));
    wav_header_t hdr = {
        .riff = {'R','I','F','F'}, .file_size = 36 + dsz,
        .wave = {'W','A','V','E'}, .fmt  = {'f','m','t',' '}, .fmt_size = 16,
        .audio_format = 1, .num_channels = 1, .sample_rate = I2S_SAMPLE_RATE,
        .byte_rate = I2S_SAMPLE_RATE * 2, .block_align = 2, .bits_per_sample = 16,
        .data = {'d','a','t','a'}, .data_size = dsz,
    };
    httpd_resp_set_type(req, "audio/wav");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"record.wav\"");
    char ls[20]; snprintf(ls, sizeof(ls), "%lu", (unsigned long)(sizeof(hdr) + dsz));
    httpd_resp_set_hdr(req, "Content-Length", ls);
    httpd_resp_send_chunk(req, (const char *)&hdr, sizeof(hdr));

    const size_t CHUNK = 512;
    int16_t *buf = malloc(CHUNK * sizeof(int16_t));
    if (!buf) { httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OOM"); return ESP_OK; }
    size_t off = 0;
    while (off < mono) {
        size_t n = (mono - off > CHUNK) ? CHUNK : (mono - off);
        for (size_t i = 0; i < n; i++) {
            int32_t s = (int32_t)((float)record_buffer[(off + i) * 2] * gain);
            buf[i] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
        }
        httpd_resp_send_chunk(req, (const char *)buf, n * sizeof(int16_t));
        off += n;
    }
    free(buf);
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

static void start_http_server(void)
{
    httpd_handle_t srv = NULL;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    if (httpd_start(&srv, &cfg) != ESP_OK) { ESP_LOGE(TAG, "HTTP start failed"); return; }

    httpd_uri_t idx = { .uri = "/",          .method = HTTP_GET, .handler = index_handler };
    httpd_uri_t wav = { .uri = "/record.wav", .method = HTTP_GET, .handler = wav_download_handler };
    httpd_register_uri_handler(srv, &idx);
    httpd_register_uri_handler(srv, &wav);
    ESP_LOGI(TAG, "HTTP server started");
}

/* -------------------------  Capacitive Touch Button (GPIO9)  -------------- */

static uint32_t s_touch_baseline = 0;

static void init_touch_button(void)
{
    ESP_ERROR_CHECK(touch_pad_init());
    ESP_ERROR_CHECK(touch_pad_config(TOUCH_BUTTON_CHANNEL));

    touch_pad_denoise_t denoise = {
        .grade     = TOUCH_PAD_DENOISE_BIT4,
        .cap_level = TOUCH_PAD_DENOISE_CAP_L4,
    };
    ESP_ERROR_CHECK(touch_pad_denoise_set_config(&denoise));
    ESP_ERROR_CHECK(touch_pad_denoise_enable());

    touch_pad_set_fsm_mode(TOUCH_FSM_MODE_TIMER);
    touch_pad_fsm_start();
    vTaskDelay(pdMS_TO_TICKS(500));

    for (int r = 0; r < 10; r++) {
        touch_pad_read_benchmark(TOUCH_BUTTON_CHANNEL, &s_touch_baseline);
        if (s_touch_baseline > 0) break;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    uint32_t thresh = (uint32_t)(s_touch_baseline * TOUCH_BUTTON_SENSITIVITY);
    touch_pad_set_thresh(TOUCH_BUTTON_CHANNEL, thresh);
    ESP_LOGI(TAG, "Touch pad GPIO9: baseline=%lu thresh=%lu",
             (unsigned long)s_touch_baseline, (unsigned long)thresh);
}

static bool touch_button_is_pressed(void)
{
    if (s_touch_baseline == 0) return false;
    uint32_t val = 0;
    touch_pad_read_raw_data(TOUCH_BUTTON_CHANNEL, &val);
    return (val > s_touch_baseline &&
            (val - s_touch_baseline) > (uint32_t)(s_touch_baseline * TOUCH_BUTTON_SENSITIVITY));
}

/* -------------------------  Button Task  ---------------------------------- */

static void button_task(void *arg)
{
    bool last_wake = false, last_vol = false, last_touch = false;

    while (1) {
        bool wake  = (gpio_get_level(BTN_WAKE_PIN)   == 0);
        bool vol   = (gpio_get_level(BTN_VOL_UP_PIN) == 0);
        bool touch = touch_button_is_pressed();

        if (wake && !last_wake && !is_recording)
            xTaskCreate(start_recording_task, "rec_task", 8192, NULL, 5, NULL);

        if (!wake && last_wake && is_recording) {
            ESP_LOGI(TAG, "GPIO0 released -> stop recording");
            is_recording = false;
        }

        if (vol && !last_vol) {
            if (is_playing) {
                g_stream_paused = !g_stream_paused;
                ESP_LOGI(TAG, "GPIO40 -> stream %s", g_stream_paused ? "PAUSED" : "RESUMED");
            } else {
                xTaskCreate(play_recording_task, "play_task", 8192, NULL, 5, NULL);
            }
        }

        if (touch && !last_touch) {
#if TOUCH9_ACTION == 1
            xTaskCreate(play_recording_task, "play_task", 8192, NULL, 5, NULL);
#elif TOUCH9_ACTION == 3
            ESP_LOGI(TAG, "Touch GPIO9 -> stream online MP3");
            xTaskCreate(play_url_mp3_task, "url_mp3", 32768, NULL, 5, NULL);
#endif
        }

        last_wake  = wake;
        last_vol   = vol;
        last_touch = touch;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

/* -------------------------  Button Init  ---------------------------------- */

static void init_buttons(void)
{
    gpio_config_t bc = {
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
        .pin_bit_mask = (1ULL << BTN_WAKE_PIN) | (1ULL << BTN_VOL_UP_PIN),
    };
    ESP_ERROR_CHECK(gpio_config(&bc));

    init_touch_button();

    xTaskCreate(button_task, "btn_task", 4096, NULL, 4, NULL);
    ESP_LOGI(TAG, "Buttons: GPIO0=record  GPIO40=play  GPIO9=touch-stream");
}

/* -------------------------  app_main  ------------------------------------- */

void app_main(void)
{
    ESP_LOGI(TAG, "=== CO5300 + CST9217 + Audio Demo ===");
    print_psram_info();

    /* ---- Backlight ---- */
    gpio_config_t bk_cfg = {
        .mode         = GPIO_MODE_OUTPUT,
        .pin_bit_mask = (1ULL << EXAMPLE_PIN_NUM_BK_LIGHT_LEDA) |
                        (1ULL << EXAMPLE_PIN_NUM_BK_LIGHT_LEDK),
    };
    ESP_ERROR_CHECK(gpio_config(&bk_cfg));
    ESP_ERROR_CHECK(gpio_set_level(EXAMPLE_PIN_NUM_BK_LIGHT_LEDA, 1));
    ESP_ERROR_CHECK(gpio_set_level(EXAMPLE_PIN_NUM_BK_LIGHT_LEDK, 0));
    ESP_LOGI(TAG, "Backlight ON");

    /* ---- QSPI bus ---- */
    spi_bus_config_t buscfg = CO5300_PANEL_BUS_QSPI_CONFIG(
        EXAMPLE_PIN_NUM_LCD_PCLK,
        EXAMPLE_PIN_NUM_LCD_DATA0,
        EXAMPLE_PIN_NUM_LCD_DATA1,
        EXAMPLE_PIN_NUM_LCD_DATA2,
        EXAMPLE_PIN_NUM_LCD_DATA3,
        EXAMPLE_LCD_H_RES * 80 * sizeof(uint16_t));
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &buscfg, SPI_DMA_CH_AUTO));

    /* ---- LCD IO ---- */
    esp_lcd_panel_io_spi_config_t io_cfg = CO5300_PANEL_IO_QSPI_CONFIG(
        EXAMPLE_PIN_NUM_LCD_CS,
        example_on_color_trans_done,
        NULL);
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(
        (esp_lcd_spi_bus_handle_t)LCD_HOST, &io_cfg, &g_io_handle));

    /* ---- CO5300 panel ---- */
    co5300_vendor_config_t vendor = {
        .init_cmds      = lcd_init_cmds,
        .init_cmds_size = sizeof(lcd_init_cmds) / sizeof(co5300_lcd_init_cmd_t),
        .flags          = { .use_qspi_interface = 1 },
    };
    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = EXAMPLE_PIN_NUM_LCD_RST,
        .rgb_ele_order  = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = EXAMPLE_LCD_BIT_PER_PIXEL,
        .vendor_config  = &vendor,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_co5300(g_io_handle, &panel_cfg, &g_panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(g_panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(g_panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(g_panel_handle, 6, 0)); /* CO5300 col offset */
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(g_panel_handle, true));
    ESP_LOGI(TAG, "LCD ready (%dx%d)", EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES);

    /* Red background + HUD + centre 'A' */
    lcd_fill_color(g_panel_handle, TOUCH_BG_COLOR);
    update_hud();
    draw_letter_A(EXAMPLE_LCD_H_RES / 2, EXAMPLE_LCD_V_RES / 2, 3, 0xFFFF, TOUCH_BG_COLOR);

    /* ---- Touch ---- */
    init_touch_cst9217();

    /* ---- Audio ---- */
    init_i2s_tx();
    init_i2s_rx();
    play_test_tone(500);

    /* ---- NVS + WiFi + HTTP ---- */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
    wifi_init_sta();
    start_http_server();

    /* ---- Buttons (GPIO0, GPIO40, GPIO9 touch) ---- */
    init_buttons();

    ESP_LOGI(TAG, "All init done – system running");
}
