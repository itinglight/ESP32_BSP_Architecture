#pragma once

#include "esp_brookesia.hpp"

class BluetoothSpeakerApp : public ESP_Brookesia_PhoneApp {
public:
    BluetoothSpeakerApp();
    ~BluetoothSpeakerApp() = default;

protected:
    bool run(void) override;
    bool back(void) override;
    bool pause(void) override;
    bool resume(void) override;
    bool close(void) override;

private:
    static void bt_task(void *arg);
    static void ui_update_cb(lv_timer_t *t);
    void build_ui(lv_obj_t *scr);
};
