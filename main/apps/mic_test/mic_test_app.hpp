#pragma once

#include "esp_brookesia.hpp"

class MicTestApp : public ESP_Brookesia_PhoneApp {
public:
    MicTestApp();
    ~MicTestApp() = default;

protected:
    bool run(void) override;
    bool back(void) override;
    bool pause(void) override;
    bool resume(void) override;
    bool close(void) override;

private:
    static void mic_task(void *arg);
    static void ui_update_cb(lv_timer_t *t);
    static bool start_mic(void);
    static void stop_mic(void);
    static void cleanup_ui(void);
    void build_ui(lv_obj_t *scr);
};
