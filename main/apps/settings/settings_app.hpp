#pragma once
#include "systems/phone/esp_brookesia_phone_app.hpp"

/**
 * @brief 设置 APP
 *
 * 功能：
 *  - WiFi：扫描附近网络，点击后输入密码连接
 *  - 屏幕亮度：滑条调节 0-100%（LEDC PWM 控制 GPIO16）
 */
class SettingsApp : public ESP_Brookesia_PhoneApp {
public:
    SettingsApp();
    ~SettingsApp() = default;

protected:
    bool run(void) override;
    bool back(void) override;
    bool close(void) override;

private:
    static void cleanup(void);

    // 页面切换
    static void on_wifi_tab(lv_event_t *e);
    static void on_brightness_tab(lv_event_t *e);

    // WiFi 扫描
    static void on_scan_btn(lv_event_t *e);
    static void on_ap_click(lv_event_t *e);
    static void on_connect_btn(lv_event_t *e);
    static void on_pwd_cancel(lv_event_t *e);

    // 亮度滑条
    static void on_brightness_slider(lv_event_t *e);
};
