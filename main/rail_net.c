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
#include "esp_timer.h"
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
#if __has_include("rail_wifi_defaults.h")
#include "rail_wifi_defaults.h"
#else
#include "rail_wifi_defaults.example.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define RAIL_FIRMWARE "2.0.0"
#define RAIL_HARDWARE "JC-ESP32P4-M3"

static const char *TAG = "rail_net";

// 2026-12-02 15:55 (+07): danh sách Wi-Fi ghi sẵn; dòng cuối NULL để kết thúc.
static const struct {
    const char *ssid;
    const char *pass;
    const char *kiosk;
} defaults[] = {
    RAIL_WIFI_DEFAULTS
    { NULL, NULL, NULL }
};
static char kiosk_url[80];
static char active_ssid[WIFI_SSID_SIZE];
static int lost_count;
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

// 2026-12-02 11:09 (+07): lưu tối đa 5 Wi-Fi (mỗi mạng có địa chỉ Kiosk riêng) thành một khối trong NVS.
static void load_stored(wifi_list_t *list)
{
    nvs_handle_t handle;
    size_t len = sizeof(*list);
    char ssid[WIFI_SSID_SIZE];
    char pass[WIFI_PASS_SIZE];
    char kiosk[WIFI_KIOSK_SIZE];

    memset(list, 0, sizeof(*list));
    if (nvs_open("rail", NVS_READONLY, &handle) == ESP_OK) {
        esp_err_t err = nvs_get_blob(handle, "nets", list, &len);
        nvs_close(handle);
        if (err == ESP_OK && len == sizeof(*list)) {
            wifi_list_fix(list);
            return;
        }
        memset(list, 0, sizeof(*list));
    }
    /* Bản cũ chỉ lưu một mạng bằng khóa ssid, pass, kiosk: đưa vào danh sách. */
    if (nvs_get("ssid", ssid, sizeof(ssid))) {
        nvs_get("pass", pass, sizeof(pass));
        nvs_get("kiosk", kiosk, sizeof(kiosk));
        wifi_list_add(list, ssid, pass, kiosk);
    }
}

// 2026-12-02 15:55 (+07): Wi-Fi ghi sẵn trong code (rail_wifi_defaults.h) luôn được thêm vào danh sách mỗi lần bật nguồn,
// nạp lại code là cập nhật mật khẩu/Kiosk. Mạng thêm bằng lệnh `wifi` vẫn giữ, tối đa 5 mạng.
void rail_wifi_load(wifi_list_t *list)
{
    load_stored(list);
    for (int i = 0; defaults[i].ssid != NULL; i++) {
        wifi_list_add(list, defaults[i].ssid, defaults[i].pass, defaults[i].kiosk);
    }
}

static bool store_wifi(const wifi_list_t *list, const char *preferred)
{
    nvs_handle_t handle;
    if (nvs_open("rail", NVS_READWRITE, &handle) != ESP_OK) {
        return false;
    }
    esp_err_t err = nvs_set_blob(handle, "nets", list, sizeof(*list));
    if (err == ESP_OK && preferred) {
        err = nvs_set_str(handle, "wifi_preferred", preferred);
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err == ESP_OK;
}

void rail_wifi_store(const wifi_list_t *list)
{
    store_wifi(list, NULL);
}

void rail_save_wifi(const char *ssid, const char *password)
{
    static wifi_list_t list;

    rail_wifi_load(&list);
    wifi_list_add(&list, ssid, password, "");
    store_wifi(&list, "");
}

bool rail_save_hotspot(const char *ssid, const char *password, const char *kiosk)
{
    static wifi_list_t list;
    rail_wifi_load(&list);
    wifi_list_add(&list, ssid, password, kiosk);
    return store_wifi(&list, ssid);
}

/* Địa chỉ Kiosk gắn với mạng đang dùng; chưa vào mạng nào thì lưu làm địa chỉ chung. */
void rail_save_kiosk(const char *url)
{
    static wifi_list_t list;
    int found;

    snprintf(kiosk_url, sizeof(kiosk_url), "%s", url);
    nvs_put("kiosk", kiosk_url);
    if (active_ssid[0] == 0) {
        return;
    }
    rail_wifi_load(&list);
    found = wifi_list_find(&list, active_ssid);
    if (found >= 0) {
        snprintf(list.net[found].kiosk, sizeof(list.net[found].kiosk), "%s", url);
        rail_wifi_store(&list);
    }
}

void rail_net_describe(char *out, size_t out_len)
{
    static const char hex[] = "0123456789abcdef";
    char ssid_hex[WIFI_SSID_SIZE * 2] = {0};
    for (size_t i = 0; i < sizeof(active_ssid) - 1 && active_ssid[i]; i++) {
        unsigned char byte = (unsigned char)active_ssid[i];
        ssid_hex[i * 2] = hex[byte >> 4];
        ssid_hex[i * 2 + 1] = hex[byte & 15];
    }
    snprintf(out, out_len, "%s ip %s kiosk %s\nssid_hex %s", device_code,
             ip_text[0] ? ip_text : "chua co", kiosk_url[0] ? kiosk_url : "chua dat",
             ssid_hex[0] ? ssid_hex : "-");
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
    if (strcmp(cmd, "limits") == 0) {
        rail_status_t current;
        if (!number(body, "on", &value) || (value != 0 && value != 1)) {
            return "bad_request";
        }
        rail_motion_status(&current);
        if (current.moving) {
            return "busy";
        }
        return rail_hw_set_limits_enabled(value == 1) ? NULL : "limit_switch_or_pin_conflict";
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
    char body[800];
    rail_status_t rail;

    rail_motion_status(&rail);
    snprintf(body, sizeof(body),
             "{\"deviceCode\":\"%s\",\"ip\":\"%s\",\"m1\":%d,\"m2\":%d,\"m3\":%d,"
             "\"rail\":{\"state\":\"%s\",\"homed\":%s,\"x\":%.2f,\"z\":%.2f,"
             "\"lastId\":\"%s\",\"result\":\"%s\",\"error\":\"%s\","
             "\"camera\":%s,\"lamp\":%s,\"manual\":%s,\"corners\":\"%s\","
             "\"limitsEnabled\":%s,\"limitOpen\":%u,\"calibrationPhase\":%d,"
             "\"maxX\":%.2f,\"maxZ\":%.2f}}",
             device_code, ip_text,
             rail.motor_on[0], rail.motor_on[1], rail.motor_on[2],
             rail.moving ? "moving" : "idle", rail.homed ? "true" : "false", rail.x, rail.z,
             rail.last_id, rail.result, rail.error,
             rail_camera_ready() ? "true" : "false", rail_lamp_is_on() ? "true" : "false",
             rail.manual ? "true" : "false", rail.corners,
             rail.limits_enabled ? "true" : "false", rail.limit_open,
             rail.calibration_phase, rail.max_x, rail.max_z);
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
        rail_status_t rail;
        rail_motion_status(&rail);
        if (rail.moving) {
            rail_motion_stop("wifi");
            rail_motion_forget_zero();
            rail_motion_set_corners(RAIL_NO_CORNERS);
        }
    }
    ip_text[0] = 0;
    // 2026-12-02 11:09 (+07): mất mạng quá lâu thì khởi động lại để thử mạng khác đã lưu, rồi mở trang cấu hình.
    if (++lost_count >= 25) {
        esp_restart();
    }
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
    lost_count = 0;
    ESP_LOGI(TAG, "ip %s", ip_text);
    start_http();
}

static bool post_json(const char *url, const char *body)
{
    esp_http_client_config_t config = { .url = url, .timeout_ms = 3000 };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        return false;
    }
    esp_http_client_set_method(client, HTTP_METHOD_POST);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_post_field(client, body, strlen(body));
    esp_err_t sent = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    return sent == ESP_OK && status >= 200 && status < 300;
}

static void telemetry_task(void *arg)
{
    char url[112];
    char body[480];
    int64_t next_heartbeat = 0, next_register = 0, next_retry = 0;
    int last_open = -1, last_enabled = -1;
    (void)arg;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(50));
        if (ip_text[0] == 0 || kiosk_url[0] == 0) {
            last_open = -1;
            continue;
        }
        int64_t now = esp_timer_get_time();
        if (now >= next_register) {
            next_register = now + 15000000;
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
        if (now < next_retry || (now < next_heartbeat && last_open == (int)rail.limit_open
            && last_enabled == (int)rail.limits_enabled)) continue;
        snprintf(url, sizeof(url), "%s/api/telemetry", kiosk_url);
        snprintf(body, sizeof(body),
                 "{\"deviceCode\":\"%s\",\"mac\":\"%s\",\"ipAddress\":\"%s\","
                 "\"limitsEnabled\":%s,\"limitOpen\":%u,"
                 "\"readings\":["
                 "{\"pin\":1,\"sensor\":\"m1\",\"val\":%d,\"unit\":\"run\"},"
                 "{\"pin\":2,\"sensor\":\"m2\",\"val\":%d,\"unit\":\"run\"},"
                 "{\"pin\":3,\"sensor\":\"m3\",\"val\":%d,\"unit\":\"run\"}]}",
                 device_code, mac_text, ip_text, rail.limits_enabled ? "true" : "false", rail.limit_open,
                 rail.motor_on[0], rail.motor_on[1], rail.motor_on[2]);
        if (post_json(url, body)) {
            last_open = rail.limit_open;
            last_enabled = rail.limits_enabled;
            next_heartbeat = now + 5000000;
        } else {
            next_retry = esp_timer_get_time() + 1000000;
        }
    }
}

// 2026-12-02 15:50 (+07): quét Wi-Fi xung quanh (chuyển từ rail_portal.c khi bỏ trang cấu hình). Mạng cùng tên lấy sóng mạnh nhất, xếp mạnh trước.
static int rail_wifi_scan(char (*ssid)[WIFI_SSID_SIZE], int8_t *rssi, bool *secure, int max)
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

// 2026-12-02 11:09 (+07): thử các mạng đã lưu đang có sóng, mạnh nhất trước; mỗi mạng chờ tối đa 10 giây.
static bool connect_known(const wifi_list_t *list)
{
    static char seen_ssid[20][WIFI_SSID_SIZE];
    int8_t rssi[20];
    bool secure[20];
    int order[WIFI_MAX];
    int seen = rail_wifi_scan(seen_ssid, rssi, secure, 20);
    char preferred[WIFI_SSID_SIZE];
    nvs_get("wifi_preferred", preferred, sizeof(preferred));
    int count = wifi_list_order(list, (const char (*)[WIFI_SSID_SIZE])seen_ssid, rssi, seen, preferred, order);

    for (int k = 0; k < count; k++) {
        const wifi_net_t *net = &list->net[order[k]];
        wifi_config_t wifi = {0};

        memcpy(wifi.sta.ssid, net->ssid, strlen(net->ssid));
        strncpy((char *)wifi.sta.password, net->pass, sizeof(wifi.sta.password) - 1);
        wifi.sta.threshold.authmode = WIFI_AUTH_OPEN;
        esp_wifi_disconnect();
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi));
        ESP_ERROR_CHECK(esp_wifi_connect());
        for (int wait = 0; wait < 100 && ip_text[0] == 0; wait++) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (ip_text[0] != 0) {
            snprintf(active_ssid, sizeof(active_ssid), "%s", net->ssid);
            if (net->kiosk[0] != 0) {
                snprintf(kiosk_url, sizeof(kiosk_url), "%s", net->kiosk);
            }
            ESP_LOGI(TAG, "da vao wifi %s", net->ssid);
            return true;
        }
    }
    return false;
}

// 2026-12-02 15:50 (+07): chưa vào được mạng đã lưu thì cứ 30 giây quét và thử lại; vào được thì chạy như bình thường.
static void retry_task(void *arg)
{
    static wifi_list_t list;
    (void)arg;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(30000));
        rail_wifi_load(&list);
        if (list.count > 0 && connect_known(&list)) {
            sta_mode = true;
            xTaskCreate(telemetry_task, "tele", 8192, NULL, 4, NULL);
            vTaskDelete(NULL);
        }
    }
}

void rail_net_start(void)
{
    static wifi_list_t list;
    uint8_t mac[6];
    wifi_init_config_t wifi_init = WIFI_INIT_CONFIG_DEFAULT();

    // 2026-12-02 15:55 (+07): lấy từ máy bạn đã sửa trên mạch: ESP32-P4 dùng Wi-Fi qua C6 nên đọc MAC gốc (ESP_MAC_BASE) mới ổn định.
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_BASE));
    snprintf(mac_text, sizeof(mac_text), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    snprintf(device_code, sizeof(device_code), "RailCam-%02X%02X", mac[4], mac[5]);
    nvs_get("kiosk", kiosk_url, sizeof(kiosk_url));
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_wifi_init(&wifi_init));
    esp_netif_create_default_wifi_sta();
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, on_wifi, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());

    rail_wifi_load(&list);
    if (list.count > 0 && connect_known(&list)) {
        sta_mode = true;
        xTaskCreate(telemetry_task, "tele", 8192, NULL, 4, NULL);
        return;
    }
    // 2026-12-02 15:50 (+07): bỏ trang cấu hình qua Wi-Fi. Thêm mạng bằng lệnh `wifi TEN|MATKHAU` qua cáp (tối đa 5).
    esp_wifi_disconnect();
    ip_text[0] = 0;
    if (list.count == 0) {
        ESP_LOGW(TAG, "chua luu wifi nao, go: wifi TEN|MATKHAU");
        return;
    }
    ESP_LOGW(TAG, "chua vao duoc mang nao, thu lai moi 30 giay");
    xTaskCreate(retry_task, "wifi_retry", 6144, NULL, 3, NULL);
}
