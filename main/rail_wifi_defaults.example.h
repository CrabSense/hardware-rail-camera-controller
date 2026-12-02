#pragma once

/*
 * 2026-12-02 15:55 (+07): Wi-Fi ghi sẵn trong code, tối đa 5 mạng.
 * Cách dùng: chép file này thành main/rail_wifi_defaults.h (file đó bị git bỏ qua, không đưa mật khẩu lên git),
 * sửa tên mạng, mật khẩu, địa chỉ Kiosk rồi build và nạp lại.
 * Mật khẩu rỗng "" là mạng mở. Địa chỉ Kiosk có dạng "http://192.168.1.10:8090"; rỗng thì dùng địa chỉ đã lưu.
 */
#define RAIL_WIFI_DEFAULTS \
    /* { "TenWifi1", "matkhau1", "http://192.168.1.10:8090" }, */ \
    /* { "TenWifi2", "matkhau2", "http://172.20.10.2:8090" }, */
