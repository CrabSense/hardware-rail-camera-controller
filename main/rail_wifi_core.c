/* 2026-12-02 11:09 (+07): xem rail_wifi_core.h. */
#include "rail_wifi_core.h"

#include <string.h>

static void copy(char *to, size_t size, const char *from)
{
    size_t length = from == NULL ? 0 : strlen(from);

    if (length >= size) {
        length = size - 1;
    }
    if (length > 0) {
        memcpy(to, from, length);
    }
    to[length] = 0;
}

int wifi_list_find(const wifi_list_t *list, const char *ssid)
{
    for (int i = 0; i < list->count; i++) {
        if (strcmp(list->net[i].ssid, ssid) == 0) {
            return i;
        }
    }
    return -1;
}

static void drop(wifi_list_t *list, int index)
{
    for (int i = index; i + 1 < list->count; i++) {
        list->net[i] = list->net[i + 1];
    }
    list->count--;
}

void wifi_list_add(wifi_list_t *list, const char *ssid, const char *pass, const char *kiosk)
{
    wifi_net_t entry = {0};
    int found = wifi_list_find(list, ssid);

    copy(entry.ssid, sizeof(entry.ssid), ssid);
    copy(entry.pass, sizeof(entry.pass), pass);
    if (kiosk != NULL && kiosk[0] != 0) {
        copy(entry.kiosk, sizeof(entry.kiosk), kiosk);
    } else if (found >= 0) {
        copy(entry.kiosk, sizeof(entry.kiosk), list->net[found].kiosk);
    }
    if (found >= 0) {
        drop(list, found);
    } else if (list->count == WIFI_MAX) {
        drop(list, 0);
    }
    list->net[list->count++] = entry;
}

bool wifi_list_remove(wifi_list_t *list, const char *ssid)
{
    int found = wifi_list_find(list, ssid);

    if (found < 0) {
        return false;
    }
    drop(list, found);
    return true;
}

void wifi_list_fix(wifi_list_t *list)
{
    if (list->count < 0 || list->count > WIFI_MAX) {
        list->count = 0;
    }
    for (int i = 0; i < list->count; i++) {
        list->net[i].ssid[WIFI_SSID_SIZE - 1] = 0;
        list->net[i].pass[WIFI_PASS_SIZE - 1] = 0;
        list->net[i].kiosk[WIFI_KIOSK_SIZE - 1] = 0;
    }
    /* Mạng không có tên thì bỏ. */
    for (int i = list->count - 1; i >= 0; i--) {
        if (list->net[i].ssid[0] == 0) {
            drop(list, i);
        }
    }
}

int wifi_list_order(const wifi_list_t *list, const char (*seen_ssid)[WIFI_SSID_SIZE], const int8_t *seen_rssi,
                    int seen, const char *preferred, int order[WIFI_MAX])
{
    int best[WIFI_MAX];
    int count = 0;

    for (int i = 0; i < list->count; i++) {
        int strongest = -128;
        bool visible = false;
        for (int s = 0; s < seen; s++) {
            if (strcmp(seen_ssid[s], list->net[i].ssid) == 0 && seen_rssi[s] >= strongest) {
                strongest = seen_rssi[s];
                visible = true;
            }
        }
        if (!visible) {
            continue;
        }
        if (preferred && strcmp(list->net[i].ssid, preferred) == 0) {
            strongest = INT8_MAX + 1;
        }
        /* Ưu tiên hotspot đã chọn, rồi đến độ mạnh của sóng. */
        int at = count;
        while (at > 0 && best[at - 1] <= strongest) {
            at--;
        }
        for (int m = count; m > at; m--) {
            order[m] = order[m - 1];
            best[m] = best[m - 1];
        }
        order[at] = i;
        best[at] = strongest;
        count++;
    }
    return count;
}

bool wifi_kiosk_ok(const char *url)
{
    size_t length = strlen(url);

    if (length == 0) {
        return true;
    }
    if (length >= WIFI_KIOSK_SIZE) {
        return false;
    }
    if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) {
        return false;
    }
    for (size_t i = 0; i < length; i++) {
        if ((unsigned char)url[i] <= ' ' || url[i] == '"' || url[i] == '\\') {
            return false;
        }
    }
    return length > (url[4] == 's' ? 8u : 7u);
}

bool wifi_pass_ok(const char *pass)
{
    size_t length = strlen(pass);

    return length == 0 || (length >= 8 && length < WIFI_PASS_SIZE);
}

int wifi_dns_answer(const uint8_t *query, int length, uint8_t *out, int capacity, uint32_t ip)
{
    int pos = 12;
    int question_end;
    uint16_t type;

    if (length < 17 || length > capacity - 16 || (query[2] & 0x80) != 0 || query[4] != 0 || query[5] != 1) {
        return 0;
    }
    while (pos < length && query[pos] != 0) {
        if ((query[pos] & 0xC0) != 0 || pos + query[pos] + 1 >= length) {
            return 0;
        }
        pos += query[pos] + 1;
    }
    question_end = pos + 5;
    if (question_end > length) {
        return 0;
    }
    type = (uint16_t)((query[pos + 1] << 8) | query[pos + 2]);

    /* Chỉ giữ đầu khung và câu hỏi đầu tiên. */
    memcpy(out, query, (size_t)question_end);
    out[2] = 0x81;
    out[3] = 0x80;
    out[6] = 0;
    out[7] = (type == 1) ? 1 : 0;
    out[8] = out[9] = out[10] = out[11] = 0;
    if (type != 1) {
        return question_end;
    }
    uint8_t *a = out + question_end;
    a[0] = 0xC0; a[1] = 0x0C;
    a[2] = 0; a[3] = 1;
    a[4] = 0; a[5] = 1;
    a[6] = 0; a[7] = 0; a[8] = 0; a[9] = 30;
    a[10] = 0; a[11] = 4;
    a[12] = (uint8_t)(ip >> 24);
    a[13] = (uint8_t)(ip >> 16);
    a[14] = (uint8_t)(ip >> 8);
    a[15] = (uint8_t)ip;
    return question_end + 16;
}

size_t wifi_json_escape(const char *text, char *out, size_t capacity)
{
    size_t used = 0;

    if (capacity == 0) {
        return 0;
    }
    for (; *text != 0; text++) {
        unsigned char c = (unsigned char)*text;
        if (c < 32) {
            continue;
        }
        size_t need = (c == '"' || c == '\\') ? 2 : 1;
        if (used + need + 1 > capacity) {
            break;
        }
        if (need == 2) {
            out[used++] = '\\';
        }
        out[used++] = (char)c;
    }
    out[used] = 0;
    return used;
}
