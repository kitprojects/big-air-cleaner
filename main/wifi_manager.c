#include "wifi_manager.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include <string.h>
#include <stdio.h>

static const char *TAG = "wifi_mgr";

#define NVS_NAMESPACE "wifi"
#define CONNECT_TIMEOUT_MS 15000
#define MAX_SCAN_RESULTS 20

static wifi_state_t s_state = WIFI_STATE_IDLE;
static EventGroupHandle_t s_wifi_events;
static char s_ip_str[16] = {0};

#define CONNECTED_BIT BIT0
#define FAIL_BIT BIT1

static void event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_START) {
            esp_wifi_connect();
            s_state = WIFI_STATE_CONNECTING;
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            s_state = WIFI_STATE_FAILED;
            xEventGroupSetBits(s_wifi_events, FAIL_BIT);
        } else if (id == WIFI_EVENT_AP_START) {
            s_state = WIFI_STATE_AP;
            ESP_LOGI(TAG, "AP started");
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
        snprintf(s_ip_str, sizeof(s_ip_str), IPSTR, IP2STR(&event->ip_info.ip));
        ESP_LOGI(TAG, "Got IP: %s", s_ip_str);
        s_state = WIFI_STATE_CONNECTED;
        xEventGroupSetBits(s_wifi_events, CONNECTED_BIT);
    }
}

void wifi_manager_init(void)
{
    s_wifi_events = xEventGroupCreate();
    
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    
    esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();
    
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &event_handler, NULL));
    
    if (wifi_manager_has_creds()) {
        // Try to connect
        nvs_handle_t handle;
        nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
        
        wifi_config_t wifi_config = {0};
        size_t len = sizeof(wifi_config.sta.ssid);
        nvs_get_str(handle, "ssid", (char*)wifi_config.sta.ssid, &len);
        len = sizeof(wifi_config.sta.password);
        nvs_get_str(handle, "pass", (char*)wifi_config.sta.password, &len);
        nvs_close(handle);
        
        ESP_LOGI(TAG, "Connecting to %s", wifi_config.sta.ssid);
        
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
        ESP_ERROR_CHECK(esp_wifi_start());
        
        // Wait for connection
        EventBits_t bits = xEventGroupWaitBits(s_wifi_events, 
            CONNECTED_BIT | FAIL_BIT, pdFALSE, pdFALSE, 
            pdMS_TO_TICKS(CONNECT_TIMEOUT_MS));
        
        if (!(bits & CONNECTED_BIT)) {
            ESP_LOGW(TAG, "Connection failed, starting AP");
            esp_wifi_stop();
            wifi_manager_start_ap();
        }
    } else {
        ESP_LOGI(TAG, "No credentials, starting AP");
        wifi_manager_start_ap();
    }
}

wifi_state_t wifi_manager_get_state(void)
{
    return s_state;
}

bool wifi_manager_has_creds(void)
{
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return false;
    }
    
    size_t len = 0;
    esp_err_t err = nvs_get_str(handle, "ssid", NULL, &len);
    nvs_close(handle);
    
    return (err == ESP_OK && len > 1);
}

bool wifi_manager_set_creds(const char *ssid, const char *password)
{
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
        return false;
    }
    
    nvs_set_str(handle, "ssid", ssid);
    nvs_set_str(handle, "pass", password ? password : "");
    nvs_commit(handle);
    nvs_close(handle);
    
    ESP_LOGI(TAG, "Credentials saved for %s", ssid);
    return true;
}

void wifi_manager_clear_creds(void)
{
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
        nvs_erase_all(handle);
        nvs_commit(handle);
        nvs_close(handle);
    }
    ESP_LOGI(TAG, "Credentials cleared");
}

void wifi_manager_start_ap(void)
{
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    
    wifi_config_t wifi_config = {
        .ap = {
            .ssid_len = 0,
            .channel = 1,
            .max_connection = 4,
            .authmode = WIFI_AUTH_OPEN,
        },
    };
    snprintf((char*)wifi_config.ap.ssid, sizeof(wifi_config.ap.ssid),
             "ESP-%02X%02X%02X", mac[3], mac[4], mac[5]);
    
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
    
    s_state = WIFI_STATE_AP;
    ESP_LOGI(TAG, "AP started: %s", wifi_config.ap.ssid);
}

char* wifi_manager_scan(void)
{
    wifi_scan_config_t scan_config = {
        .show_hidden = false,
    };
    
    esp_wifi_scan_start(&scan_config, true);
    
    uint16_t ap_count = 0;
    esp_wifi_scan_get_ap_num(&ap_count);
    
    if (ap_count > MAX_SCAN_RESULTS) ap_count = MAX_SCAN_RESULTS;
    
    wifi_ap_record_t *ap_list = malloc(ap_count * sizeof(wifi_ap_record_t));
    esp_wifi_scan_get_ap_records(&ap_count, ap_list);
    
    // Build JSON
    static char json[1024];
    char *p = json;
    p += sprintf(p, "[");
    
    for (int i = 0; i < ap_count; i++) {
        if (i > 0) p += sprintf(p, ",");
        p += sprintf(p, "{\"ssid\":\"%s\",\"rssi\":%d,\"auth\":%d}",
                     ap_list[i].ssid, ap_list[i].rssi, ap_list[i].authmode);
    }
    
    sprintf(p, "]");
    free(ap_list);
    
    return json;
}

const char* wifi_manager_get_ip(void)
{
    if (s_state == WIFI_STATE_CONNECTED && s_ip_str[0] != '\0') {
        return s_ip_str;
    }
    return NULL;
}
