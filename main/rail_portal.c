/* 2026-12-02 11:09 (+07): xem rail_portal.h. */
#include "rail_portal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "json_field.h"
#include "lwip/sockets.h"
#include "rail_net.h"

#define SCAN_MAX 15
#define AP_IP 0xC0A80401u /* 192.168.4.1 */
#define IDLE_RESTART_S 180

extern const char portal_html[] asm("_binary_portal_html_start");

static const char *TAG = "rail_portal";
static char device[24];
static char found_ssid[SCAN_MAX][WIFI_SSID_SIZE];
static int8_t found_rssi[SCAN_MAX];
static bool found_secure[SCAN_MAX];
static int found_count;

int rail_wifi_scan(char (*ssid)[WIFI_SSID_SIZE], int8_t *rssi, bool *secure, int max)
{
    uint16_t total = 0;
    uint16_t number = 24;
    wifi_ap_record_t *records;
    int count = 0;

    if (esp_wifi_scan_start(NULL, true) != ESP_OK) {
        return 0;
    }
    esp_wifi_scan_get_ap_num(&total);
    if (total < number) {
        number = total;
    }
    records = calloc(24, sizeof(*records));
    if (records == NULL) {
        esp_wifi_clear_ap_list();
        return 0;
    }
    if (esp_wifi_scan_get_ap_records(&number, records) != ESP_OK) {
        number = 0;
    }
    for (int i = 0; i < number; i++) {
        const char *name = (const char *)records[i].ssid;
        int at = -1;
        if (name[0] == 0) {
            continue;
        }
        for (int k = 0; k < count; k++) {
            if (strcmp(ssid[k], name) == 0) {
                at = k;
            }
        }
        if (at >= 0) {
            if (records[i].rssi > rssi[at]) {
                rssi[at] = records[i].rssi;
            }
            continue;
        }
        if (count == max) {
            continue;
        }
        snprintf(ssid[count], WIFI_SSID_SIZE, "%s", name);
        rssi[count] = records[i].rssi;
        secure[count] = records[i].authmode != WIFI_AUTH_OPEN;
        count++;
    }
    free(records);
    /* Mạnh trước. */
    for (int a = 1; a < count; a++) {
        for (int b = a; b > 0 && rssi[b] > rssi[b - 1]; b--) {
            char name[WIFI_SSID_SIZE];
            int8_t level = rssi[b];
            bool lock = secure[b];
            memcpy(name, ssid[b], sizeof(name));
            memcpy(ssid[b], ssid[b - 1], sizeof(name));
            memcpy(ssid[b - 1], name, sizeof(name));
            rssi[b] = rssi[b - 1];
            secure[b] = secure[b - 1];
            rssi[b - 1] = level;
            secure[b - 1] = lock;
        }
    }
    return count;
}

static void rescan(void)
{
    found_count = rail_wifi_scan(found_ssid, found_rssi, found_secure, SCAN_MAX);
}

static bool read_body(httpd_req_t *req, char *body, size_t cap)
{
    size_t total = 0;

    if (req->content_len <= 0 || (size_t)req->content_len >= cap) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "body");
        return false;
    }
    while (total < (size_t)req->content_len) {
        int received = httpd_req_recv(req, body + total, req->content_len - total);
        if (received <= 0) {
            return false;
        }
        total += (size_t)received;
    }
    body[total] = 0;
    return true;
}

static esp_err_t answer(httpd_req_t *req, bool success, const char *message)
{
    char body[96];

    snprintf(body, sizeof(body), "{\"success\":%s,\"message\":\"%s\"}", success ? "true" : "false", message);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, body);
}

static esp_err_t page_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, portal_html);
}

/* Không gửi mật khẩu ra trang, chỉ gửi tên, địa chỉ Kiosk và sóng. */
static esp_err_t send_list(httpd_req_t *req)
{
    static wifi_list_t list;
    const size_t cap = 3072;
    char *out = malloc(cap);
    char name[80];
    size_t n;

    if (out == NULL) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "memory");
    }
    rail_wifi_load(&list);
    n = (size_t)snprintf(out, cap, "{\"device\":\"%s\",\"scan\":[", device);
    for (int i = 0; i < found_count && n + 160 < cap; i++) {
        wifi_json_escape(found_ssid[i], name, sizeof(name));
        n += (size_t)snprintf(out + n, cap - n, "%s{\"ssid\":\"%s\",\"rssi\":%d,\"secure\":%s,\"saved\":%s}",
                              i ? "," : "", name, found_rssi[i], found_secure[i] ? "true" : "false",
                              wifi_list_find(&list, found_ssid[i]) >= 0 ? "true" : "false");
    }
    n += (size_t)snprintf(out + n, cap - n, "],\"saved\":[");
    for (int i = list.count - 1; i >= 0 && n + 220 < cap; i--) {
        char kiosk[WIFI_KIOSK_SIZE * 2];
        wifi_json_escape(list.net[i].ssid, name, sizeof(name));
        wifi_json_escape(list.net[i].kiosk, kiosk, sizeof(kiosk));
        n += (size_t)snprintf(out + n, cap - n, "%s{\"ssid\":\"%s\",\"kiosk\":\"%s\"}",
                              i == list.count - 1 ? "" : ",", name, kiosk);
    }
    snprintf(out + n, cap - n, "]}");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, out);
    free(out);
    return err;
}

static esp_err_t wifi_get(httpd_req_t *req)
{
    return send_list(req);
}

static esp_err_t rescan_post(httpd_req_t *req)
{
    char body[16];

    if (req->content_len > 0 && (size_t)req->content_len < sizeof(body)) {
        read_body(req, body, sizeof(body));
    }
    rescan();
    return send_list(req);
}

static esp_err_t add_post(httpd_req_t *req)
{
    static wifi_list_t list;
    char body[400];
    char ssid[WIFI_SSID_SIZE];
    char pass[WIFI_PASS_SIZE];
    char kiosk[WIFI_KIOSK_SIZE];

    if (!read_body(req, body, sizeof(body))) {
        return ESP_FAIL;
    }
    if (strchr(body, '\\') != NULL) {
        return answer(req, false, "Tên hoặc mật khẩu có dấu \\ hoặc \\\" chưa được hỗ trợ.");
    }
    if (!json_field(body, "ssid", ssid, sizeof(ssid)) || ssid[0] == 0) {
        return answer(req, false, "Thiếu tên Wi-Fi.");
    }
    if (!json_field(body, "password", pass, sizeof(pass))) {
        pass[0] = 0;
    }
    if (!json_field(body, "kioskUrl", kiosk, sizeof(kiosk))) {
        kiosk[0] = 0;
    }
    if (!wifi_pass_ok(pass)) {
        return answer(req, false, "Mật khẩu Wi-Fi phải từ 8 ký tự.");
    }
    if (!wifi_kiosk_ok(kiosk)) {
        return answer(req, false, "Địa chỉ Kiosk phải bắt đầu bằng http://");
    }
    rail_wifi_load(&list);
    wifi_list_add(&list, ssid, pass, kiosk);
    rail_wifi_store(&list);
    ESP_LOGI(TAG, "da luu wifi, khoi dong lai");
    answer(req, true, "da luu");
    vTaskDelay(pdMS_TO_TICKS(800));
    esp_restart();
    return ESP_OK;
}

static esp_err_t delete_post(httpd_req_t *req)
{
    static wifi_list_t list;
    char body[120];
    char ssid[WIFI_SSID_SIZE];

    if (!read_body(req, body, sizeof(body))) {
        return ESP_FAIL;
    }
    if (json_field(body, "ssid", ssid, sizeof(ssid))) {
        rail_wifi_load(&list);
        if (wifi_list_remove(&list, ssid)) {
            rail_wifi_store(&list);
        }
    }
    return send_list(req);
}

/* Mọi địa chỉ khác (kiểm tra mạng của Windows, Android, iOS) chuyển về trang cấu hình. */
static esp_err_t redirect(httpd_req_t *req, httpd_err_code_t error)
{
    (void)error;
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, "chuyen den trang cau hinh", HTTPD_RESP_USE_STRLEN);
}

static void dns_task(void *arg)
{
    uint8_t query[256];
    uint8_t reply[272];
    struct sockaddr_in local = { .sin_family = AF_INET, .sin_port = htons(53) };
    int sock = socket(AF_INET, SOCK_DGRAM, 0);

    (void)arg;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    if (sock < 0 || bind(sock, (struct sockaddr *)&local, sizeof(local)) != 0) {
        ESP_LOGE(TAG, "dns loi");
        vTaskDelete(NULL);
        return;
    }
    while (1) {
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        int length = recvfrom(sock, query, sizeof(query), 0, (struct sockaddr *)&from, &from_len);
        if (length <= 0) {
            continue;
        }
        int size = wifi_dns_answer(query, length, reply, sizeof(reply), AP_IP);
        if (size > 0) {
            sendto(sock, reply, (size_t)size, 0, (struct sockaddr *)&from, from_len);
        }
    }
}

/* Không ai nối vào trong 3 phút thì khởi động lại để thử mạng đã lưu (router có thể vừa bật lại). */
static void idle_task(void *arg)
{
    int idle = 0;

    (void)arg;
    while (1) {
        wifi_sta_list_t stations;
        vTaskDelay(pdMS_TO_TICKS(10000));
        if (esp_wifi_ap_get_sta_list(&stations) == ESP_OK && stations.num > 0) {
            idle = 0;
        } else {
            idle += 10;
        }
        if (idle >= IDLE_RESTART_S) {
            ESP_LOGI(TAG, "khong ai cau hinh, khoi dong lai");
            esp_restart();
        }
    }
}

void rail_portal_run(const char *device_code)
{
    wifi_config_t wifi = {0};
    httpd_handle_t server = NULL;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    httpd_uri_t page = { .uri = "/", .method = HTTP_GET, .handler = page_get };
    httpd_uri_t list_get = { .uri = "/api/wifi", .method = HTTP_GET, .handler = wifi_get };
    httpd_uri_t add = { .uri = "/api/wifi", .method = HTTP_POST, .handler = add_post };
    httpd_uri_t del = { .uri = "/api/wifi/delete", .method = HTTP_POST, .handler = delete_post };
    httpd_uri_t scan = { .uri = "/api/rescan", .method = HTTP_POST, .handler = rescan_post };

    snprintf(device, sizeof(device), "%s", device_code);
    esp_netif_create_default_wifi_ap();
    memcpy(wifi.ap.ssid, device, strlen(device));
    wifi.ap.ssid_len = (uint8_t)strlen(device);
    wifi.ap.channel = 1;
    wifi.ap.max_connection = 4;
    wifi.ap.authmode = WIFI_AUTH_OPEN;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi));
    ESP_ERROR_CHECK(esp_wifi_start());
    rescan();

    /* Ít ổ cắm để còn chỗ cho DNS. */
    config.stack_size = 6144;
    config.max_open_sockets = 4;
    config.lru_purge_enable = true;
    if (httpd_start(&server, &config) == ESP_OK) {
        httpd_register_uri_handler(server, &page);
        httpd_register_uri_handler(server, &list_get);
        httpd_register_uri_handler(server, &add);
        httpd_register_uri_handler(server, &del);
        httpd_register_uri_handler(server, &scan);
        httpd_register_err_handler(server, HTTPD_404_NOT_FOUND, redirect);
    }
    xTaskCreate(dns_task, "dns", 4096, NULL, 4, NULL);
    xTaskCreate(idle_task, "portal_idle", 3072, NULL, 3, NULL);
    ESP_LOGI(TAG, "cau hinh wifi: noi vao %s", device);
}
