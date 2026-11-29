#pragma once

/* 2026-11-29 20:59 (+07): mạng của mạch: Wi-Fi, nhận lệnh từ kiosk, trả trạng thái và ảnh. */

#include <stddef.h>

/* Gọi sau nvs_flash_init, rail_hw_start và rail_camera_start. */
void rail_net_start(void);
void rail_save_wifi(const char *ssid, const char *password);
void rail_save_kiosk(const char *url);
/* Một dòng gồm mã thiết bị, địa chỉ mạng và địa chỉ kiosk. */
void rail_net_describe(char *out, size_t out_len);
