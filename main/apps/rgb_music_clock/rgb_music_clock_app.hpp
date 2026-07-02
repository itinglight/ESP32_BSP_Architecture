#pragma once

#include "esp_brookesia.hpp"

class RgbMusicClockApp : public ESP_Brookesia_PhoneApp {
public:
    RgbMusicClockApp();
    ~RgbMusicClockApp() = default;

protected:
    bool run(void) override;
    bool back(void) override;
    bool pause(void) override;
    bool resume(void) override;
    bool close(void) override;

private:
    static bool start_capture(void);
    static void stop_capture(void);
    static void audio_task(void *arg);
    static void ui_timer_cb(lv_timer_t *t);
    static void build_ui(lv_obj_t *scr);
    static void cleanup_ui(void);
};
