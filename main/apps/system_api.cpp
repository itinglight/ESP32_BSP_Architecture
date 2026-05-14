#include "system_api.hpp"
#include "lcd.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include <string.h>
#include <stdlib.h>

static int s_brightness = 80;
static int s_volume     = 80;
static bool s_wifi_connected = false;
static char s_wifi_status[64] = "WiFi: Disconnected";
static const char *TAG = "system_api";
static int64_t s_brightness_last_us = 0;

void sys_set_brightness(int pct)
{
    if (pct < 0)   pct = 0;
    if (pct > 100) pct = 100;
    if (s_brightness == pct) return;
    int delta = abs(pct - s_brightness);
    int64_t now = esp_timer_get_time();
    if (delta < 3 && now - s_brightness_last_us < 80000) {
        return;
    }
    s_brightness_last_us = now;
    s_brightness = pct;
    LCD_SetPanelBrightness((uint8_t)pct);
    ESP_LOGI(TAG, "Brightness -> %d%%", pct);
}

int sys_get_brightness(void) { return s_brightness; }

void sys_set_volume(int pct)
{
    if (pct < 0)   pct = 0;
    if (pct > 100) pct = 100;
    if (s_volume == pct) return;
    s_volume = pct;
    ESP_LOGI(TAG, "Volume -> %d%%", pct);
}

int sys_get_volume(void) { return s_volume; }

void sys_set_wifi_status(const char *status)
{
    if (!status) status = "WiFi: --";
    strlcpy(s_wifi_status, status, sizeof(s_wifi_status));
    s_wifi_connected = (strstr(status, "Connected") != nullptr);
    ESP_LOGI(TAG, "%s", s_wifi_status);
}

const char *sys_get_wifi_status(void)
{
    return s_wifi_status;
}

bool sys_is_wifi_connected(void)
{
    /* 直接查询 ESP-IDF WiFi 栈，不依赖手动标志位 */
    wifi_ap_record_t ap;
    return (esp_wifi_sta_get_ap_info(&ap) == ESP_OK);
}
