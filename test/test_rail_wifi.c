/*
 * 2026-12-02 11:09 (+07): thử danh sách Wi-Fi, chọn mạng theo sóng, DNS bắt cổng trên máy tính.
 *   gcc -Wall -Wextra -Imain test/test_rail_wifi.c main/rail_wifi_core.c -o wifi_test && ./wifi_test
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "rail_wifi_core.h"

int main(void)
{
    wifi_list_t list = {0};
    int order[WIFI_MAX];

    /* thêm, sửa cùng tên thì không nhân đôi và giữ địa chỉ Kiosk cũ */
    wifi_list_add(&list, "Nha", "matkhau1", "http://192.168.1.5:8090");
    wifi_list_add(&list, "Quan", "matkhau2", "");
    wifi_list_add(&list, "Nha", "matkhau9", "");
    assert(list.count == 2);
    assert(strcmp(list.net[1].ssid, "Nha") == 0 && strcmp(list.net[1].pass, "matkhau9") == 0);
    assert(strcmp(list.net[1].kiosk, "http://192.168.1.5:8090") == 0);
    assert(strcmp(list.net[0].ssid, "Quan") == 0 && list.net[0].kiosk[0] == 0);

    /* đầy 5 mạng thì bỏ mạng cũ nhất */
    wifi_list_add(&list, "A", "", "");
    wifi_list_add(&list, "B", "", "");
    wifi_list_add(&list, "C", "", "");
    assert(list.count == 5 && strcmp(list.net[0].ssid, "Quan") == 0);
    wifi_list_add(&list, "D", "", "");
    assert(list.count == 5 && strcmp(list.net[0].ssid, "Nha") == 0 && wifi_list_find(&list, "Quan") < 0);

    assert(wifi_list_remove(&list, "Nha") && list.count == 4);
    assert(!wifi_list_remove(&list, "khong co"));

    /* tên quá dài bị cắt, không tràn */
    char longname[100];
    memset(longname, 'x', sizeof(longname) - 1);
    longname[sizeof(longname) - 1] = 0;
    wifi_list_add(&list, longname, longname, longname);
    assert(strlen(list.net[list.count - 1].ssid) == WIFI_SSID_SIZE - 1);
    assert(strlen(list.net[list.count - 1].kiosk) == WIFI_KIOSK_SIZE - 1);

    /* dữ liệu hỏng đọc từ bộ nhớ được sửa */
    wifi_list_t bad;
    memset(&bad, 'z', sizeof(bad));
    bad.count = 99;
    wifi_list_fix(&bad);
    assert(bad.count == 0);
    memset(&bad, 0, sizeof(bad));
    bad.count = 2;
    strcpy(bad.net[1].ssid, "ok");
    wifi_list_fix(&bad);
    assert(bad.count == 1 && strcmp(bad.net[0].ssid, "ok") == 0);

    /* chọn mạng: chỉ mạng đã lưu và đang có sóng, mạnh nhất trước */
    wifi_list_t known = {0};
    wifi_list_add(&known, "Nha", "", "");
    wifi_list_add(&known, "Quan", "", "");
    wifi_list_add(&known, "Truong", "", "");
    char seen[4][WIFI_SSID_SIZE] = { "Khac", "Quan", "Nha", "Quan" };
    int8_t rssi[4] = { -30, -70, -60, -50 };
    assert(wifi_list_order(&known, seen, rssi, 4, NULL, order) == 2);
    assert(order[0] == 1 && order[1] == 0);
    assert(wifi_list_order(&known, seen, rssi, 4, "Nha", order) == 2);
    assert(order[0] == 0 && order[1] == 1);
    assert(wifi_list_order(&known, seen, rssi, 4, "Truong", order) == 2);
    assert(order[0] == 1 && order[1] == 0);
    assert(wifi_list_order(&known, seen, rssi, 0, NULL, order) == 0);

    /* kiểm tra dữ liệu nhập */
    assert(wifi_kiosk_ok("") && wifi_kiosk_ok("http://192.168.1.5:8090") && wifi_kiosk_ok("https://a.b"));
    assert(!wifi_kiosk_ok("192.168.1.5") && !wifi_kiosk_ok("http://") && !wifi_kiosk_ok("http://a b"));
    assert(!wifi_kiosk_ok("http://a\"b") && !wifi_kiosk_ok("ftp://a"));
    assert(wifi_pass_ok("") && wifi_pass_ok("12345678") && !wifi_pass_ok("1234567"));

    /* DNS: hỏi www.msftconnecttest.com loại A thì trả về 192.168.4.1 */
    uint8_t q[64] = { 0x12, 0x34, 0x01, 0x00, 0, 1, 0, 0, 0, 0, 0, 0 };
    int n = 12;
    const char *labels[] = { "www", "msftconnecttest", "com" };
    for (int i = 0; i < 3; i++) {
        q[n++] = (uint8_t)strlen(labels[i]);
        memcpy(q + n, labels[i], strlen(labels[i]));
        n += (int)strlen(labels[i]);
    }
    q[n++] = 0; q[n++] = 0; q[n++] = 1; q[n++] = 0; q[n++] = 1;
    uint8_t r[128];
    int m = wifi_dns_answer(q, n, r, sizeof(r), 0xC0A80401u);
    assert(m == n + 16);
    assert(r[0] == 0x12 && r[1] == 0x34 && r[2] == 0x81 && r[3] == 0x80 && r[7] == 1);
    assert(r[m - 4] == 192 && r[m - 3] == 168 && r[m - 2] == 4 && r[m - 1] == 1);
    /* loại AAAA: trả lời rỗng, không có địa chỉ */
    q[n - 3] = 28;
    m = wifi_dns_answer(q, n, r, sizeof(r), 0xC0A80401u);
    assert(m == n && r[7] == 0);
    /* gói hỏng hoặc đã là trả lời thì bỏ */
    assert(wifi_dns_answer(q, 10, r, sizeof(r), 1) == 0);
    q[2] = 0x81;
    assert(wifi_dns_answer(q, n, r, sizeof(r), 1) == 0);
    q[2] = 0x01;
    q[12] = 60;
    assert(wifi_dns_answer(q, n, r, sizeof(r), 1) == 0);

    /* JSON: thêm \ trước " và \, không tràn bộ đệm */
    char out[16];
    assert(wifi_json_escape("a\"b\\c", out, sizeof(out)) == 7 && strcmp(out, "a\\\"b\\\\c") == 0);
    assert(wifi_json_escape("abcdefghijklmnopqrstuvwxyz", out, sizeof(out)) == 15);
    assert(wifi_json_escape("x\ny", out, sizeof(out)) == 2 && strcmp(out, "xy") == 0);

    puts("rail wifi OK");
    return 0;
}
