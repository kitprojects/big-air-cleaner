#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_ota_ops.h"
#include "mdns.h"

#include "nvs_config.h"
#include "wifi_manager.h"
#include "web_server.h"
#include "auth.h"
#include "button.h"
#include "ota.h"
#include "fan_control.h"
#include "mqtt.h"
#include "adc_scan.h"

// Set to 1 to enable ADC scan mode (prints all ADC1 channel values)
#define ADC_SCAN_MODE 0

static const char *TAG = "main";

// GPIO assignments for S2 Mini
#define BUTTON_GPIO     0   // Boot button
#define FAN_PWM_GPIO    8   // PWM output to fan
#define FAN_ADC_GPIO    4   // ADC input - confirmed via scan

static void factory_reset(void)
{
    ESP_LOGW(TAG, "Factory reset triggered!");
    
    wifi_manager_clear_creds();
    auth_clear();
    
    ESP_LOGI(TAG, "Rebooting...");
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

static void start_mdns(void)
{
    mdns_init();
    mdns_hostname_set("bigaircleaner");
    mdns_instance_name_set("Big Air Cleaner");
    mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    ESP_LOGI(TAG, "mDNS started: bigaircleaner.local");
}

// Called when MQTT receives speed command
static void on_mqtt_speed_cmd(uint8_t speed_pct)
{
    fan_control_set_speed(speed_pct, "mqtt");
    mqtt_publish_speed(fan_control_get_speed());
}

static void on_mqtt_mode_cmd(fan_mode_t mode)
{
    fan_control_set_mode(mode);
    mqtt_publish_mode(fan_control_get_mode());
}

// Called when local control (physical buttons) changes speed
static void on_local_speed_change(uint8_t speed_pct)
{
    mqtt_publish_speed(speed_pct);
}

void app_main(void)
{
    ESP_LOGI(TAG, "Big Air Cleaner starting...");
    
    // Initialize NVS
    nvs_config_init();
    
    // Initialize auth
    auth_init();
    
    // Initialize button (10s hold = factory reset)
    button_init(BUTTON_GPIO, factory_reset);
    
#if ADC_SCAN_MODE
    // Scan all ADC channels - access via /api/adc_scan
    ESP_LOGI(TAG, "ADC SCAN MODE - use /api/adc_scan endpoint");
    adc_scan_init();
#else
    // Initialize fan control
    fan_control_init(FAN_PWM_GPIO, FAN_ADC_GPIO);
    fan_control_set_local_callback(on_local_speed_change);
    fan_control_set_reset_callback(factory_reset);
#endif
    
    // Initialize WiFi
    wifi_manager_init();
    
    // If connected, start network services
    if (wifi_manager_get_state() == WIFI_STATE_CONNECTED) {
        start_mdns();
        
        // Initialize MQTT
        mqtt_init();
        mqtt_set_speed_callback(on_mqtt_speed_cmd);
        mqtt_set_mode_callback(on_mqtt_mode_cmd);
    }
    
    // Start web server (works in both AP and STA mode)
    web_server_start();
    
    ESP_LOGI(TAG, "Initialization complete");
    ESP_LOGI(TAG, "Mode: %s", wifi_manager_get_state() == WIFI_STATE_AP ? "AP (provisioning)" : "Station");
    
    // Mark OTA as valid - if we got here, firmware is good
    // If this isn't called, bootloader will rollback on next reboot
    esp_ota_mark_app_valid_cancel_rollback();
    
    // Main loop - publish state periodically
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(10000));
        
        // Publish current speed to MQTT
        if (mqtt_is_connected()) {
            mqtt_publish_speed(fan_control_get_speed());
        }
        
        ESP_LOGI(TAG, "Heap: %lu bytes, Fan: %d%%", 
                 esp_get_free_heap_size(), fan_control_get_speed());
    }
}
