#pragma once

/*
 * 2026-12-02 11:09 (+07): trang cấu hình Wi-Fi của controller.
 * Controller tự phát Wi-Fi mở tên RailCam-XXXX, trả lời DNS về chính nó và dựng trang chọn mạng,
 * để Windows hiện "Action needed" và mở trình duyệt. Trong lúc này controller không nhận lệnh chạy động cơ.
 */

#include <stdbool.h>
#include <stdint.h>
#include "rail_wifi_core.h"

/* Quét Wi-Fi xung quanh (chặn vài giây). Mạng cùng tên chỉ lấy sóng mạnh nhất, xếp mạnh trước. Trả số mạng. */
int rail_wifi_scan(char (*ssid)[WIFI_SSID_SIZE], int8_t *rssi, bool *secure, int max);

/* Bật chế độ cấu hình. Không quay lại; thêm mạng xong thì tự khởi động lại. */
void rail_portal_run(const char *device_code);
