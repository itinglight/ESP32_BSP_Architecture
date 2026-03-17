/*
 * Custom Brookesia stylesheet for 360x360 display
 */
#pragma once

#include "esp_brookesia.hpp"
#include "systems/phone/widgets/status_bar/esp_brookesia_status_bar.hpp"

// 为 360x360 小屏幕优化的状态栏配置
constexpr ESP_Brookesia_StatusBarData_t CUSTOM_360_STATUS_BAR_DATA()
{
    return {
        .main = {
            .size = ESP_BROOKESIA_STYLE_SIZE_RECT_PERCENT(100, 12),  // 增加到 12% = 43 像素
            .size_min = ESP_BROOKESIA_STYLE_SIZE_RECT_W_PERCENT(100, 40),
            .size_max = ESP_BROOKESIA_STYLE_SIZE_RECT_W_PERCENT(100, 60),
            .background_color = ESP_BROOKESIA_STYLE_COLOR(0x38393A),  // 深灰色背景
            .text_font = ESP_BROOKESIA_STYLE_FONT_HEIGHT_PERCENT(70),  // 增加到 70% = 30 像素
            .text_color = ESP_BROOKESIA_STYLE_COLOR(0xFFFFFF),  // 白色文字
        },
        .area = {
            .num = 1,  // 单个区域
            .data = {
                {
                    .size = ESP_BROOKESIA_STYLE_SIZE_RECT_PERCENT(100, 100),  // 占满整个宽度
                    .layout_column_align = ESP_BROOKESIA_STATUS_BAR_AREA_ALIGN_CENTER,  // 居中对齐
                    .layout_column_start_offset = 0,
                    .layout_column_pad = 0,  // 无间距
                },
            },
        },
        .icon_common_size = ESP_BROOKESIA_STYLE_SIZE_SQUARE_PERCENT(40),  // 图标大小 40%
        .battery = {
            .area_index = 0,
            .icon_data = {},
        },
        .wifi = {
            .area_index = 0,
            .icon_data = {},
        },
        .clock = {
            .area_index = 0,  // 时钟在中间区域
        },
        .flags = {
            .enable_main_size_min = 1,
            .enable_main_size_max = 1,
            .enable_battery_icon = 0,  // 禁用电池图标
            .enable_battery_icon_common_size = 0,
            .enable_battery_label = 0,  // 禁用电池标签
            .enable_wifi_icon = 0,  // 禁用 WiFi 图标
            .enable_wifi_icon_common_size = 0,
            .enable_clock = 1,  // 只启用时钟显示
        },
    };
}
