#include "bluetooth_app.hpp"
#include "app_icons.hpp"
#include "system_api.hpp"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "nvs_flash.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_sm.h"
#include "host/ble_uuid.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

static const char *TAG = "BluetoothApp";

#define BT_DEVICE_NAME "itinglight"
#define BT_TASK_STACK  (6 * 1024)

static lv_timer_t *s_bt_ui_timer = nullptr;
static TaskHandle_t s_bt_task = nullptr;

static lv_obj_t *s_state_lbl = nullptr;
static lv_obj_t *s_name_lbl = nullptr;
static lv_obj_t *s_hint_lbl = nullptr;
static lv_obj_t *s_wifi_lbl = nullptr;
static lv_obj_t *s_volume_lbl = nullptr;

static volatile bool s_bt_closing = false;
static volatile bool s_bt_advertising = false;
static volatile bool s_bt_stack_ready = false;
static volatile bool s_bt_connected = false;
static uint8_t s_own_addr_type = 0;

static char s_bt_state[64] = "Bluetooth: Stopped";
static char s_bt_hint[96] = "Opening this app advertises BLE name itinglight";

static const ble_uuid128_t s_itinglight_svc_uuid =
    BLE_UUID128_INIT(0x49, 0x54, 0x4c, 0x01, 0x8b, 0x6f, 0x45, 0xd1,
                     0x9a, 0x48, 0x8f, 0x2a, 0x6c, 0x7d, 0x10, 0x01);
static const ble_uuid128_t s_itinglight_status_uuid =
    BLE_UUID128_INIT(0x49, 0x54, 0x4c, 0x02, 0x8b, 0x6f, 0x45, 0xd1,
                     0x9a, 0x48, 0x8f, 0x2a, 0x6c, 0x7d, 0x10, 0x01);
static const ble_uuid16_t s_device_info_svc_uuid = BLE_UUID16_INIT(0x180A);
static const ble_uuid16_t s_manufacturer_chr_uuid = BLE_UUID16_INIT(0x2A29);
static const ble_uuid16_t s_model_chr_uuid = BLE_UUID16_INIT(0x2A24);

static int bt_gatt_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                             struct ble_gatt_access_ctxt *ctxt, void *arg);

static const struct ble_gatt_svc_def s_bt_gatt_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_itinglight_svc_uuid.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = &s_itinglight_status_uuid.u,
                .access_cb = bt_gatt_access_cb,
                .flags = BLE_GATT_CHR_F_READ,
            },
            { 0 },
        },
    },
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_device_info_svc_uuid.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = &s_manufacturer_chr_uuid.u,
                .access_cb = bt_gatt_access_cb,
                .flags = BLE_GATT_CHR_F_READ,
            },
            {
                .uuid = &s_model_chr_uuid.u,
                .access_cb = bt_gatt_access_cb,
                .flags = BLE_GATT_CHR_F_READ,
            },
            { 0 },
        },
    },
    { 0 },
};

static void bt_set_state(const char *state)
{
    if (!state) state = "Bluetooth: --";
    strlcpy(s_bt_state, state, sizeof(s_bt_state));
    ESP_LOGI(TAG, "%s", s_bt_state);
}

static void bt_set_hint(const char *hint)
{
    if (!hint) hint = "--";
    strlcpy(s_bt_hint, hint, sizeof(s_bt_hint));
    ESP_LOGI(TAG, "%s", s_bt_hint);
}

static void bt_set_label_text(lv_obj_t *obj, const char *fmt, const char *value)
{
    if (!obj) return;
    lv_label_set_text_fmt(obj, fmt, value ? value : "--");
}

static void bt_start_advertising(void);

static int bt_gatt_access_cb(uint16_t conn_handle, uint16_t attr_handle,
                             struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;

    const char *value = "itinglight BLE peripheral";
    const ble_uuid_t *uuid = ctxt->chr->uuid;

    if (ble_uuid_cmp(uuid, &s_manufacturer_chr_uuid.u) == 0) {
        value = "itinglight";
    } else if (ble_uuid_cmp(uuid, &s_model_chr_uuid.u) == 0) {
        value = "ESP32-S3 BLE";
    } else if (ble_uuid_cmp(uuid, &s_itinglight_status_uuid.u) == 0) {
        value = "BLE connected. Audio speaker mode requires Classic BT/A2DP.";
    }

    int rc = os_mbuf_append(ctxt->om, value, strlen(value));
    return rc == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static int ble_gap_event_cb(struct ble_gap_event *event, void *arg)
{
    (void)arg;

    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        s_bt_advertising = false;
        if (event->connect.status == 0) {
            s_bt_connected = true;
            bt_set_state("Bluetooth: BLE connected");
            bt_set_hint("itinglight is connected");
        } else if (!s_bt_closing) {
            s_bt_connected = false;
            bt_set_state("Bluetooth: Re-advertising");
            bt_start_advertising();
        }
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        s_bt_connected = false;
        s_bt_advertising = false;
        bt_set_state("Bluetooth: BLE disconnected");
        if (!s_bt_closing) {
            bt_start_advertising();
        }
        break;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        s_bt_advertising = false;
        if (!s_bt_closing) {
            bt_set_state("Bluetooth: Adv complete");
            bt_start_advertising();
        }
        break;

    default:
        break;
    }

    return 0;
}

static void bt_start_advertising(void)
{
    struct ble_gap_adv_params adv_params;
    struct ble_hs_adv_fields fields;
    int rc;

    memset(&fields, 0, sizeof(fields));

    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;

    fields.tx_pwr_lvl_is_present = 1;
    fields.tx_pwr_lvl = BLE_HS_ADV_TX_PWR_LVL_AUTO;

    const char *name = ble_svc_gap_device_name();
    fields.name = (uint8_t *)name;
    fields.name_len = strlen(name);
    fields.name_is_complete = 1;

    rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        bt_set_state("Bluetooth: Adv data failed");
        ESP_LOGE(TAG, "ble_gap_adv_set_fields failed: rc=%d", rc);
        return;
    }

    memset(&adv_params, 0, sizeof(adv_params));
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    adv_params.itvl_min = 0;
    adv_params.itvl_max = 0;

    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER,
                           &adv_params, ble_gap_event_cb, NULL);
    if (rc != 0) {
        bt_set_state("Bluetooth: Adv start failed");
        char hint[96];
        snprintf(hint, sizeof(hint), "Adv failed rc=%d. Check BLE params/logs.", rc);
        bt_set_hint(hint);
        ESP_LOGE(TAG, "ble_gap_adv_start failed: rc=%d", rc);
        return;
    }

    s_bt_advertising = true;
    bt_set_state("Bluetooth: BLE advertising");
    bt_set_hint("Phone scan should show itinglight");
}

static void bt_stop_advertising(void)
{
    if (s_bt_advertising) {
        ble_gap_adv_stop();
        s_bt_advertising = false;
        bt_set_state("Bluetooth: Advertising stopped");
    }
}

static void bt_stop_runtime(bool clear_labels)
{
    s_bt_closing = true;

    if (s_bt_ui_timer) {
        lv_timer_del(s_bt_ui_timer);
        s_bt_ui_timer = nullptr;
    }

    int wait_ms = 0;
    while (s_bt_task && wait_ms < 2500) {
        vTaskDelay(pdMS_TO_TICKS(20));
        wait_ms += 20;
    }
    if (s_bt_task) {
        ESP_LOGW(TAG, "Bluetooth task did not stop within %d ms", wait_ms);
    }

    s_bt_advertising = false;
    s_bt_connected = false;
    s_bt_stack_ready = false;

    if (clear_labels) {
        s_state_lbl = nullptr;
        s_name_lbl = nullptr;
        s_hint_lbl = nullptr;
        s_wifi_lbl = nullptr;
        s_volume_lbl = nullptr;
    }
}

static void ble_on_sync(void)
{
    int rc;

    rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        bt_set_state("Bluetooth: Address check failed");
        ESP_LOGE(TAG, "ble_hs_util_ensure_addr failed: rc=%d", rc);
        return;
    }

    rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc != 0) {
        bt_set_state("Bluetooth: Address infer failed");
        ESP_LOGE(TAG, "ble_hs_id_infer_auto failed: rc=%d", rc);
        return;
    }

    uint8_t addr_val[6] = {0};
    rc = ble_hs_id_copy_addr(s_own_addr_type, addr_val, NULL);
    if (rc == 0) {
        ESP_LOGI(TAG, "Device Address: %02x:%02x:%02x:%02x:%02x:%02x",
                 addr_val[5], addr_val[4], addr_val[3],
                 addr_val[2], addr_val[1], addr_val[0]);
    }

    s_bt_stack_ready = true;

    if (!s_bt_closing) {
        bt_start_advertising();
    }
}

static void ble_on_reset(int reason)
{
    s_bt_advertising = false;
    s_bt_stack_ready = false;
    ESP_LOGE(TAG, "BLE host reset; reason=%d", reason);
    bt_set_state("Bluetooth: Stack reset");
}

static void ble_host_task(void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

BluetoothSpeakerApp::BluetoothSpeakerApp()
    : ESP_Brookesia_PhoneApp("Bluetooth", &app_icon_bluetooth, true, false, false)
{
}

void BluetoothSpeakerApp::bt_task(void *arg)
{
    (void)arg;
    s_bt_task = xTaskGetCurrentTaskHandle();
    bt_set_state("Bluetooth: Starting BLE");
    bt_set_hint("Advertising name: itinglight");

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        ret = nvs_flash_init();
    }
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "NVS init: %s", esp_err_to_name(ret));
    }

    ret = nimble_port_init();
    if (ret != ESP_OK) {
        bt_set_state("Bluetooth: NimBLE init failed");
        ESP_LOGE(TAG, "nimble_port_init failed: %s", esp_err_to_name(ret));
        s_bt_stack_ready = false;
        s_bt_advertising = false;
        s_bt_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }

    ble_hs_cfg.reset_cb = ble_on_reset;
    ble_hs_cfg.sync_cb = ble_on_sync;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 0;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 0;
    ble_hs_cfg.sm_our_key_dist = 0;
    ble_hs_cfg.sm_their_key_dist = 0;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    int rc = ble_svc_gap_device_name_set(BT_DEVICE_NAME);
    if (rc != 0) {
        bt_set_state("Bluetooth: Name setup failed");
        ESP_LOGE(TAG, "ble_svc_gap_device_name_set failed: rc=%d", rc);
        nimble_port_stop();
        vTaskDelay(pdMS_TO_TICKS(200));
        nimble_port_deinit();
        s_bt_stack_ready = false;
        s_bt_advertising = false;
        s_bt_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }

    rc = ble_gatts_count_cfg(s_bt_gatt_svcs);
    if (rc != 0) {
        bt_set_state("Bluetooth: GATT count failed");
        ESP_LOGE(TAG, "ble_gatts_count_cfg failed: rc=%d", rc);
        nimble_port_stop();
        vTaskDelay(pdMS_TO_TICKS(200));
        nimble_port_deinit();
        s_bt_stack_ready = false;
        s_bt_advertising = false;
        s_bt_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }

    rc = ble_gatts_add_svcs(s_bt_gatt_svcs);
    if (rc != 0) {
        bt_set_state("Bluetooth: GATT setup failed");
        ESP_LOGE(TAG, "ble_gatts_add_svcs failed: rc=%d", rc);
        nimble_port_stop();
        vTaskDelay(pdMS_TO_TICKS(200));
        nimble_port_deinit();
        s_bt_stack_ready = false;
        s_bt_advertising = false;
        s_bt_task = nullptr;
        vTaskDelete(nullptr);
        return;
    }

    nimble_port_freertos_init(ble_host_task);

    bt_set_state("Bluetooth: Waiting for sync");

    while (!s_bt_closing) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    bt_stop_advertising();

    nimble_port_stop();
    vTaskDelay(pdMS_TO_TICKS(200));

    ret = nimble_port_deinit();
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "nimble_port_deinit: %s", esp_err_to_name(ret));
    }

    s_bt_stack_ready = false;
    s_bt_advertising = false;
    s_bt_task = nullptr;
    vTaskDelete(nullptr);
}

void BluetoothSpeakerApp::ui_update_cb(lv_timer_t *t)
{
    (void)t;

    bt_set_label_text(s_name_lbl, "Bluetooth name: %s", BT_DEVICE_NAME);
    bt_set_label_text(s_state_lbl, "%s", s_bt_state);
    bt_set_label_text(s_hint_lbl, "%s", s_bt_hint);
    bt_set_label_text(s_wifi_lbl, "WiFi: %s", sys_get_wifi_status());

    char volume_buf[16];
    snprintf(volume_buf, sizeof(volume_buf), "%d%%", sys_get_volume());
    bt_set_label_text(s_volume_lbl, "Global volume: %s", volume_buf);
}

void BluetoothSpeakerApp::build_ui(lv_obj_t *scr)
{
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x07111a), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "Bluetooth");
    lv_obj_set_style_text_color(title, lv_color_hex(0xF4F7FB), 0);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_18, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 28);

    lv_obj_t *card = lv_obj_create(scr);
    lv_obj_set_size(card, 390, 250);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 12);
    lv_obj_set_style_radius(card, 24, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(0x2C4157), 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(0x102131), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(card, 20, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    s_name_lbl = lv_label_create(card);
    lv_obj_set_width(s_name_lbl, lv_pct(100));
    lv_obj_set_style_text_color(s_name_lbl, lv_color_hex(0xD8E6F3), 0);
    lv_obj_set_style_text_font(s_name_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align(s_name_lbl, LV_ALIGN_TOP_LEFT, 0, 0);

    s_state_lbl = lv_label_create(card);
    lv_obj_set_width(s_state_lbl, lv_pct(100));
    lv_label_set_long_mode(s_state_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(s_state_lbl, lv_color_hex(0x8CE0B0), 0);
    lv_obj_set_style_text_font(s_state_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align_to(s_state_lbl, s_name_lbl, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 18);

    s_hint_lbl = lv_label_create(card);
    lv_obj_set_width(s_hint_lbl, lv_pct(100));
    lv_label_set_long_mode(s_hint_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(s_hint_lbl, lv_color_hex(0xF6C86B), 0);
    lv_obj_set_style_text_font(s_hint_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align_to(s_hint_lbl, s_state_lbl, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 18);

    s_wifi_lbl = lv_label_create(card);
    lv_obj_set_width(s_wifi_lbl, lv_pct(100));
    lv_label_set_long_mode(s_wifi_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(s_wifi_lbl, lv_color_hex(0xA8C3DE), 0);
    lv_obj_set_style_text_font(s_wifi_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align_to(s_wifi_lbl, s_hint_lbl, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 18);

    s_volume_lbl = lv_label_create(card);
    lv_obj_set_width(s_volume_lbl, lv_pct(100));
    lv_obj_set_style_text_color(s_volume_lbl, lv_color_hex(0xD8E6F3), 0);
    lv_obj_set_style_text_font(s_volume_lbl, &lv_font_montserrat_14, 0);
    lv_obj_align_to(s_volume_lbl, s_wifi_lbl, LV_ALIGN_OUT_BOTTOM_LEFT, 0, 18);

    lv_obj_t *footer = lv_label_create(scr);
    lv_label_set_text(footer, "BLE GATT only. Use a BLE scanner app; no PIN or A2DP audio.");
    lv_obj_set_style_text_color(footer, lv_color_hex(0x5F7890), 0);
    lv_obj_set_style_text_font(footer, &lv_font_montserrat_14, 0);
    lv_obj_align(footer, LV_ALIGN_BOTTOM_MID, 0, -22);

    ui_update_cb(nullptr);
}

bool BluetoothSpeakerApp::run(void)
{
    ESP_LOGI(TAG, "run");
    s_bt_closing = false;
    s_bt_advertising = false;
    s_bt_connected = false;
    s_bt_stack_ready = false;
    s_own_addr_type = 0;
    bt_set_state("Bluetooth: Starting");
    bt_set_hint("Opening this app advertises BLE name itinglight");

    lv_obj_t *scr = lv_obj_create(NULL);
    build_ui(scr);
    lv_screen_load(scr);

    if (s_bt_ui_timer) {
        lv_timer_del(s_bt_ui_timer);
        s_bt_ui_timer = nullptr;
    }
    s_bt_ui_timer = lv_timer_create(ui_update_cb, 500, nullptr);

    if (!s_bt_task) {
        xTaskCreate(bt_task, "bt_ble", BT_TASK_STACK, nullptr, 5, &s_bt_task);
    }
    return true;
}

bool BluetoothSpeakerApp::back(void)
{
    ESP_LOGI(TAG, "back");
    bt_stop_runtime(true);
    notifyCoreClosed();
    return true;
}

bool BluetoothSpeakerApp::pause(void)
{
    ESP_LOGI(TAG, "pause");
    bt_stop_runtime(false);
    bt_set_state("Bluetooth: Paused");
    bt_set_hint("Open Bluetooth app to advertise again");
    return true;
}

bool BluetoothSpeakerApp::resume(void)
{
    ESP_LOGI(TAG, "resume");
    s_bt_closing = false;
    s_bt_advertising = false;
    s_bt_connected = false;
    s_bt_stack_ready = false;
    s_own_addr_type = 0;
    bt_set_state("Bluetooth: Starting");
    bt_set_hint("Opening this app advertises BLE name itinglight");

    if (!s_state_lbl) {
        build_ui(lv_scr_act());
    }
    if (!s_bt_ui_timer) {
        s_bt_ui_timer = lv_timer_create(ui_update_cb, 500, nullptr);
    }
    if (!s_bt_task) {
        xTaskCreate(bt_task, "bt_ble", BT_TASK_STACK, nullptr, 5, &s_bt_task);
    }
    return true;
}

bool BluetoothSpeakerApp::close(void)
{
    ESP_LOGI(TAG, "close");
    bt_stop_runtime(true);
    bt_set_state("Bluetooth: Stopped");
    return true;
}
