#pragma once

/*
 * 2026-12-02 11:09 (+07): danh sách Wi-Fi đã lưu, chọn mạng theo sóng và trả lời DNS cho trang cấu hình.
 * Không dùng ESP-IDF nên thử được trên máy tính.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WIFI_MAX 5
#define WIFI_SSID_SIZE 33
#define WIFI_PASS_SIZE 65
#define WIFI_KIOSK_SIZE 80

typedef struct {
    char ssid[WIFI_SSID_SIZE];
    char pass[WIFI_PASS_SIZE];
    char kiosk[WIFI_KIOSK_SIZE];
} wifi_net_t;

/* Mạng mới nhất nằm cuối. */
typedef struct {
    wifi_net_t net[WIFI_MAX];
    int count;
} wifi_list_t;

/* Thêm hoặc sửa mạng cùng tên (đưa lên cuối). Đầy thì bỏ mạng cũ nhất. Kiosk rỗng thì giữ địa chỉ cũ. */
void wifi_list_add(wifi_list_t *list, const char *ssid, const char *pass, const char *kiosk);
bool wifi_list_remove(wifi_list_t *list, const char *ssid);
/* Sửa lại danh sách đọc từ bộ nhớ cho hợp lệ (số lượng, ký tự kết thúc). */
void wifi_list_fix(wifi_list_t *list);
int wifi_list_find(const wifi_list_t *list, const char *ssid);

/* Chỉ số các mạng đã lưu đang có sóng, mạnh nhất trước. Trả về số mạng. */
int wifi_list_order(const wifi_list_t *list, const char (*seen_ssid)[WIFI_SSID_SIZE], const int8_t *seen_rssi,
                    int seen, const char *preferred, int order[WIFI_MAX]);

/* Địa chỉ Kiosk hợp lệ: rỗng, hoặc http(s)://... không dấu cách. */
bool wifi_kiosk_ok(const char *url);
/* Mật khẩu hợp lệ: rỗng (mạng mở) hoặc 8..64 ký tự. */
bool wifi_pass_ok(const char *pass);

/* Trả lời mọi câu hỏi tên miền bằng một địa chỉ IPv4 (host order). Trả độ dài hoặc 0 nếu không phải câu hỏi. */
int wifi_dns_answer(const uint8_t *query, int length, uint8_t *out, int capacity, uint32_t ip);

/* Chép chuỗi vào JSON, thêm \ trước " và \, bỏ ký tự điều khiển. Trả số byte đã ghi (không tính NUL). */
size_t wifi_json_escape(const char *text, char *out, size_t capacity);
