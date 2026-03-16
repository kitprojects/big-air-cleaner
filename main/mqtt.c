#include "mqtt.h"
#include "fan_control.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "mqtt_client.h"
#include "nvs_flash.h"
#include "nvs.h"
#include <cJSON.h>
#include <string.h>
#include <stdio.h>

static const char *TAG = "mqtt";

#define NVS_NAMESPACE "mqtt"
#define DEVICE_NAME "big_air_cleaner"
#define DISCOVERY_INTERVAL_MS 60000

static esp_mqtt_client_handle_t client = NULL;
static bool connected = false;
static mqtt_speed_cmd_cb_t speed_cb = NULL;
static mqtt_mode_cmd_cb_t mode_cb = NULL;

static char device_id[32];
static char topic_state[64];
static char topic_cmd[64];
static char topic_avail[64];
static char topic_mode_state[64];
static char topic_mode_cmd[64];

static esp_timer_handle_t discovery_timer = NULL;

static void publish_ha_discovery(void)
{
    if (!connected) return;
    
    // Fan entity
    {
        char discovery_topic[128];
        snprintf(discovery_topic, sizeof(discovery_topic), 
                 "homeassistant/fan/%s/config", device_id);
        
        cJSON *root = cJSON_CreateObject();
        cJSON_AddStringToObject(root, "name", "Big Air Cleaner");
        cJSON_AddStringToObject(root, "unique_id", device_id);
        cJSON_AddStringToObject(root, "state_topic", topic_state);
        cJSON_AddStringToObject(root, "command_topic", topic_cmd);
        cJSON_AddStringToObject(root, "availability_topic", topic_avail);
        cJSON_AddStringToObject(root, "payload_available", "online");
        cJSON_AddStringToObject(root, "payload_not_available", "offline");
        cJSON_AddStringToObject(root, "percentage_state_topic", topic_state);
        cJSON_AddStringToObject(root, "percentage_command_topic", topic_cmd);
        cJSON_AddNumberToObject(root, "speed_range_min", 1);
        cJSON_AddNumberToObject(root, "speed_range_max", 100);
        
        cJSON *device = cJSON_CreateObject();
        cJSON_AddStringToObject(device, "name", "Big Air Cleaner");
        cJSON_AddStringToObject(device, "model", "ESP32-S2 Fan Controller");
        cJSON_AddStringToObject(device, "manufacturer", "DIY");
        cJSON *ids = cJSON_CreateArray();
        cJSON_AddItemToArray(ids, cJSON_CreateString(device_id));
        cJSON_AddItemToObject(device, "identifiers", ids);
        cJSON_AddItemToObject(root, "device", device);
        
        char *payload = cJSON_PrintUnformatted(root);
        esp_mqtt_client_publish(client, discovery_topic, payload, 0, 1, true);
        cJSON_Delete(root);
        free(payload);
    }
    
    // Mode switch entity (auto/manual)
    {
        char discovery_topic[128];
        snprintf(discovery_topic, sizeof(discovery_topic), 
                 "homeassistant/switch/%s_mode/config", device_id);
        
        cJSON *root = cJSON_CreateObject();
        cJSON_AddStringToObject(root, "name", "Big Air Cleaner Auto Mode");
        
        char unique_id[64];
        snprintf(unique_id, sizeof(unique_id), "%s_mode", device_id);
        cJSON_AddStringToObject(root, "unique_id", unique_id);
        
        cJSON_AddStringToObject(root, "state_topic", topic_mode_state);
        cJSON_AddStringToObject(root, "command_topic", topic_mode_cmd);
        cJSON_AddStringToObject(root, "availability_topic", topic_avail);
        cJSON_AddStringToObject(root, "payload_on", "auto");
        cJSON_AddStringToObject(root, "payload_off", "manual");
        cJSON_AddStringToObject(root, "state_on", "auto");
        cJSON_AddStringToObject(root, "state_off", "manual");
        cJSON_AddStringToObject(root, "icon", "mdi:auto-fix");
        
        cJSON *device = cJSON_CreateObject();
        cJSON_AddStringToObject(device, "name", "Big Air Cleaner");
        cJSON *ids = cJSON_CreateArray();
        cJSON_AddItemToArray(ids, cJSON_CreateString(device_id));
        cJSON_AddItemToObject(device, "identifiers", ids);
        cJSON_AddItemToObject(root, "device", device);
        
        char *payload = cJSON_PrintUnformatted(root);
        esp_mqtt_client_publish(client, discovery_topic, payload, 0, 1, true);
        cJSON_Delete(root);
        free(payload);
    }
    
    ESP_LOGI(TAG, "Published HA discovery");
}

static void discovery_timer_cb(void *arg)
{
    publish_ha_discovery();
}

static void mqtt_event_handler(void *handler_args, esp_event_base_t base, 
                                int32_t event_id, void *event_data)
{
    esp_mqtt_event_handle_t event = event_data;
    
    switch (event_id) {
        case MQTT_EVENT_CONNECTED:
            ESP_LOGI(TAG, "Connected to MQTT broker");
            connected = true;
            
            // Publish availability
            esp_mqtt_client_publish(client, topic_avail, "online", 0, 1, true);
            
            // Subscribe to command topics
            esp_mqtt_client_subscribe(client, topic_cmd, 1);
            esp_mqtt_client_subscribe(client, topic_mode_cmd, 1);
            ESP_LOGI(TAG, "Subscribed to commands");
            
            // Publish discovery immediately
            publish_ha_discovery();
            
            // Publish current state
            mqtt_publish_speed(fan_control_get_speed());
            mqtt_publish_mode(fan_control_get_mode());
            break;
            
        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGW(TAG, "Disconnected from MQTT broker");
            connected = false;
            break;
            
        case MQTT_EVENT_DATA: {
            char topic[128] = {0};
            int tlen = event->topic_len < 127 ? event->topic_len : 127;
            strncpy(topic, event->topic, tlen);
            
            char value[32] = {0};
            int vlen = event->data_len < 31 ? event->data_len : 31;
            strncpy(value, event->data, vlen);
            
            if (strcmp(topic, topic_cmd) == 0) {
                int speed = atoi(value);
                if (speed >= 0 && speed <= 100) {
                    ESP_LOGI(TAG, "Received speed command: %d%%", speed);
                    if (speed_cb) speed_cb((uint8_t)speed);
                }
            } else if (strcmp(topic, topic_mode_cmd) == 0) {
                if (strcmp(value, "auto") == 0) {
                    ESP_LOGI(TAG, "Received mode command: auto");
                    if (mode_cb) mode_cb(FAN_MODE_AUTO);
                } else if (strcmp(value, "manual") == 0) {
                    ESP_LOGI(TAG, "Received mode command: manual");
                    if (mode_cb) mode_cb(FAN_MODE_MANUAL);
                }
            }
            break;
        }
            
        case MQTT_EVENT_ERROR:
            ESP_LOGE(TAG, "MQTT error");
            break;
            
        default:
            break;
    }
}

void mqtt_init(void)
{
    // Generate device ID from MAC
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(device_id, sizeof(device_id), "%s_%02x%02x%02x",
             DEVICE_NAME, mac[3], mac[4], mac[5]);
    
    // Build topic names
    snprintf(topic_state, sizeof(topic_state), "%s/speed", device_id);
    snprintf(topic_cmd, sizeof(topic_cmd), "%s/speed/set", device_id);
    snprintf(topic_avail, sizeof(topic_avail), "%s/availability", device_id);
    snprintf(topic_mode_state, sizeof(topic_mode_state), "%s/mode", device_id);
    snprintf(topic_mode_cmd, sizeof(topic_mode_cmd), "%s/mode/set", device_id);
    
    ESP_LOGI(TAG, "Device ID: %s", device_id);
    
    // Create periodic discovery timer
    esp_timer_create_args_t timer_args = {
        .callback = discovery_timer_cb,
        .name = "discovery"
    };
    esp_timer_create(&timer_args, &discovery_timer);
    esp_timer_start_periodic(discovery_timer, DISCOVERY_INTERVAL_MS * 1000);
    
    // Read broker config from NVS
    nvs_handle_t nvs;
    char broker[128] = {0};
    char user[64] = {0};
    char pass[64] = {0};
    
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) == ESP_OK) {
        size_t len = sizeof(broker);
        nvs_get_str(nvs, "broker", broker, &len);
        len = sizeof(user);
        nvs_get_str(nvs, "user", user, &len);
        len = sizeof(pass);
        nvs_get_str(nvs, "pass", pass, &len);
        nvs_close(nvs);
    }
    
    if (strlen(broker) == 0) {
        ESP_LOGW(TAG, "No MQTT broker configured");
        return;
    }
    
    ESP_LOGI(TAG, "Connecting to broker: %s", broker);
    
    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri = broker,
        .credentials.username = strlen(user) > 0 ? user : NULL,
        .credentials.authentication.password = strlen(pass) > 0 ? pass : NULL,
        .session.last_will.topic = topic_avail,
        .session.last_will.msg = "offline",
        .session.last_will.qos = 1,
        .session.last_will.retain = true,
    };
    
    client = esp_mqtt_client_init(&mqtt_cfg);
    esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    esp_mqtt_client_start(client);
}

bool mqtt_is_connected(void)
{
    return connected;
}

void mqtt_publish_speed(uint8_t speed_pct)
{
    if (!connected) return;
    
    char payload[8];
    snprintf(payload, sizeof(payload), "%d", speed_pct);
    esp_mqtt_client_publish(client, topic_state, payload, 0, 1, true);
}

void mqtt_publish_mode(fan_mode_t mode)
{
    if (!connected) return;
    
    const char *payload = (mode == FAN_MODE_AUTO) ? "auto" : "manual";
    esp_mqtt_client_publish(client, topic_mode_state, payload, 0, 1, true);
}

void mqtt_set_speed_callback(mqtt_speed_cmd_cb_t cb)
{
    speed_cb = cb;
}

void mqtt_set_mode_callback(mqtt_mode_cmd_cb_t cb)
{
    mode_cb = cb;
}
