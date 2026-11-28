#include <stdio.h>
#include <string.h>
#include "esp_mac.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "rail_net.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "rail_net";
static char kiosk_url[80];
static char ip_text[16];
static char device_code[24];
static char mac_text[18];
static bool http_started;
static int cap_seen;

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

static bool json_quoted(const char *body, const char *key, char *out, size_t out_len)
{
    char pattern[24];
    const char *found;
    const char *end;
    size_t len;

    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    found = strstr(body, pattern);
    if (found == NULL) {
        return false;
    }
    found = strchr(found + strlen(pattern), '"');
    if (found == NULL) {
        return false;
    }
    found++;
    end = strchr(found, '"');
    if (end == NULL) {
        return false;
    }
    len = (size_t)(end - found);
    if (len >= out_len) {
        len = out_len - 1;
    }
    memcpy(out, found, len);
    out[len] = 0;
    return true;
}

static int json_channel(const char *body)
{
    char text[8];
    const char *found;
    if (json_quoted(body, "channel", text, sizeof(text))) {
        return atoi(text);
    }
    found = strstr(body, "\"channel\"");
    if (found == NULL) {
        return 0;
    }
    found = strchr(found, ':');
    return found == NULL ? 0 : atoi(found + 1);
}

static esp_err_t command_post(httpd_req_t *req)
{
    char body[160];
    char cmd[8];
    char hz_text[8];
    int hz = 0;
    int channel;
    int received;

    if (req->content_len <= 0 || req->content_len >= (int)sizeof(body)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "body");
        return ESP_FAIL;
    }
    received = httpd_req_recv(req, body, req->content_len);
    if (received <= 0) {
        return ESP_FAIL;
    }
    body[received] = 0;
    if (!json_quoted(body, "command", cmd, sizeof(cmd))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "command");
        return ESP_FAIL;
    }
    channel = json_channel(body);
    if (json_quoted(body, "hz", hz_text, sizeof(hz_text))) {
        hz = atoi(hz_text);
    }
    httpd_resp_set_type(req, "application/json");
    if (strcmp(cmd, "cap") == 0) {
        cap_seen = 1;
        return httpd_resp_sendstr(req, "{\"success\":true}");
    }
    if (!motor_exec(channel, cmd, hz)) {
        return httpd_resp_sendstr(req, "{\"success\":false}");
    }
    return httpd_resp_sendstr(req, "{\"success\":true}");
}

static esp_err_t status_get(httpd_req_t *req)
{
    char body[160];
    snprintf(body, sizeof(body),
             "{\"deviceCode\":\"%s\",\"ip\":\"%s\",\"m1\":%d,\"m2\":%d,\"m3\":%d,\"cap\":%d}",
             device_code, ip_text,
             motor_running(1), motor_running(2), motor_running(3), cap_seen);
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
    if (http_started || httpd_start(&server, &config) != ESP_OK) {
        return;
    }
    httpd_register_uri_handler(server, &command);
    httpd_register_uri_handler(server, &status);
    http_started = true;
    ESP_LOGI(TAG, "http 80");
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

static void telemetry_task(void *arg)
{
    char url[96];
    char body[240];
    (void)arg;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        if (ip_text[0] == 0 || kiosk_url[0] == 0) {
            continue;
        }
        snprintf(url, sizeof(url), "%s/api/telemetry", kiosk_url);
        snprintf(body, sizeof(body),
                 "{\"deviceCode\":\"%s\",\"mac\":\"%s\",\"ipAddress\":\"%s\","
                 "\"readings\":[{\"pin\":1,\"val\":%d,\"unit\":\"run\"},"
                 "{\"pin\":2,\"val\":%d,\"unit\":\"run\"},"
                 "{\"pin\":3,\"val\":%d,\"unit\":\"run\"}]}",
                 device_code, mac_text, ip_text,
                 motor_running(1), motor_running(2), motor_running(3));
        esp_http_client_config_t config = { .url = url, .timeout_ms = 3000 };
        esp_http_client_handle_t client = esp_http_client_init(&config);
        if (client == NULL) {
            continue;
        }
        esp_http_client_set_method(client, HTTP_METHOD_POST);
        esp_http_client_set_header(client, "Content-Type", "application/json");
        esp_http_client_set_post_field(client, body, strlen(body));
        esp_http_client_perform(client);
        esp_http_client_cleanup(client);
    }
}

void rail_net_start(void)
{
    char ssid[33];
    char password[65];
    uint8_t mac[6];
    wifi_init_config_t wifi_init = WIFI_INIT_CONFIG_DEFAULT();
    wifi_config_t wifi = {0};
    esp_err_t nvs_err = nvs_flash_init();

    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_err);
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(mac_text, sizeof(mac_text), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    snprintf(device_code, sizeof(device_code), "RailCam-%02X%02X", mac[4], mac[5]);
    nvs_get("kiosk", kiosk_url, sizeof(kiosk_url));
    if (!nvs_get("ssid", ssid, sizeof(ssid))) {
        ESP_LOGI(TAG, "chua co wifi. Gui: wifi ten|matkhau");
        return;
    }
    nvs_get("pass", password, sizeof(password));

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    ESP_ERROR_CHECK(esp_wifi_init(&wifi_init));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip, NULL));
    strncpy((char *)wifi.sta.ssid, ssid, sizeof(wifi.sta.ssid) - 1);
    strncpy((char *)wifi.sta.password, password, sizeof(wifi.sta.password) - 1);
    wifi.sta.threshold.authmode = WIFI_AUTH_OPEN;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_connect());
    xTaskCreate(telemetry_task, "tele", 4096, NULL, 4, NULL);
}
