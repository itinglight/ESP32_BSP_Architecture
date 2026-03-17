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
            .num = 1,  // 改为单个区域
            .data = {
                {
                    .size = ESP_BROOKESIA_STYLE_SIZE_RECT_PERCENT(100, 100),  // 占满整个宽度
                    .layout_column_align = ESP_BROOKESIA_STATUS_BAR_AREA_ALIGN_CENTER,  // 居中对齐
                    .layout_column_start_offset = 0,
                    .layout_column_pad = 5,
                },
            },
        },
        .icon_common_size = ESP_BROOKESIA_STYLE_SIZE_SQUARE_PERCENT(70),  // 增加到 70% = 30 像素
        .battery = {
            .area_index = 0,  // 改为区域 0
            .icon_data = {
                .icon = {
                    .image_num = 0,  // 暂不使用图标，只显示文字
                    .images = {},
                },
            },
        },
        .wifi = {
            .area_index = 0,  // 改为区域 0
            .icon_data = {
                .icon = {
                    .image_num = 0,  // 暂不使用图标，只显示文字
                    .images = {},
                },
            },
        },
        .clock = {
            .area_index = 0,  // 时钟在左侧区域
        },
        .flags = {
            .enable_main_size_min = 1,
            .enable_main_size_max = 1,
            .enable_battery_icon = 1,
            .enable_battery_icon_common_size = 0,
            .enable_battery_label = 1,  // 启用电池百分比显示
            .enable_wifi_icon = 0,  // 禁用 WiFi 图标（太小看不清）
            .enable_wifi_icon_common_size = 0,
            .enable_clock = 1,  // 只启用时钟显示
        },
    };
}
