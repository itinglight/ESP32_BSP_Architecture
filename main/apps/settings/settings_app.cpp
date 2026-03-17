/*
 * Settings APP
 * 功能：WiFi 网络管理 + 屏幕亮度调节
 */
#include <string.h>
#include <stdio.h>
#include "lvgl.h"
#include "esp_brookesia.hpp"
#include "esp_wifi.h"
#include "esp_event.h"
#include "lcd.h"
#include "settings_app.hpp"

// ──────────────────────────────────────────────
// 模块级状态（仅本文件可见）
// ──────────────────────────────────────────────
static lv_obj_t *s_wifi_list   = NULL;   // AP 列表容器
static lv_obj_t *s_pwd_ta      = NULL;   // 密码输入框
static lv_obj_t *s_pwd_mbox    = NULL;   // 密码弹窗
static lv_obj_t *s_status_lbl  = NULL;   // WiFi 状态标签
static lv_obj_t *s_panel_wifi  = NULL;   // WiFi 面板
static lv_obj_t *s_panel_bright= NULL;   // 亮度面板
static char      s_target_ssid[33] = {0};

// ──────────────────────────────────────────────
// WiFi 事件处理
// ──────────────────────────────────────────────
static void settings_wifi_event_cb(void *arg, esp_event_base_t base,
                                   int32_t event_id, void *event_data)
{
    if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_status_lbl) lv_label_set_text(s_status_lbl, "WiFi: 未连接");
    } else if (base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        char buf[64];
        snprintf(buf, sizeof(buf), "WiFi: 已连接  %s", s_target_ssid);
        if (s_status_lbl) lv_label_set_text(s_status_lbl, buf);
    }
}

// ──────────────────────────────────────────────
// WiFi 扫描并刷新列表
// ──────────────────────────────────────────────
void SettingsApp::on_scan_btn(lv_event_t *e)
{
    if (s_wifi_list == NULL) return;
    lv_obj_clean(s_wifi_list);

    lv_obj_t *wait = lv_label_create(s_wifi_list);
    lv_label_set_text(wait, "扫描中...");

    // 同步扫描（阻塞时间短，最多 约300ms）
    wifi_scan_config_t scan_cfg = {};
    esp_wifi_scan_start(&scan_cfg, true);   // blocking=true

    uint16_t ap_count = 0;
    esp_wifi_scan_get_ap_num(&ap_count);
    if (ap_count == 0) {
        lv_label_set_text(wait, "未找到网络");
        return;
    }
    if (ap_count > 12) ap_count = 12;

    wifi_ap_record_t *ap_list = (wifi_ap_record_t *)malloc(ap_count * sizeof(wifi_ap_record_t));
    if (!ap_list) return;
    esp_wifi_scan_get_ap_records(&ap_count, ap_list);

    lv_obj_clean(s_wifi_list);   // 移除 "扫描中..."

    for (int i = 0; i < ap_count; i++) {
        lv_obj_t *btn = lv_btn_create(s_wifi_list);
        lv_obj_set_size(btn, lv_pct(100), 38);
        lv_obj_set_style_radius(btn, 6, 0);
        lv_obj_set_style_bg_color(btn, lv_color_hex(0x2C3E50), 0);
        lv_obj_set_user_data(btn, (void *)(intptr_t)i);

        lv_obj_t *lbl = lv_label_create(btn);
        char buf[64];
        snprintf(buf, sizeof(buf), "%s  (%ddBm)", ap_list[i].ssid, ap_list[i].rssi);
        lv_label_set_text(lbl, buf);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 8, 0);
        lv_obj_set_style_text_color(lbl, lv_color_white(), 0);

        // 把 SSID 存入按钮的用户数据（复制字符串）
        char *ssid_copy = (char *)malloc(33);
        if (ssid_copy) {
            strncpy(ssid_copy, (char *)ap_list[i].ssid, 32);
            ssid_copy[32] = 0;
            lv_obj_set_user_data(btn, ssid_copy);
        }
        lv_obj_add_event_cb(btn, SettingsApp::on_ap_click, LV_EVENT_CLICKED, NULL);
    }
    free(ap_list);
}

// AP 点击 → 弹出密码输入框
void SettingsApp::on_ap_click(lv_event_t *e)
{
    lv_obj_t *btn = (lv_obj_t *)lv_event_get_target(e);
    char *ssid = (char *)lv_obj_get_user_data(btn);
    if (!ssid) return;
    strncpy(s_target_ssid, ssid, 32);

    lv_obj_t *scr = lv_scr_act();

    // 弹窗背景
    s_pwd_mbox = lv_obj_create(scr);
    lv_obj_set_size(s_pwd_mbox, 300, 180);
    lv_obj_align(s_pwd_mbox, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(s_pwd_mbox, lv_color_hex(0x1C2833), 0);
    lv_obj_set_style_radius(s_pwd_mbox, 12, 0);
    lv_obj_set_style_border_width(s_pwd_mbox, 0, 0);

    // 标题
    lv_obj_t *title = lv_label_create(s_pwd_mbox);
    char buf[64];
    snprintf(buf, sizeof(buf), "连接  %s", s_target_ssid);
    lv_label_set_text(title, buf);
    lv_obj_set_style_text_color(title, lv_color_white(), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 10);

    // 密码输入框
    s_pwd_ta = lv_textarea_create(s_pwd_mbox);
    lv_textarea_set_placeholder_text(s_pwd_ta, "输入密码");
    lv_textarea_set_password_mode(s_pwd_ta, true);
    lv_textarea_set_one_line(s_pwd_ta, true);
    lv_obj_set_size(s_pwd_ta, 260, 42);
    lv_obj_align(s_pwd_ta, LV_ALIGN_TOP_MID, 0, 45);

    // 连接按钮
    lv_obj_t *conn_btn = lv_btn_create(s_pwd_mbox);
    lv_obj_set_size(conn_btn, 110, 38);
    lv_obj_align(conn_btn, LV_ALIGN_BOTTOM_RIGHT, -10, -10);
    lv_obj_set_style_bg_color(conn_btn, lv_color_hex(0x27AE60), 0);
    lv_obj_t *conn_lbl = lv_label_create(conn_btn);
    lv_label_set_text(conn_lbl, "连接");
    lv_obj_center(conn_lbl);
    lv_obj_add_event_cb(conn_btn, SettingsApp::on_connect_btn, LV_EVENT_CLICKED, NULL);

    // 取消按钮
    lv_obj_t *cancel_btn = lv_btn_create(s_pwd_mbox);
    lv_obj_set_size(cancel_btn, 110, 38);
    lv_obj_align(cancel_btn, LV_ALIGN_BOTTOM_LEFT, 10, -10);
    lv_obj_set_style_bg_color(cancel_btn, lv_color_hex(0x7F8C8D), 0);
    lv_obj_t *cancel_lbl = lv_label_create(cancel_btn);
    lv_label_set_text(cancel_lbl, "取消");
    lv_obj_center(cancel_lbl);
    lv_obj_add_event_cb(cancel_btn, SettingsApp::on_pwd_cancel, LV_EVENT_CLICKED, NULL);

    // 弹出键盘
    lv_obj_t *kb = lv_keyboard_create(scr);
    lv_keyboard_set_textarea(kb, s_pwd_ta);
}

void SettingsApp::on_connect_btn(lv_event_t *e)
{
    if (!s_pwd_ta) return;
    const char *pwd = lv_textarea_get_text(s_pwd_ta);

    wifi_config_t cfg = {};
    strncpy((char *)cfg.sta.ssid, s_target_ssid, sizeof(cfg.sta.ssid) - 1);
    strncpy((char *)cfg.sta.password, pwd, sizeof(cfg.sta.password) - 1);

    esp_wifi_disconnect();
    esp_wifi_set_config(WIFI_IF_STA, &cfg);
    esp_wifi_connect();

    if (s_status_lbl) {
        char buf[64];
        snprintf(buf, sizeof(buf), "正在连接 %s ...", s_target_ssid);
        lv_label_set_text(s_status_lbl, buf);
    }
    // 关闭弹窗（键盘也随父节点删除）
    if (s_pwd_mbox) { lv_obj_del(s_pwd_mbox); s_pwd_mbox = NULL; s_pwd_ta = NULL; }
}

void SettingsApp::on_pwd_cancel(lv_event_t *e)
{
    if (s_pwd_mbox) { lv_obj_del(s_pwd_mbox); s_pwd_mbox = NULL; s_pwd_ta = NULL; }
}

// 亮度滑条回调
void SettingsApp::on_brightness_slider(lv_event_t *e)
{
    lv_obj_t *slider = (lv_obj_t *)lv_event_get_target(e);
    int val = lv_slider_get_value(slider);
    LCD_SetBacklight((uint8_t)val);

    // 更新百分比标签（父容器下一个兄弟节点）
    lv_obj_t *lbl = (lv_obj_t *)lv_event_get_user_data(e);
    if (lbl) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%d%%", val);
        lv_label_set_text(lbl, buf);
    }
}

// ──────────────────────────────────────────────
// APP 主入口
// ──────────────────────────────────────────────
SettingsApp::SettingsApp()
    : ESP_Brookesia_PhoneApp("Settings", &esp_brookesia_image_large_app_launcher_default_112_112, true, false, false)
{}

bool SettingsApp::run(void)
{
    // 重置面板指针
    s_panel_wifi = s_panel_bright = NULL;
    s_wifi_list  = s_status_lbl  = NULL;
    s_pwd_ta     = s_pwd_mbox    = NULL;

    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x17202A), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(scr, 0, 0);

    // ── 标题（y=0, h=36）──────────────────────
    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "Settings");
    lv_obj_set_style_text_color(title, lv_color_white(), 0);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_18, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 8);

    // ── Tab 按钮（y=36, h=44）───────────────
    lv_obj_t *tab_bar = lv_obj_create(scr);
    lv_obj_set_pos(tab_bar, 0, 36);
    lv_obj_set_size(tab_bar, 360, 44);
    lv_obj_set_flex_flow(tab_bar, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(tab_bar, LV_FLEX_ALIGN_SPACE_EVENLY, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_color(tab_bar, lv_color_hex(0x212F3D), 0);
    lv_obj_set_style_border_width(tab_bar, 0, 0);
    lv_obj_set_style_pad_all(tab_bar, 4, 0);

    lv_obj_t *wifi_tab_btn = lv_btn_create(tab_bar);
    lv_obj_set_size(wifi_tab_btn, 160, 36);
    lv_obj_set_style_bg_color(wifi_tab_btn, lv_color_hex(0x2980B9), 0);
    lv_obj_t *w_lbl = lv_label_create(wifi_tab_btn);
    lv_label_set_text(w_lbl, LV_SYMBOL_WIFI "  WiFi");
    lv_obj_center(w_lbl);
    lv_obj_add_event_cb(wifi_tab_btn, SettingsApp::on_wifi_tab, LV_EVENT_CLICKED, NULL);

    lv_obj_t *bright_tab_btn = lv_btn_create(tab_bar);
    lv_obj_set_size(bright_tab_btn, 160, 36);
    lv_obj_set_style_bg_color(bright_tab_btn, lv_color_hex(0x566573), 0);
    lv_obj_t *b_lbl = lv_label_create(bright_tab_btn);
    lv_label_set_text(b_lbl, LV_SYMBOL_SETTINGS "  Bright");
    lv_obj_center(b_lbl);
    lv_obj_add_event_cb(bright_tab_btn, SettingsApp::on_brightness_tab, LV_EVENT_CLICKED, NULL);

    // ── 内容区：y=80, h=280（不用 tabview，直接两个面板）
    const lv_coord_t CONTENT_Y = 80;
    const lv_coord_t CONTENT_H = 360 - CONTENT_Y;   // 280
    const lv_coord_t PAD       = 6;

    // ════ WiFi 面板 ════════════════════════════
    s_panel_wifi = lv_obj_create(scr);
    lv_obj_set_pos(s_panel_wifi, 0, CONTENT_Y);
    lv_obj_set_size(s_panel_wifi, 360, CONTENT_H);
    lv_obj_set_style_bg_color(s_panel_wifi, lv_color_hex(0x17202A), 0);
    lv_obj_set_style_border_width(s_panel_wifi, 0, 0);
    lv_obj_set_style_pad_all(s_panel_wifi, PAD, 0);
    lv_obj_set_scroll_dir(s_panel_wifi, LV_DIR_NONE);

    // WiFi 状态标签（左上）
    s_status_lbl = lv_label_create(s_panel_wifi);
    lv_label_set_text(s_status_lbl, "WiFi: ...");
    lv_obj_set_style_text_color(s_status_lbl, lv_color_hex(0xAAB7B8), 0);
    lv_obj_align(s_status_lbl, LV_ALIGN_TOP_LEFT, 0, 4);

    // 注册 WiFi 状态事件
    esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED,
                                settings_wifi_event_cb, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                settings_wifi_event_cb, NULL);

    // 扫描按钮（右上）
    lv_obj_t *scan_btn = lv_btn_create(s_panel_wifi);
    lv_obj_set_size(scan_btn, 108, 34);
    lv_obj_align(scan_btn, LV_ALIGN_TOP_RIGHT, 0, 0);
    lv_obj_set_style_bg_color(scan_btn, lv_color_hex(0x1A5276), 0);
    lv_obj_t *scan_lbl = lv_label_create(scan_btn);
    lv_label_set_text(scan_lbl, LV_SYMBOL_REFRESH "  Scan");
    lv_obj_center(scan_lbl);
    lv_obj_add_event_cb(scan_btn, SettingsApp::on_scan_btn, LV_EVENT_CLICKED, NULL);

    // AP 列表（占满剩余高度，可滚动）
    // panel content area = 360 - PAD*2 = 348 wide, 280 - PAD*2 = 268 tall
    // 顶部行高 = 36px → 列表高 = 268 - 40 = 228px
    s_wifi_list = lv_obj_create(s_panel_wifi);
    lv_obj_set_size(s_wifi_list, lv_pct(100), 228);
    lv_obj_align(s_wifi_list, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_flex_flow(s_wifi_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_wifi_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_bg_color(s_wifi_list, lv_color_hex(0x1C2833), 0);
    lv_obj_set_style_border_width(s_wifi_list, 0, 0);
    lv_obj_set_style_pad_row(s_wifi_list, 4, 0);
    lv_obj_set_style_pad_all(s_wifi_list, 4, 0);

    lv_obj_t *hint = lv_label_create(s_wifi_list);
    lv_label_set_text(hint, "Tap [Scan] to search WiFi");
    lv_obj_set_style_text_color(hint, lv_color_hex(0x7F8C8D), 0);

    // ════ 亮度面板（初始隐藏）═════════════════
    s_panel_bright = lv_obj_create(scr);
    lv_obj_set_pos(s_panel_bright, 0, CONTENT_Y);
    lv_obj_set_size(s_panel_bright, 360, CONTENT_H);
    lv_obj_set_style_bg_color(s_panel_bright, lv_color_hex(0x17202A), 0);
    lv_obj_set_style_border_width(s_panel_bright, 0, 0);
    lv_obj_set_style_pad_all(s_panel_bright, 12, 0);
    lv_obj_add_flag(s_panel_bright, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *bright_title = lv_label_create(s_panel_bright);
    lv_label_set_text(bright_title, "Brightness");
    lv_obj_set_style_text_color(bright_title, lv_color_white(), 0);
    lv_obj_set_style_text_font(bright_title, &lv_font_montserrat_14, 0);
    lv_obj_align(bright_title, LV_ALIGN_TOP_MID, 0, 20);

    lv_obj_t *pct_lbl = lv_label_create(s_panel_bright);
    lv_label_set_text(pct_lbl, "100%");
    lv_obj_set_style_text_color(pct_lbl, lv_color_hex(0xF0B27A), 0);
    lv_obj_set_style_text_font(pct_lbl, &lv_font_montserrat_18, 0);
    lv_obj_align(pct_lbl, LV_ALIGN_CENTER, 0, -20);

    lv_obj_t *slider = lv_slider_create(s_panel_bright);
    lv_obj_set_size(slider, lv_pct(85), 16);
    lv_obj_align(slider, LV_ALIGN_CENTER, 0, 20);
    lv_slider_set_range(slider, 5, 100);
    lv_slider_set_value(slider, 100, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x2980B9), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0xF39C12), LV_PART_KNOB);
    lv_obj_add_event_cb(slider, SettingsApp::on_brightness_slider,
                        LV_EVENT_VALUE_CHANGED, pct_lbl);

    lv_obj_t *icon_low = lv_label_create(s_panel_bright);
    lv_label_set_text(icon_low, LV_SYMBOL_MINUS);
    lv_obj_set_style_text_color(icon_low, lv_color_hex(0xAAB7B8), 0);
    lv_obj_align_to(icon_low, slider, LV_ALIGN_OUT_LEFT_MID, -8, 0);

    lv_obj_t *icon_high = lv_label_create(s_panel_bright);
    lv_label_set_text(icon_high, LV_SYMBOL_PLUS);
    lv_obj_set_style_text_color(icon_high, lv_color_hex(0xAAB7B8), 0);
    lv_obj_align_to(icon_high, slider, LV_ALIGN_OUT_RIGHT_MID, 8, 0);

    LCD_SetBacklight(100);

    return true;
}

bool SettingsApp::back(void)
{
    s_wifi_list   = NULL;
    s_pwd_ta      = NULL;
    s_pwd_mbox    = NULL;
    s_status_lbl  = NULL;
    s_panel_wifi  = NULL;
    s_panel_bright= NULL;
    notifyCoreClosed();
    return true;
}

// Tab 切换回调（直接操作面板 HIDDEN 标志）
void SettingsApp::on_wifi_tab(lv_event_t *e)
{
    (void)e;
    if (s_panel_wifi)   lv_obj_clear_flag(s_panel_wifi,   LV_OBJ_FLAG_HIDDEN);
    if (s_panel_bright) lv_obj_add_flag  (s_panel_bright, LV_OBJ_FLAG_HIDDEN);
}

void SettingsApp::on_brightness_tab(lv_event_t *e)
{
    (void)e;
    if (s_panel_wifi)   lv_obj_add_flag  (s_panel_wifi,   LV_OBJ_FLAG_HIDDEN);
    if (s_panel_bright) lv_obj_clear_flag(s_panel_bright, LV_OBJ_FLAG_HIDDEN);
}
