#pragma once

#include "esp_brookesia.hpp"

class TouchGpio9App : public ESP_Brookesia_PhoneApp {
public:
    TouchGpio9App();
    ~TouchGpio9App() = default;

protected:
    bool run(void) override;
    bool back(void) override;
    bool pause(void) override;
    bool resume(void) override;
    bool close(void) override;

private:
    static bool init_touch(void);
    static void calibrate(void);
    static void apply_denoise_cap(void);
    static void update_ui(lv_timer_t *timer);
    static void on_threshold_changed(lv_event_t *e);
    static void on_margin_changed(lv_event_t *e);
    static void on_cap_changed(lv_event_t *e);
    static void on_recalibrate(lv_event_t *e);
    static void build_ui(lv_obj_t *scr);
    static void cleanup_ui(void);
};
