#pragma once

/* 2026-11-29 20:59 (+07): mạng của mạch: Wi-Fi, nhận lệnh từ kiosk, trả trạng thái và ảnh. */

#include <stddef.h>
#include "rail_wifi_core.h"

/* Gọi sau nvs_flash_init, rail_hw_start và rail_camera_start. */
void rail_net_start(void);
/* 2026-12-02 11:09 (+07): thêm một Wi-Fi vào danh sách đã lưu (tối đa 5), không xóa mạng cũ. */
void rail_save_wifi(const char *ssid, const char *password);
bool rail_save_hotspot(const char *ssid, const char *password, const char *kiosk);
void rail_wifi_load(wifi_list_t *list);
void rail_wifi_store(const wifi_list_t *list);
void rail_save_kiosk(const char *url);
/* Một dòng gồm mã thiết bị, địa chỉ mạng và địa chỉ kiosk. */
void rail_net_describe(char *out, size_t out_len);
