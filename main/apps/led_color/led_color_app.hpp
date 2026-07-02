#pragma once
#include "systems/phone/esp_brookesia_phone_app.hpp"

/**
 * @brief WS2812 LED Color Control APP
 *
 * GPIO48 — WS2812B LED strip (RMT TX)
 * UI: iOS-style color wheel + brightness slider + power/count controls
 */
class LedColorApp : public ESP_Brookesia_PhoneApp {
public:
    LedColorApp();
    ~LedColorApp() = default;

protected:
    bool run(void) override;
    bool back(void) override;
    bool close(void) override;

private:
    static void cleanup(void);
    static void ws2812_init(void);
    static void ws2812_set_color(uint8_t r, uint8_t g, uint8_t b);
    static void ws2812_off(void);

    static void on_colorwheel_changed(lv_event_t *e);
    static void on_brightness_changed(lv_event_t *e);
    static void on_led_count_changed(lv_event_t *e);
    static void on_power_toggle(lv_event_t *e);
    static void apply_color(void);
};
