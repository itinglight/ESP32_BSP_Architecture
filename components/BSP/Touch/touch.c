#include <stdio.h>
#include "touch.h"
#include "esp_lcd_touch_cst816s.h"
#include "driver/i2c_master.h"
#include "esp_log.h"

static const char *TAG = "Touch";

void Touch_Init(esp_lcd_touch_handle_t *touch_handle)
{
    ESP_LOGI(TAG, "Initializing I2C master bus for touch...");

    // 创建 I2C 总线句柄
    i2c_master_bus_handle_t i2c_bus_handle;
    i2c_master_bus_config_t bus_config = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = TOUCH_I2C_SDA,
        .scl_io_num = TOUCH_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_config, &i2c_bus_handle));
    ESP_LOGI(TAG, "I2C master bus initialized successfully");

    // 触摸 IO 配置
    esp_lcd_panel_io_handle_t tp_io_handle = NULL;
    esp_lcd_panel_io_i2c_config_t tp_io_config = ESP_LCD_TOUCH_IO_I2C_CST816S_CONFIG();
    
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(i2c_bus_handle, 
                                              &tp_io_config, 
                                              &tp_io_handle));

    // 触摸控制器配置
    esp_lcd_touch_config_t tp_cfg = {
        .x_max = 360,
        .y_max = 360,
        .rst_gpio_num = TOUCH_I2C_RST,
        .int_gpio_num = TOUCH_I2C_INT,
        .levels = {
            .reset = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy = 0,
            .mirror_x = 0,
            .mirror_y = 0,
        },
    };

    // 创建触摸控制器实例
    ESP_LOGI(TAG, "Initializing CST816S touch controller...");
    ESP_ERROR_CHECK(esp_lcd_touch_new_i2c_cst816s(tp_io_handle, &tp_cfg, touch_handle));
    
    ESP_LOGI(TAG, "Touch initialized successfully");
}
