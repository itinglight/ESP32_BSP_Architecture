#pragma once

#include "esp_brookesia.hpp"

class DecibelMeterApp : public ESP_Brookesia_PhoneApp {
public:
    DecibelMeterApp();
    ~DecibelMeterApp() = default;

protected:
    bool run(void) override;
    bool back(void) override;
    bool pause(void) override;
    bool resume(void) override;
    bool close(void) override;

private:
    static void meter_task(void *arg);
    static void ui_update_cb(lv_timer_t *t);
    void build_ui(lv_obj_t *scr);
    static void stop_meter(void);
    static bool start_meter(void);
    static void cleanup_ui(void);
};
