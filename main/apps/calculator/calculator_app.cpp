/*
 * Calculator APP
 * 标准计算器：支持 +  -  ×  ÷  小数点  正负号  百分号  连续运算  AC  ⌫
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "lvgl.h"
#include "esp_brookesia.hpp"
#include "calculator_app.hpp"

// ──────────────────────────────────────────────
// 内部状态
// ──────────────────────────────────────────────
static lv_obj_t *s_display      = NULL;   // 主显示标签
static lv_obj_t *s_expr_lbl     = NULL;   // 表达式（小字）

static double  s_operand1       = 0.0;
static double  s_operand2       = 0.0;
static char    s_operator       = 0;      // '+' '-' '*' '/'
static bool    s_new_input      = true;   // 是否开始新数字输入
static bool    s_result_shown   = false;  // 刚刚显示了结果
static char    s_display_buf[32] = "0";

// ──────────────────────────────────────────────
// 格式化显示值（去掉尾随 0）
// ──────────────────────────────────────────────
static void format_number(double val, char *buf, size_t len)
{
    if (val == (long long)val && fabs(val) < 1e12) {
        snprintf(buf, len, "%lld", (long long)val);
    } else {
        snprintf(buf, len, "%.8g", val);
    }
}

// ──────────────────────────────────────────────
// 刷新屏幕上的数字
// ──────────────────────────────────────────────
void CalculatorApp::update_display(void)
{
    if (s_display) lv_label_set_text(s_display, s_display_buf);
}

// ──────────────────────────────────────────────
// 按键回调
// ──────────────────────────────────────────────
void CalculatorApp::on_key(lv_event_t *e)
{
    const char *key = (const char *)lv_event_get_user_data(e);
    if (!key) return;

    // ── AC（全部清除）
    if (strcmp(key, "AC") == 0) {
        s_operand1     = 0.0;
        s_operand2     = 0.0;
        s_operator     = 0;
        s_new_input    = true;
        s_result_shown = false;
        strncpy(s_display_buf, "0", sizeof(s_display_buf));
        if (s_expr_lbl) lv_label_set_text(s_expr_lbl, "");
        update_display();
        return;
    }

    // ── 退格 ⌫
    if (strcmp(key, "\xE2\x8C\xAB") == 0 || strcmp(key, "DEL") == 0) {
        if (s_result_shown) {
            strncpy(s_display_buf, "0", sizeof(s_display_buf));
            s_result_shown = false;
            s_new_input    = true;
        } else {
            size_t len = strlen(s_display_buf);
            if (len > 1) {
                s_display_buf[len - 1] = 0;
            } else {
                strncpy(s_display_buf, "0", sizeof(s_display_buf));
                s_new_input = true;
            }
        }
        update_display();
        return;
    }

    // ── 正负号切换 +/-
    if (strcmp(key, "+/-") == 0) {
        double val = atof(s_display_buf);
        val = -val;
        format_number(val, s_display_buf, sizeof(s_display_buf));
        update_display();
        return;
    }

    // ── 百分号 %
    if (strcmp(key, "%") == 0) {
        double val = atof(s_display_buf);
        val = val / 100.0;
        format_number(val, s_display_buf, sizeof(s_display_buf));
        s_result_shown = true;
        update_display();
        return;
    }

    // ── 运算符 + - × ÷
    if (strcmp(key, "+") == 0 || strcmp(key, "-") == 0 ||
        strcmp(key, "*") == 0 || strcmp(key, "/") == 0) {

        s_operand1  = atof(s_display_buf);
        s_operator  = key[0];   // '+' '-' '*' '/'
        s_new_input = true;
        s_result_shown = false;

        if (s_expr_lbl) {
            char expr[48];
            char num1[24];
            format_number(s_operand1, num1, sizeof(num1));
            snprintf(expr, sizeof(expr), "%s %s", num1, key);
            lv_label_set_text(s_expr_lbl, expr);
        }
        return;
    }

    // ── 等号 =
    if (strcmp(key, "=") == 0) {
        if (s_operator == 0) return;
        s_operand2 = atof(s_display_buf);

        double result = 0.0;
        switch (s_operator) {
            case '+': result = s_operand1 + s_operand2; break;
            case '-': result = s_operand1 - s_operand2; break;
            case '*': result = s_operand1 * s_operand2; break;
            case '/':
                if (s_operand2 == 0.0) {
                    strncpy(s_display_buf, "除数不能为0", sizeof(s_display_buf));
                    s_operator     = 0;
                    s_new_input    = true;
                    s_result_shown = true;
                    if (s_expr_lbl) lv_label_set_text(s_expr_lbl, "");
                    update_display();
                    return;
                }
                result = s_operand1 / s_operand2;
                break;
        }

        // 更新表达式标签
        if (s_expr_lbl) {
            char expr[64];
            char num1[24], num2[24];
            format_number(s_operand1, num1, sizeof(num1));
            format_number(s_operand2, num2, sizeof(num2));
            const char *op_sym = (s_operator == '+') ? "+" :
                                 (s_operator == '-') ? "-" :
                                 (s_operator == '*') ? "*" : "/";
            snprintf(expr, sizeof(expr), "%s %s %s =", num1, op_sym, num2);
            lv_label_set_text(s_expr_lbl, expr);
        }

        format_number(result, s_display_buf, sizeof(s_display_buf));
        s_operand1     = result;
        s_operator     = 0;
        s_new_input    = true;
        s_result_shown = true;
        update_display();
        return;
    }

    // ── 小数点 .
    if (strcmp(key, ".") == 0) {
        if (s_new_input || s_result_shown) {
            strncpy(s_display_buf, "0.", sizeof(s_display_buf));
            s_new_input    = false;
            s_result_shown = false;
        } else if (strchr(s_display_buf, '.') == NULL) {
            if (strlen(s_display_buf) + 1 < sizeof(s_display_buf)) {
                strncat(s_display_buf, ".", sizeof(s_display_buf) - strlen(s_display_buf) - 1);
            }
        }
        update_display();
        return;
    }

    // ── 数字 0-9
    if (key[0] >= '0' && key[0] <= '9') {
        if (s_new_input || s_result_shown) {
            strncpy(s_display_buf, key, sizeof(s_display_buf));
            s_new_input    = false;
            s_result_shown = false;
        } else {
            // 限制长度
            if (strlen(s_display_buf) < 14) {
                // 避免前导零（"0" + "5" → "5"，但 "0." + "5" 正常）
                if (strcmp(s_display_buf, "0") == 0) {
                    strncpy(s_display_buf, key, sizeof(s_display_buf));
                } else {
                    strncat(s_display_buf, key, sizeof(s_display_buf) - strlen(s_display_buf) - 1);
                }
            }
        }
        update_display();
        return;
    }
}

// ──────────────────────────────────────────────
// 创建一个按键按钮
// ──────────────────────────────────────────────
// btn_w: 精确像素宽度，默认 58px（安全区宽250，4列: (250-3×6)/4=58）
static void make_key(lv_obj_t *parent, const char *label_text, const char *key_data,
                     lv_color_t bg_col, lv_coord_t btn_w = 58)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_size(btn, btn_w, 32);
    lv_obj_set_style_radius(btn, 10, 0);
    lv_obj_set_style_bg_color(btn, bg_col, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_bg_color(btn, lv_color_lighten(bg_col, 40), LV_STATE_PRESSED);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, label_text);
    lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_18, 0);
    lv_obj_center(lbl);

    lv_obj_add_event_cb(btn, CalculatorApp::on_key, LV_EVENT_CLICKED, (void *)key_data);
}

// ──────────────────────────────────────────────
// APP 构造
// ──────────────────────────────────────────────
CalculatorApp::CalculatorApp()
    : ESP_Brookesia_PhoneApp("Calc", &esp_brookesia_image_large_app_launcher_default_112_112, true, false, false)
{}

// ──────────────────────────────────────────────
// APP run()：每次打开 APP 时调用，构建 UI
// ──────────────────────────────────────────────
bool CalculatorApp::run(void)
{
    // 重置状态
    s_operand1     = 0.0;
    s_operand2     = 0.0;
    s_operator     = 0;
    s_new_input    = true;
    s_result_shown = false;
    strncpy(s_display_buf, "0", sizeof(s_display_buf));

    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x1C1C1E), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);

    // ════════════════════════════════════════════════
    // 360×360 圆形屏安全区域：圆心(180,180) 半径180
    //
    //  安全矩形: x=55~305(宽250), y=55~300(高245)
    //  角点验证: √(125²+125²)=176.8 < 180 ✓
    //            √(125²+120²)=173.2 < 180 ✓
    // ════════════════════════════════════════════════

    // ── 表达式小标签 (居中，右对齐，y=57)
    s_expr_lbl = lv_label_create(scr);
    lv_label_set_text(s_expr_lbl, "");
    lv_obj_set_style_text_color(s_expr_lbl, lv_color_hex(0x8E8E93), 0);
    lv_obj_set_style_text_font(s_expr_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_size(s_expr_lbl, 220, 16);
    lv_obj_set_style_text_align(s_expr_lbl, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(s_expr_lbl, LV_LABEL_LONG_DOT);
    lv_obj_align(s_expr_lbl, LV_ALIGN_TOP_MID, 0, 57);

    // ── 主数字显示 (居中，右对齐，y=76)
    //  角点(300,76): √(120²+104²)=158.7 < 180 ✓
    s_display = lv_label_create(scr);
    lv_label_set_text(s_display, "0");
    lv_obj_set_style_text_color(s_display, lv_color_white(), 0);
    lv_obj_set_style_text_font(s_display, &lv_font_montserrat_24, 0);
    lv_obj_set_size(s_display, 240, 30);
    lv_obj_set_style_text_align(s_display, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(s_display, LV_LABEL_LONG_DOT);
    lv_obj_align(s_display, LV_ALIGN_TOP_MID, 0, 76);

    // ── 分隔线 (y=110)
    lv_obj_t *sep = lv_obj_create(scr);
    lv_obj_set_size(sep, 250, 2);
    lv_obj_set_style_bg_color(sep, lv_color_hex(0x3A3A3C), 0);
    lv_obj_set_style_border_width(sep, 0, 0);
    lv_obj_set_style_pad_all(sep, 0, 0);
    lv_obj_align(sep, LV_ALIGN_TOP_MID, 0, 110);

    // ── 颜色
    lv_color_t c_func = lv_color_hex(0x636366);
    lv_color_t c_op   = lv_color_hex(0xFF9500);
    lv_color_t c_num  = lv_color_hex(0x3A3A3C);

    // ── 按键容器 ─────────────────────────────
    // pos=(55,116), size=(250×184)
    // 底部: y=116+184=300; 角点(55,300)→√(125²+120²)=173 < 180 ✓
    // 5行×32px + 4间距×6px = 160+24 = 184px ✓
    // 每键宽=(250-3×6)/4 = 58px; 宽0键=58×2+6=122px
    lv_obj_t *pad = lv_obj_create(scr);
    lv_obj_set_pos(pad, 55, 116);
    lv_obj_set_size(pad, 250, 184);
    lv_obj_set_style_bg_opa(pad, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(pad, 0, 0);
    lv_obj_set_style_pad_all(pad, 0, 0);
    lv_obj_set_flex_flow(pad, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(pad, 6, 0);
    lv_obj_clear_flag(pad, LV_OBJ_FLAG_SCROLLABLE);

    auto make_row = [&](lv_obj_t *parent) -> lv_obj_t * {
        lv_obj_t *row = lv_obj_create(parent);
        lv_obj_set_size(row, 250, 32);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_set_style_pad_column(row, 6, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        return row;
    };

    // 行1: AC  +/-  %  /  (4×58+3×6=250 ✓)
    lv_obj_t *row1 = make_row(pad);
    make_key(row1, "AC",  "AC",  c_func, 58);
    make_key(row1, "+/-", "+/-", c_func, 58);
    make_key(row1, "%",   "%",   c_func, 58);
    make_key(row1, "/",   "/",   c_op,   58);

    // 行2: 7  8  9  *
    lv_obj_t *row2 = make_row(pad);
    make_key(row2, "7", "7", c_num, 58);
    make_key(row2, "8", "8", c_num, 58);
    make_key(row2, "9", "9", c_num, 58);
    make_key(row2, "*", "*", c_op,  58);

    // 行3: 4  5  6  -
    lv_obj_t *row3 = make_row(pad);
    make_key(row3, "4", "4", c_num, 58);
    make_key(row3, "5", "5", c_num, 58);
    make_key(row3, "6", "6", c_num, 58);
    make_key(row3, "-",  "-",  c_op, 58);

    // 行4: 1  2  3  +
    lv_obj_t *row4 = make_row(pad);
    make_key(row4, "1", "1", c_num, 58);
    make_key(row4, "2", "2", c_num, 58);
    make_key(row4, "3", "3", c_num, 58);
    make_key(row4, "+",  "+",  c_op, 58);

    // 行5: 0(宽)  .  =  (122+6+58+6+58=250 ✓)
    lv_obj_t *row5 = make_row(pad);
    make_key(row5, "0", "0", c_num, 122);
    make_key(row5, ".", ".", c_num,  58);
    make_key(row5, "=", "=", c_op,   58);

    return true;
}

// ──────────────────────────────────────────────
// back()：退出 APP
// ──────────────────────────────────────────────
bool CalculatorApp::back(void)
{
    s_display  = NULL;
    s_expr_lbl = NULL;
    notifyCoreClosed();
    return true;
}
