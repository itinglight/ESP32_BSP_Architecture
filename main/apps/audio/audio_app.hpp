#pragma once
#include "esp_brookesia.hpp"

class AudioRecorderApp : public ESP_Brookesia_PhoneApp {
public:
    AudioRecorderApp();
    ~AudioRecorderApp() = default;

protected:
    bool run(void) override;
    bool back(void) override;
    bool pause(void) override;
    bool resume(void) override;
    bool close(void) override;

private:
    static void audio_main_task(void *arg);
    static void ui_update_cb(lv_timer_t *t);
    void build_ui(lv_obj_t *scr);
    static void stop_runtime(bool clear_ui);
    static void start_runtime(void);
};
