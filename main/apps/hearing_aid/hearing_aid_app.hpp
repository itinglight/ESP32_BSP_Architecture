#pragma once

#include "esp_brookesia.hpp"

class HearingAidApp : public ESP_Brookesia_PhoneApp {
public:
    HearingAidApp();
    ~HearingAidApp() = default;

protected:
    bool run(void) override;
    bool back(void) override;
    bool pause(void) override;
    bool resume(void) override;
    bool close(void) override;

private:
    static void audio_task(void *arg);
    static void ui_update_cb(lv_timer_t *t);
    void build_ui(lv_obj_t *scr);
    static void start_audio_runtime(void);
    static void stop_audio_runtime(bool clear_ui);
};
