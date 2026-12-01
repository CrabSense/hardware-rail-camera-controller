/*
 * 2026-11-29 20:59 (+07): lệnh theo mm (move, home, jog, setzero, stop, lamp), trạng thái khung ray,
 * lấy ảnh qua /api/capture và dừng khung khi mất Wi-Fi.
 * 2026-11-30 17:04 (+07): thêm lệnh unzero; mất Wi-Fi thì bỏ gốc.
 * 2026-11-30 22:42 (+07): tốc độ theo phần trăm ("percent"), lệnh manual (chỉnh tay).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_mac.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "esp_system.h"
#include "json_field.h"
#include "rail_camera.h"
#include "rail_hw.h"
#include "rail_motion.h"
#include "rail_net.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define RAIL_FIRMWARE "2.0.0"
#define RAIL_HARDWARE "JC-ESP32P4-M3"

static const char *TAG = "rail_net";
static char kiosk_url[80];
static char ip_text[16];
static char device_code[24];
static char mac_text[18];
static bool http_started;
static bool sta_mode;

static void nvs_put(const char *key, const char *value)
{
    nvs_handle_t handle;
    if (nvs_open("rail", NVS_READWRITE, &handle) != ESP_OK) {
        return;
    }
    nvs_set_str(handle, key, value);
    nvs_commit(handle);
    nvs_close(handle);
}

static bool nvs_get(const char *key, char *out, size_t out_len)
{
    nvs_handle_t handle;
    size_t len = out_len;
    out[0] = 0;
    if (nvs_open("rail", NVS_READONLY, &handle) != ESP_OK) {
        return false;
    }
    esp_err_t err = nvs_get_str(handle, key, out, &len);
    nvs_close(handle);
    return err == ESP_OK && out[0] != 0;
}

void rail_save_wifi(const char *ssid, const char *password)
{
    nvs_put("ssid", ssid);
    nvs_put("pass", password);
}

void rail_save_kiosk(const char *url)
{
    snprintf(kiosk_url, sizeof(kiosk_url), "%s", url);
    nvs_put("kiosk", kiosk_url);
}

void rail_net_describe(char *out, size_t out_len)
{
    snprintf(out, out_len, "%s ip %s kiosk %s", device_code,
             ip_text[0] ? ip_text : "chua co", kiosk_url[0] ? kiosk_url : "chua dat");
}

static bool read_body(httpd_req_t *req, char *body, size_t cap);

static bool number(const char *body, const char *key, float *out)
{
    char text[24];
    char *end;

    if (!json_field(body, key, text, sizeof(text))) {
        return false;
    }
    *out = strtof(text, &end);
    return end != text && *end == 0 && isfinite(*out);
}

/* Trả NULL khi mạch nhận lệnh, ngược lại trả mã lỗi. */
static const char *run_command(const char *body, const char *cmd)
{
    char id[RAIL_ID_SIZE];
    char axis[4];
    float x = 0;
    float z = 0;
    float distance = 0;
    float speed = 0;
    float max_x = 0;
    float max_z = 0;
    float channel = 0;
    float value = 0;
    float percent = 0;

    if (!json_field(body, "id", id, sizeof(id))) {
        id[0] = 0;
    }
    for (char *c = id; *c != 0; c++) {
        if (*c == '\\' || (unsigned char)*c < 32) {
            *c = '_';
        }
    }
    number(body, "speed", &speed);
    /* 2026-11-30 22:42 (+07): phần trăm được ưu tiên hơn mm/s. Số âm gửi lên bị bỏ qua. */
    if (speed < 0) {
        speed = 0;
    }
    if (number(body, "percent", &percent) && percent >= 1) {
        speed = RAIL_PERCENT(percent > 100 ? 100 : percent);
    }
    number(body, "maxX", &max_x);
    number(body, "maxZ", &max_z);
    bool one_motor = number(body, "channel", &channel);

    if (strcmp(cmd, "move") == 0) {
        if (!number(body, "x", &x) || !number(body, "z", &z)) {
            return "bad_request";
        }
        return rail_motion_move(id, x, z, speed, max_x, max_z);
    }
    if (strcmp(cmd, "home") == 0) {
        return rail_motion_home(id, speed);
    }
    if (strcmp(cmd, "jog") == 0) {
        if (!json_field(body, "axis", axis, sizeof(axis)) || (strcmp(axis, "x") != 0 && strcmp(axis, "z") != 0)
                || !number(body, "distance", &distance)) {
            return "bad_request";
        }
        return rail_motion_jog(id, axis[0] == 'x' ? RAIL_X : RAIL_Z, distance, speed, max_x, max_z);
    }
    if (strcmp(cmd, "setzero") == 0) {
        return rail_motion_set_zero();
    }
    // 2026-11-30 17:03 (+07): kiosk bắt bỏ gốc sau khi mất mạng hoặc lỗi chuyển động.
    if (strcmp(cmd, "unzero") == 0) {
        rail_motion_forget_zero();
        return NULL;
    }
    // 2026-12-01 21:56 (+07): giữ hộ bốn góc vùng chạy kiosk chuyển xuống.
    if (strcmp(cmd, "corners") == 0) {
        char data[RAIL_CORNERS_SIZE];
        if (!json_field(body, "data", data, sizeof(data))) {
            return "bad_request";
        }
        return rail_motion_set_corners(data);
    }
    if (strcmp(cmd, "manual") == 0) {
        if (!number(body, "on", &value)) {
            return "bad_request";
        }
        return rail_motion_manual(value != 0);
    }
    if (strcmp(cmd, "stop") == 0 && !one_motor) {
        rail_motion_stop(NULL);
        return NULL;
    }
    if (strcmp(cmd, "lamp") == 0) {
        if (!number(body, "on", &value)) {
            return "bad_request";
        }
        rail_lamp(value != 0);
        return NULL;
    }
    /* Lệnh chạy thử từng động cơ. */
    if (!one_motor || channel < 1 || channel > RAIL_MOTORS) {
        return "bad_request";
    }
    if (strcmp(cmd, "hz") == 0) {
        if (!number(body, "hz", &value)) {
            return "bad_request";
        }
        rail_motion_motor_hz((int)channel, (int)value);
        return NULL;
    }
    if (strcmp(cmd, "fwd") == 0) {
        return rail_motion_motor((int)channel, 1);
    }
    if (strcmp(cmd, "rev") == 0) {
        return rail_motion_motor((int)channel, -1);
    }
    if (strcmp(cmd, "stop") == 0) {
        return rail_motion_motor((int)channel, 0);
    }
    return "bad_request";
}

static esp_err_t command_post(httpd_req_t *req)
{
    char body[320];
    char cmd[12];
    char answer[64];
    const char *error;

    if (!read_body(req, body, sizeof(body))) {
        return ESP_FAIL;
    }
    if (!json_field(body, "command", cmd, sizeof(cmd))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "command");
        return ESP_FAIL;
    }
    error = run_command(body, cmd);
    if (error == NULL) {
        snprintf(answer, sizeof(answer), "{\"success\":true}");
    } else {
        snprintf(answer, sizeof(answer), "{\"success\":false,\"error\":\"%s\"}", error);
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, answer);
}

static esp_err_t status_get(httpd_req_t *req)
{
    char body[560];
    rail_status_t rail;

    rail_motion_status(&rail);
    snprintf(body, sizeof(body),
             "{\"deviceCode\":\"%s\",\"ip\":\"%s\",\"m1\":%d,\"m2\":%d,\"m3\":%d,"
             "\"rail\":{\"state\":\"%s\",\"homed\":%s,\"x\":%.2f,\"z\":%.2f,"
             "\"lastId\":\"%s\",\"result\":\"%s\",\"error\":\"%s\","
             "\"camera\":%s,\"lamp\":%s,\"manual\":%s,\"corners\":\"%s\"}}",
             device_code, ip_text,
             rail.motor_on[0], rail.motor_on[1], rail.motor_on[2],
             rail.moving ? "moving" : "idle", rail.homed ? "true" : "false", rail.x, rail.z,
             rail.last_id, rail.result, rail.error,
             rail_camera_ready() ? "true" : "false", rail_lamp_is_on() ? "true" : "false",
             rail.manual ? "true" : "false", rail.corners);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, body);
}

static esp_err_t capture_get(httpd_req_t *req)
{
    const uint8_t *jpeg;
    size_t size;
    esp_err_t err = rail_camera_capture(&jpeg, &size);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "chup loi: %s", esp_err_to_name(err));
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"success\":false,\"error\":\"camera\"}");
    }
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    err = httpd_resp_send(req, (const char *)jpeg, (ssize_t)size);
    rail_camera_release();
    return err;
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

static esp_err_t provision_post(httpd_req_t *req)
{
    char body[384];
    char ssid[33];
    char password[65];
    char kiosk[80];

    if (sta_mode) {
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"success\":false,\"message\":\"da co wifi\"}");
    }
    if (!read_body(req, body, sizeof(body))) {
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "application/json");
    if (!json_field(body, "ssid", ssid, sizeof(ssid)) || ssid[0] == 0) {
        if (!json_field(body, "kioskUrl", kiosk, sizeof(kiosk)) || kiosk[0] == 0) {
            return httpd_resp_sendstr(req, "{\"success\":false,\"message\":\"ssid\"}");
        }
        rail_save_kiosk(kiosk);
        return httpd_resp_sendstr(req, "{\"success\":true,\"message\":\"da luu kiosk\"}");
    }
    if (!json_field(body, "password", password, sizeof(password))) {
        password[0] = 0;
    }
    rail_save_wifi(ssid, password);
    if (json_field(body, "kioskUrl", kiosk, sizeof(kiosk)) && kiosk[0] != 0) {
        rail_save_kiosk(kiosk);
    }
    httpd_resp_sendstr(req, "{\"success\":true,\"message\":\"da luu, reset\"}");
    vTaskDelay(pdMS_TO_TICKS(400));
    esp_restart();
    return ESP_OK;
}

static esp_err_t info_get(httpd_req_t *req)
{
    char body[420];
    snprintf(body, sizeof(body),
             "{\"deviceCode\":\"%s\",\"mac\":\"%s\",\"firmware\":\"" RAIL_FIRMWARE "\","
             "\"hardware\":\"" RAIL_HARDWARE "\",\"ipAddress\":\"%s\",\"kioskUrl\":\"%s\","
             "\"provisioning\":%s,\"motors\":["
             "{\"channel\":1,\"sensor\":\"m1\"},"
             "{\"channel\":2,\"sensor\":\"m2\"},"
             "{\"channel\":3,\"sensor\":\"m3\"}]}",
             device_code, mac_text, ip_text, kiosk_url, sta_mode ? "false" : "true");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, body);
}

static void start_http(void)
{
    httpd_handle_t server = NULL;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    httpd_uri_t command = {
        .uri = "/api/command",
        .method = HTTP_POST,
        .handler = command_post,
    };
    httpd_uri_t status = {
        .uri = "/api/status",
        .method = HTTP_GET,
        .handler = status_get,
    };
    httpd_uri_t provision = {
        .uri = "/api/provision",
        .method = HTTP_POST,
        .handler = provision_post,
    };
    httpd_uri_t info = {
        .uri = "/api/info",
        .method = HTTP_GET,
        .handler = info_get,
    };
    httpd_uri_t capture = {
        .uri = "/api/capture",
        .method = HTTP_GET,
        .handler = capture_get,
    };
    config.stack_size = 8192;
    config.lru_purge_enable = true;
    if (http_started || httpd_start(&server, &config) != ESP_OK) {
        return;
    }
    httpd_register_uri_handler(server, &command);
    httpd_register_uri_handler(server, &status);
    httpd_register_uri_handler(server, &provision);
    httpd_register_uri_handler(server, &info);
    httpd_register_uri_handler(server, &capture);
    http_started = true;
    ESP_LOGI(TAG, "http 80");
}

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    (void)data;
    if (!sta_mode || id != WIFI_EVENT_STA_DISCONNECTED) {
        return;
    }
    /* Chỉ dừng khi đang có mạng rồi mất; chưa vào được mạng thì vẫn thử bằng cáp được. */
    if (ip_text[0] != 0) {
        rail_motion_stop("wifi");
        // 2026-11-30 17:03 (+07): mất Wi-Fi thì bắt đặt lại gốc, kể cả khi khung đang đứng yên.
        rail_motion_forget_zero();
        // 2026-12-01 21:56 (+07): mất Wi-Fi thì xóa luôn bốn góc, phải ghi lại.
        rail_motion_set_corners(RAIL_NO_CORNERS);
    }
    ip_text[0] = 0;
    /* ponytail: nối lại sau 1 giây cố định, chưa có backoff. */
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_wifi_connect();
}

static void on_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    ip_event_got_ip_t *event = data;
    (void)arg;
    (void)base;
    (void)id;
    snprintf(ip_text, sizeof(ip_text), IPSTR, IP2STR(&event->ip_info.ip));
    ESP_LOGI(TAG, "ip %s", ip_text);
    start_http();
}

static void post_json(const char *url, const char *body)
{
    esp_http_client_config_t config = { .url = url, .timeout_ms = 3000 };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        return;
    }
    esp_http_client_set_method(client, HTTP_METHOD_POST);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_post_field(client, body, strlen(body));
    esp_http_client_perform(client);
    esp_http_client_cleanup(client);
}

static void telemetry_task(void *arg)
{
    char url[112];
    char body[480];
    int tick = 0;
    (void)arg;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        if (ip_text[0] == 0 || kiosk_url[0] == 0) {
            continue;
        }
        if (tick++ % 3 == 0) {
            snprintf(url, sizeof(url), "%s/api/controllers/register", kiosk_url);
            snprintf(body, sizeof(body),
                     "{\"deviceCode\":\"%s\",\"controller_id\":\"%s\",\"mac\":\"%s\","
                     "\"firmware\":\"" RAIL_FIRMWARE "\",\"hardware\":\"" RAIL_HARDWARE "\","
                     "\"ipAddress\":\"%s\"}",
                     device_code, device_code, mac_text, ip_text);
            post_json(url, body);
        }
        rail_status_t rail;
        rail_motion_status(&rail);
        snprintf(url, sizeof(url), "%s/api/telemetry", kiosk_url);
        snprintf(body, sizeof(body),
                 "{\"deviceCode\":\"%s\",\"mac\":\"%s\",\"ipAddress\":\"%s\","
                 "\"readings\":["
                 "{\"pin\":1,\"sensor\":\"m1\",\"val\":%d,\"unit\":\"run\"},"
                 "{\"pin\":2,\"sensor\":\"m2\",\"val\":%d,\"unit\":\"run\"},"
                 "{\"pin\":3,\"sensor\":\"m3\",\"val\":%d,\"unit\":\"run\"}]}",
                 device_code, mac_text, ip_text,
                 rail.motor_on[0], rail.motor_on[1], rail.motor_on[2]);
        post_json(url, body);
    }
}

void rail_net_start(void)
{
    char ssid[33];
    char password[65];
    uint8_t mac[6];
    wifi_init_config_t wifi_init = WIFI_INIT_CONFIG_DEFAULT();
    wifi_config_t wifi = {0};

    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(mac_text, sizeof(mac_text), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    snprintf(device_code, sizeof(device_code), "RailCam-%02X%02X", mac[4], mac[5]);
    nvs_get("kiosk", kiosk_url, sizeof(kiosk_url));
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_wifi_init(&wifi_init));
    if (!nvs_get("ssid", ssid, sizeof(ssid))) {
        esp_netif_create_default_wifi_ap();
        memcpy(wifi.ap.ssid, device_code, strlen(device_code));
        wifi.ap.ssid_len = (uint8_t)strlen(device_code);
        wifi.ap.channel = 1;
        wifi.ap.max_connection = 2;
        wifi.ap.authmode = WIFI_AUTH_OPEN;
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi));
        ESP_ERROR_CHECK(esp_wifi_start());
        snprintf(ip_text, sizeof(ip_text), "192.168.4.1");
        ESP_LOGI(TAG, "khai bao %s", device_code);
        start_http();
        return;
    }
    nvs_get("pass", password, sizeof(password));

    sta_mode = true;
    esp_netif_create_default_wifi_sta();
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, on_wifi, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip, NULL));
    strncpy((char *)wifi.sta.ssid, ssid, sizeof(wifi.sta.ssid) - 1);
    strncpy((char *)wifi.sta.password, password, sizeof(wifi.sta.password) - 1);
    wifi.sta.threshold.authmode = WIFI_AUTH_OPEN;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_connect());
    xTaskCreate(telemetry_task, "tele", 8192, NULL, 4, NULL);
}
