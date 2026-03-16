#include "web_server.h"
#include "wifi_manager.h"
#include "auth.h"
#include "ota.h"
#include "fan_control.h"
#include "mqtt.h"
#include "adc_scan.h"
#include "esp_http_server.h"
#include "esp_https_server.h"
#include "esp_log.h"
#include "esp_tls.h"
#include "nvs_flash.h"
#include "nvs.h"
#include <cJSON.h>
#include <string.h>

static const char *TAG = "web";

// Embedded files
extern const uint8_t server_crt_start[] asm("_binary_server_crt_start");
extern const uint8_t server_crt_end[] asm("_binary_server_crt_end");
extern const uint8_t server_key_start[] asm("_binary_server_key_start");
extern const uint8_t server_key_end[] asm("_binary_server_key_end");
extern const uint8_t provision_html_start[] asm("_binary_provision_html_start");
extern const uint8_t provision_html_end[] asm("_binary_provision_html_end");
extern const uint8_t dashboard_html_start[] asm("_binary_dashboard_html_start");
extern const uint8_t dashboard_html_end[] asm("_binary_dashboard_html_end");

static httpd_handle_t s_server = NULL;
static httpd_handle_t s_http_server = NULL;

// Check basic auth header
static bool check_auth(httpd_req_t *req)
{
    // Skip auth in AP mode (provisioning)
    if (wifi_manager_get_state() == WIFI_STATE_AP) {
        return true;
    }
    
    char auth_header[128] = {0};
    if (httpd_req_get_hdr_value_str(req, "Authorization", auth_header, sizeof(auth_header)) != ESP_OK) {
        return false;
    }
    
    // Parse "Basic base64(user:pass)"
    if (strncmp(auth_header, "Basic ", 6) != 0) {
        return false;
    }
    
    // Decode base64
    char decoded[64] = {0};
    size_t decoded_len = 0;
    
    extern int mbedtls_base64_decode(unsigned char *, size_t, size_t *, const unsigned char *, size_t);
    mbedtls_base64_decode((unsigned char*)decoded, sizeof(decoded), &decoded_len,
                          (const unsigned char*)(auth_header + 6), strlen(auth_header + 6));
    
    // Find colon separator
    char *colon = strchr(decoded, ':');
    if (!colon) return false;
    
    char *password = colon + 1;
    return auth_verify(password);
}

static esp_err_t send_auth_required(httpd_req_t *req)
{
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"Device\"");
    httpd_resp_send(req, "Unauthorized", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

// GET / - serve appropriate page
static esp_err_t root_handler(httpd_req_t *req)
{
    if (wifi_manager_get_state() == WIFI_STATE_AP) {
        httpd_resp_set_type(req, "text/html");
        httpd_resp_send(req, (const char*)provision_html_start,
                        provision_html_end - provision_html_start);
    } else {
        if (!check_auth(req)) {
            return send_auth_required(req);
        }
        httpd_resp_set_type(req, "text/html");
        httpd_resp_send(req, (const char*)dashboard_html_start,
                        dashboard_html_end - dashboard_html_start);
    }
    return ESP_OK;
}

// GET /api/scan - scan WiFi networks
static esp_err_t scan_handler(httpd_req_t *req)
{
    char *json = wifi_manager_scan();
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

// POST /api/provision - save WiFi creds
static esp_err_t provision_handler(httpd_req_t *req)
{
    char buf[256] = {0};
    int ret = httpd_req_recv(req, buf, sizeof(buf) - 1);
    if (ret <= 0) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    
    cJSON *json = cJSON_Parse(buf);
    if (!json) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }
    
    cJSON *ssid = cJSON_GetObjectItem(json, "ssid");
    cJSON *pass = cJSON_GetObjectItem(json, "password");
    
    if (!ssid || !cJSON_IsString(ssid)) {
        cJSON_Delete(json);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing ssid");
        return ESP_FAIL;
    }
    
    wifi_manager_set_creds(ssid->valuestring, 
                           pass && cJSON_IsString(pass) ? pass->valuestring : "");
    
    const char *device_pass = auth_generate_password();
    
    char resp[128];
    snprintf(resp, sizeof(resp), "{\"ok\":true,\"password\":\"%s\"}", device_pass);
    
    cJSON_Delete(json);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, resp, HTTPD_RESP_USE_STRLEN);
    
    ESP_LOGI(TAG, "Credentials saved, rebooting in 3s...");
    vTaskDelay(pdMS_TO_TICKS(3000));
    esp_restart();
    
    return ESP_OK;
}

// POST /api/password - change password
static esp_err_t password_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_auth_required(req);
    }
    
    char buf[128] = {0};
    int ret = httpd_req_recv(req, buf, sizeof(buf) - 1);
    if (ret <= 0) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    
    cJSON *json = cJSON_Parse(buf);
    if (!json) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }
    
    cJSON *new_pass = cJSON_GetObjectItem(json, "password");
    
    if (!new_pass || !cJSON_IsString(new_pass)) {
        cJSON_Delete(json);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing password");
        return ESP_FAIL;
    }
    
    bool ok = auth_set_password(new_pass->valuestring);
    cJSON_Delete(json);
    
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, ok ? "{\"ok\":true}" : "{\"ok\":false}", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

// GET /api/status - device status
static esp_err_t status_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_auth_required(req);
    }
    
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "ip", wifi_manager_get_ip() ? wifi_manager_get_ip() : "");
    cJSON_AddNumberToObject(root, "state", wifi_manager_get_state());
    cJSON_AddNumberToObject(root, "heap", esp_get_free_heap_size());
    cJSON_AddNumberToObject(root, "fan_speed", fan_control_get_speed());
    cJSON_AddBoolToObject(root, "local_mode", fan_control_is_local_mode());
    cJSON_AddBoolToObject(root, "mqtt_connected", mqtt_is_connected());
    cJSON_AddBoolToObject(root, "calibrating", fan_control_is_calibrating());
    cJSON_AddNumberToObject(root, "raw_mv", fan_control_get_raw_mv());
    
    char *json = cJSON_PrintUnformatted(root);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    
    free(json);
    cJSON_Delete(root);
    return ESP_OK;
}

// GET /api/adc_scan - read all ADC1 channels for debugging
static esp_err_t adc_scan_handler(httpd_req_t *req)
{
    char buf[256];
    adc_scan_get_json(buf, sizeof(buf));
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

// POST /api/fan/speed - set fan speed
static esp_err_t fan_speed_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_auth_required(req);
    }
    
    char buf[64] = {0};
    int ret = httpd_req_recv(req, buf, sizeof(buf) - 1);
    if (ret <= 0) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    
    cJSON *json = cJSON_Parse(buf);
    if (!json) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }
    
    cJSON *speed = cJSON_GetObjectItem(json, "speed");
    if (!speed || !cJSON_IsNumber(speed)) {
        cJSON_Delete(json);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing speed");
        return ESP_FAIL;
    }
    
    int speed_val = (int)speed->valuedouble;
    if (speed_val < 0) speed_val = 0;
    if (speed_val > 100) speed_val = 100;
    
    // Dashboard overrides local mode
    fan_control_clear_local_mode();
    fan_control_set_speed((uint8_t)speed_val, "web");
    mqtt_publish_speed(fan_control_get_speed());
    
    cJSON_Delete(json);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, "{\"ok\":true}", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

// GET /api/mqtt - get MQTT config
static esp_err_t mqtt_get_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_auth_required(req);
    }
    
    nvs_handle_t nvs;
    char broker[128] = {0};
    char user[64] = {0};
    
    if (nvs_open("mqtt", NVS_READONLY, &nvs) == ESP_OK) {
        size_t len = sizeof(broker);
        nvs_get_str(nvs, "broker", broker, &len);
        len = sizeof(user);
        nvs_get_str(nvs, "user", user, &len);
        nvs_close(nvs);
    }
    
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "broker", broker);
    cJSON_AddStringToObject(root, "user", user);
    
    char *json = cJSON_PrintUnformatted(root);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    
    free(json);
    cJSON_Delete(root);
    return ESP_OK;
}

// POST /api/mqtt - set MQTT config
static esp_err_t mqtt_post_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_auth_required(req);
    }
    
    char buf[256] = {0};
    int ret = httpd_req_recv(req, buf, sizeof(buf) - 1);
    if (ret <= 0) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    
    cJSON *json = cJSON_Parse(buf);
    if (!json) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }
    
    cJSON *broker = cJSON_GetObjectItem(json, "broker");
    cJSON *user = cJSON_GetObjectItem(json, "user");
    cJSON *pass = cJSON_GetObjectItem(json, "pass");
    
    nvs_handle_t nvs;
    if (nvs_open("mqtt", NVS_READWRITE, &nvs) == ESP_OK) {
        if (broker && cJSON_IsString(broker)) {
            nvs_set_str(nvs, "broker", broker->valuestring);
        }
        if (user && cJSON_IsString(user)) {
            nvs_set_str(nvs, "user", user->valuestring);
        }
        if (pass && cJSON_IsString(pass)) {
            nvs_set_str(nvs, "pass", pass->valuestring);
        }
        nvs_commit(nvs);
        nvs_close(nvs);
    }
    
    cJSON_Delete(json);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, "{\"ok\":true}", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

// POST /api/calibration/start - start calibration
static esp_err_t calibration_start_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_auth_required(req);
    }
    
    fan_control_calibration_start();
    
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, "{\"ok\":true}", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

// POST /api/calibration/stop - stop calibration
static esp_err_t calibration_stop_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_auth_required(req);
    }
    
    fan_control_calibration_stop();
    
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, "{\"ok\":true}", HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

// GET /api/calibration - get calibration status and bins
static esp_err_t calibration_get_handler(httpd_req_t *req)
{
    if (!check_auth(req)) {
        return send_auth_required(req);
    }
    
    int bins[12];
    int count = fan_control_get_calibration_bins(bins, 12);
    
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "calibrating", fan_control_is_calibrating());
    cJSON_AddNumberToObject(root, "bin_count", count);
    
    cJSON *bins_arr = cJSON_CreateArray();
    for (int i = 0; i < count; i++) {
        cJSON_AddItemToArray(bins_arr, cJSON_CreateNumber(bins[i]));
    }
    cJSON_AddItemToObject(root, "bins", bins_arr);
    
    char *json = cJSON_PrintUnformatted(root);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    
    free(json);
    cJSON_Delete(root);
    return ESP_OK;
}

// HTTP to HTTPS redirect handler
static esp_err_t http_redirect_handler(httpd_req_t *req)
{
    const char *host = NULL;
    char host_header[64] = {0};
    
    if (httpd_req_get_hdr_value_str(req, "Host", host_header, sizeof(host_header)) == ESP_OK) {
        char *colon = strchr(host_header, ':');
        if (colon) *colon = '\0';
        host = host_header;
    }
    
    char redirect_url[640];
    if (host) {
        snprintf(redirect_url, sizeof(redirect_url), "https://%s%s", host, req->uri);
    } else {
        snprintf(redirect_url, sizeof(redirect_url), "https://192.168.4.1%s", req->uri);
    }
    
    httpd_resp_set_status(req, "301 Moved Permanently");
    httpd_resp_set_hdr(req, "Location", redirect_url);
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

static void start_http_redirect_server(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.uri_match_fn = httpd_uri_match_wildcard;
    
    ESP_LOGI(TAG, "Starting HTTP redirect server on port 80");
    
    if (httpd_start(&s_http_server, &config) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start HTTP redirect server");
        return;
    }
    
    httpd_uri_t redirect = { 
        .uri = "/*", 
        .method = HTTP_GET, 
        .handler = http_redirect_handler 
    };
    httpd_register_uri_handler(s_http_server, &redirect);
    
    ESP_LOGI(TAG, "HTTP redirect server started");
}

void web_server_start(void)
{
    httpd_ssl_config_t config = HTTPD_SSL_CONFIG_DEFAULT();
    config.servercert = server_crt_start;
    config.servercert_len = server_crt_end - server_crt_start;
    config.prvtkey_pem = server_key_start;
    config.prvtkey_len = server_key_end - server_key_start;
    config.httpd.max_uri_handlers = 16;
    
    ESP_LOGI(TAG, "Starting HTTPS server");
    
    if (httpd_ssl_start(&s_server, &config) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start HTTPS server");
        return;
    }
    
    // Core routes
    httpd_uri_t root = { .uri = "/", .method = HTTP_GET, .handler = root_handler };
    httpd_uri_t scan = { .uri = "/api/scan", .method = HTTP_GET, .handler = scan_handler };
    httpd_uri_t provision = { .uri = "/api/provision", .method = HTTP_POST, .handler = provision_handler };
    httpd_uri_t password = { .uri = "/api/password", .method = HTTP_POST, .handler = password_handler };
    httpd_uri_t status = { .uri = "/api/status", .method = HTTP_GET, .handler = status_handler };
    httpd_uri_t adc_scan = { .uri = "/api/adc_scan", .method = HTTP_GET, .handler = adc_scan_handler };
    
    httpd_register_uri_handler(s_server, &root);
    httpd_register_uri_handler(s_server, &scan);
    httpd_register_uri_handler(s_server, &provision);
    httpd_register_uri_handler(s_server, &password);
    httpd_register_uri_handler(s_server, &status);
    httpd_register_uri_handler(s_server, &adc_scan);
    
    // Fan control
    httpd_uri_t fan_speed = { .uri = "/api/fan/speed", .method = HTTP_POST, .handler = fan_speed_handler };
    httpd_register_uri_handler(s_server, &fan_speed);
    
    // MQTT config
    httpd_uri_t mqtt_get = { .uri = "/api/mqtt", .method = HTTP_GET, .handler = mqtt_get_handler };
    httpd_uri_t mqtt_post = { .uri = "/api/mqtt", .method = HTTP_POST, .handler = mqtt_post_handler };
    httpd_register_uri_handler(s_server, &mqtt_get);
    httpd_register_uri_handler(s_server, &mqtt_post);
    
    // Calibration
    httpd_uri_t cal_get = { .uri = "/api/calibration", .method = HTTP_GET, .handler = calibration_get_handler };
    httpd_uri_t cal_start = { .uri = "/api/calibration/start", .method = HTTP_POST, .handler = calibration_start_handler };
    httpd_uri_t cal_stop = { .uri = "/api/calibration/stop", .method = HTTP_POST, .handler = calibration_stop_handler };
    httpd_register_uri_handler(s_server, &cal_get);
    httpd_register_uri_handler(s_server, &cal_start);
    httpd_register_uri_handler(s_server, &cal_stop);
    
    // OTA handlers
    ota_register_handlers(s_server);
    
    ESP_LOGI(TAG, "HTTPS server started");
    
    // Start HTTP redirect server
    start_http_redirect_server();
}

void web_server_stop(void)
{
    if (s_http_server) {
        httpd_stop(s_http_server);
        s_http_server = NULL;
    }
    if (s_server) {
        httpd_ssl_stop(s_server);
        s_server = NULL;
    }
}
