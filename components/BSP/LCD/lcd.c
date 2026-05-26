#include "lcd.h"
#include "freertos/semphr.h"
#include "esp_attr.h"

static const char *TAG = "LCD";
static esp_lcd_panel_handle_t s_panel_handle = NULL;

/* ---- TE (Tearing Effect) semaphore ---- */
static SemaphoreHandle_t s_te_sem = NULL;

static void IRAM_ATTR te_isr_handler(void *arg)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_te_sem, &woken);
    if (woken) portYIELD_FROM_ISR();
}

void LCD_WaitTE(void)
{
    if (s_te_sem) {
        xSemaphoreTake(s_te_sem, pdMS_TO_TICKS(20));
    }
}

/* ---- LEDC backlight (LEDK = GPIO20, low = bright → invert duty) ---- */
#define LCD_LEDC_TIMER      LEDC_TIMER_0
#define LCD_LEDC_CHANNEL    LEDC_CHANNEL_0
#define LCD_LEDC_SPEED_MODE LEDC_LOW_SPEED_MODE
#define LCD_LEDC_FREQ_HZ    5000
#define LCD_LEDC_RESOLUTION LEDC_TIMER_10_BIT   /* 0–1023 */

static bool s_ledc_initialized = false;

static void lcd_backlight_ledc_init(void)
{
    ledc_timer_config_t timer_cfg = {
        .speed_mode      = LCD_LEDC_SPEED_MODE,
        .duty_resolution = LCD_LEDC_RESOLUTION,
        .timer_num       = LCD_LEDC_TIMER,
        .freq_hz         = LCD_LEDC_FREQ_HZ,
        .clk_cfg         = LEDC_AUTO_CLK,
    };
    ledc_timer_config(&timer_cfg);

    ledc_channel_config_t ch_cfg = {
        .gpio_num   = EXAMPLE_PIN_NUM_BK_LIGHT,
        .speed_mode = LCD_LEDC_SPEED_MODE,
        .channel    = LCD_LEDC_CHANNEL,
        .timer_sel  = LCD_LEDC_TIMER,
        .duty       = 0,
        .hpoint     = 0,
    };
    ledc_channel_config(&ch_cfg);
    s_ledc_initialized = true;
}

void LCD_SetBacklight(uint8_t percent)
{
    if (!s_ledc_initialized) lcd_backlight_ledc_init();
    if (percent > 100) percent = 100;
    /* LEDK 低电平亮，反转占空比 */
    uint32_t duty = ((100 - percent) * ((1 << 10) - 1)) / 100;
    ledc_set_duty(LCD_LEDC_SPEED_MODE, LCD_LEDC_CHANNEL, duty);
    ledc_update_duty(LCD_LEDC_SPEED_MODE, LCD_LEDC_CHANNEL);
}

void LCD_SetPanelBrightness(uint8_t percent)
{
    if (percent > 100) percent = 100;
    if (s_panel_handle) {
        esp_lcd_panel_co5300_set_brightness(s_panel_handle, percent);
    } else {
        LCD_SetBacklight(percent);
    }
}

/* ---- DMA 完成回调：通知 LVGL 缓冲区可以重用 ---- */
static lcd_flush_done_cb_t s_flush_done_cb  = NULL;
static void               *s_flush_done_ctx = NULL;

void LCD_SetFlushDoneCallback(lcd_flush_done_cb_t cb, void *ctx)
{
    s_flush_done_cb  = cb;
    s_flush_done_ctx = ctx;
}

static bool example_on_color_trans_done(esp_lcd_panel_io_handle_t panel_io,
                                        esp_lcd_panel_io_event_data_t *edata,
                                        void *user_ctx)
{
    /* DMA 传输完毕 → 通知 LVGL 该缓冲区可再次渲染 */
    if (s_flush_done_cb) {
        s_flush_done_cb(s_flush_done_ctx);
    }
    return false;
}

static const co5300_lcd_init_cmd_t lcd_init_cmds[] = {
    {0xFE, (uint8_t[]){0x00}, 1, 0},
    {0xC4, (uint8_t[]){0x80}, 1, 0},                   /* QSPI mode */
    {0x3A, (uint8_t[]){0x55}, 1, 0},                   /* RGB565    */
    {0x35, (uint8_t[]){0x00}, 1, 0},
    {0x53, (uint8_t[]){0x20}, 1, 0},
    {0x51, (uint8_t[]){0xFF}, 1, 0},
    {0x63, (uint8_t[]){0xFF}, 1, 0},
    {0x2A, (uint8_t[]){0x00, 0x06, 0x01, 0xD7}, 4, 0}, /* Column 6~471 */
    {0x2B, (uint8_t[]){0x00, 0x00, 0x01, 0xD1}, 4, 0}, /* Row   0~465  */
    {0x11, (uint8_t[]){0x00}, 0, 60},                  /* Sleep out    */
    {0x29, (uint8_t[]){0x00}, 0, 0},                   /* Display on   */
};

void LCD_Init(esp_lcd_panel_handle_t *panel_handle)
{
    /* ---- Step 1: Backlight GPIOs ---- */
    ESP_LOGI(TAG, "Configure backlight GPIOs");
    gpio_config_t bk_gpio_config = {
        .mode         = GPIO_MODE_OUTPUT,
        .pin_bit_mask = (1ULL << EXAMPLE_PIN_NUM_BK_LEDA) |
                        (1ULL << EXAMPLE_PIN_NUM_BK_LIGHT),
    };
    ESP_ERROR_CHECK(gpio_config(&bk_gpio_config));
    ESP_ERROR_CHECK(gpio_set_level(EXAMPLE_PIN_NUM_BK_LEDA,  1)); /* always HIGH */
    ESP_ERROR_CHECK(gpio_set_level(EXAMPLE_PIN_NUM_BK_LIGHT, 0)); /* LOW = ON    */
    ESP_LOGI(TAG, "Backlight ON");

    /* ---- Step 2: QSPI bus ---- */
    ESP_LOGI(TAG, "Initialize QSPI bus");
    const spi_bus_config_t buscfg = CO5300_PANEL_BUS_QSPI_CONFIG(
        EXAMPLE_PIN_NUM_SCLK,
        EXAMPLE_PIN_NUM_LCD_DATA0,
        EXAMPLE_PIN_NUM_LCD_DATA1,
        EXAMPLE_PIN_NUM_LCD_DATA2,
        EXAMPLE_PIN_NUM_LCD_DATA3,
        EXAMPLE_LCD_H_RES * EXAMPLE_LVGL_DRAW_BUF_LINES * sizeof(uint16_t));
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &buscfg, SPI_DMA_CH_AUTO));

    /* ---- Step 3: Panel IO ---- */
    ESP_LOGI(TAG, "Install panel IO, QSPI pclk=%u MHz",
             (unsigned)(EXAMPLE_LCD_PIXEL_CLOCK_HZ / 1000000));
    esp_lcd_panel_io_handle_t io_handle = NULL;
    const esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = EXAMPLE_PIN_NUM_LCD_CS,
        .dc_gpio_num = -1,
        .spi_mode = 0,
        .pclk_hz = EXAMPLE_LCD_PIXEL_CLOCK_HZ,
        .trans_queue_depth = 10,
        .on_color_trans_done = example_on_color_trans_done,
        .user_ctx = NULL,
        .lcd_cmd_bits = EXAMPLE_LCD_CMD_BITS * 4,
        .lcd_param_bits = EXAMPLE_LCD_PARAM_BITS,
        .flags = {
            .quad_mode = true,
        },
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(
        (esp_lcd_spi_bus_handle_t)LCD_HOST, &io_config, &io_handle));

    /* ---- Step 4: CO5300 driver ---- */
    ESP_LOGI(TAG, "Install CO5300 panel driver");
    co5300_vendor_config_t vendor_config = {
        .init_cmds      = lcd_init_cmds,
        .init_cmds_size = sizeof(lcd_init_cmds) / sizeof(co5300_lcd_init_cmd_t),
        .flags          = { .use_qspi_interface = 1 },
    };
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = EXAMPLE_PIN_NUM_LCD_RST,
        .rgb_ele_order  = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = EXAMPLE_LCD_BIT_PER_PIXEL,
        .vendor_config  = &vendor_config,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_co5300(io_handle, &panel_config, panel_handle));

    ESP_ERROR_CHECK(esp_lcd_panel_reset(*panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(*panel_handle));
    s_panel_handle = *panel_handle;
    /* CO5300 列起始偏移 6（2A 命令：0x0006 ~ 0x01D7） */
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(*panel_handle, 6, 0));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(*panel_handle, true));

    /* ---- TE (GPIO10) 中断初始化 ---- */
    s_te_sem = xSemaphoreCreateBinary();
    gpio_config_t te_cfg = {
        .pin_bit_mask = (1ULL << EXAMPLE_PIN_NUM_LCD_TE),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLDOWN_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_POSEDGE,   /* 上升沿 = 垂直消隐开始 */
    };
    ESP_ERROR_CHECK(gpio_config(&te_cfg));
    esp_err_t isr_ret = gpio_install_isr_service(0);
    if (isr_ret != ESP_OK && isr_ret != ESP_ERR_INVALID_STATE) {
        ESP_ERROR_CHECK(isr_ret);
    }
    ESP_ERROR_CHECK(gpio_isr_handler_add(EXAMPLE_PIN_NUM_LCD_TE, te_isr_handler, NULL));
    ESP_LOGI(TAG, "TE (GPIO%d) interrupt enabled", EXAMPLE_PIN_NUM_LCD_TE);

    ESP_LOGI(TAG, "LCD ready (%dx%d)", EXAMPLE_LCD_H_RES, EXAMPLE_LCD_V_RES);
}
