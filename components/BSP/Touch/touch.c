#include <stdio.h>
#include "touch.h"
#include "esp_lcd_touch_cst9217.h"
#include "driver/i2c_master.h"
#include "esp_log.h"

static const char *TAG = "Touch";

void Touch_Init(esp_lcd_touch_handle_t *touch_handle)
{
    ESP_LOGI(TAG, "Init I2C for CST9217: SCL=%d SDA=%d RST=%d INT=%d",
             TOUCH_I2C_SCL, TOUCH_I2C_SDA, TOUCH_I2C_RST, TOUCH_I2C_INT);

    i2c_master_bus_handle_t i2c_bus_handle;
    i2c_master_bus_config_t bus_config = {
        .i2c_port                   = I2C_NUM_0,
        .sda_io_num                 = TOUCH_I2C_SDA,
        .scl_io_num                 = TOUCH_I2C_SCL,
        .clk_source                 = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt          = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_config, &i2c_bus_handle));

    esp_lcd_panel_io_handle_t tp_io_handle = NULL;
    esp_lcd_panel_io_i2c_config_t tp_io_config = ESP_LCD_TOUCH_IO_I2C_CST9217_CONFIG();
    /* 1 MHz I2C：CST9217 支持，读取延迟从 ~400 µs 降到 ~160 µs，减少触摸回调阻塞时间 */
    tp_io_config.scl_speed_hz = 1000000;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(i2c_bus_handle, &tp_io_config, &tp_io_handle));

    esp_lcd_touch_config_t tp_cfg = {
        .x_max        = 466,
        .y_max        = 466,
        .rst_gpio_num = TOUCH_I2C_RST,
        .int_gpio_num = TOUCH_I2C_INT,
        .levels = {
            .reset     = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy  = 0,
            .mirror_x = 1,
            .mirror_y = 1,
        },
    };

    ESP_LOGI(TAG, "Init CST9217...");
    ESP_ERROR_CHECK(esp_lcd_touch_new_i2c_cst9217(tp_io_handle, &tp_cfg, touch_handle));
    ESP_LOGI(TAG, "Touch ready");
}
