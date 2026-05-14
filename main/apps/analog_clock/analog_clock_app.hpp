#pragma once

#include "systems/phone/esp_brookesia_phone_app.hpp"

class AnalogClockApp : public ESP_Brookesia_PhoneApp {
public:
    AnalogClockApp();
    ~AnalogClockApp() = default;

protected:
    bool run(void) override;
    bool back(void) override;
    bool pause(void) override;
    bool resume(void) override;
    bool close(void) override;

private:
    static void tick_cb(lv_timer_t *t);
    static void cleanup_ui(void);
    void build_ui(lv_obj_t *scr);
};
