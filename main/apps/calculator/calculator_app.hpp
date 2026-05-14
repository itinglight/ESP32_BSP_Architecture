#pragma once
#include "systems/phone/esp_brookesia_phone_app.hpp"

/**
 * @brief 计算器 APP
 *
 * 标准 12 键计算器，支持：
 *  +  -  ×  ÷  运算
 *  小数点、正负号切换、百分号
 *  连续运算、清零 (AC)、退格 (⌫)
 */
class CalculatorApp : public ESP_Brookesia_PhoneApp {
public:
    CalculatorApp();
    ~CalculatorApp() = default;

protected:
    bool run(void) override;
    bool back(void) override;

public:
    static void on_key(lv_event_t *e);
    static void update_display(void);
};
  