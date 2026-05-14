#pragma once
#include <stdint.h>
#include <stdbool.h>

/* ============================================================
 * 全局系统 API：亮度 / 音量 — 供所有 APP 调用
 * ============================================================ */

/* 亮度：0~100，调用 LCD LEDC 背光 */
void     sys_set_brightness(int pct);
int      sys_get_brightness(void);

/* 音量：0~100，影响 I2S 播放增益（全局共享） */
void     sys_set_volume(int pct);
int      sys_get_volume(void);

/* Wi-Fi 状态：供 APP 显示连接进度 */
void        sys_set_wifi_status(const char *status);
const char *sys_get_wifi_status(void);
bool        sys_is_wifi_connected(void);
