#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "fan_control.h"

// Initialize MQTT client (reads broker config from NVS)
void mqtt_init(void);

// Check if MQTT is connected
bool mqtt_is_connected(void);

// Publish fan speed state
void mqtt_publish_speed(uint8_t speed_pct);

// Publish mode state
void mqtt_publish_mode(fan_mode_t mode);

// Speed command callback
typedef void (*mqtt_speed_cmd_cb_t)(uint8_t speed_pct);
void mqtt_set_speed_callback(mqtt_speed_cmd_cb_t cb);

// Mode command callback
typedef void (*mqtt_mode_cmd_cb_t)(fan_mode_t mode);
void mqtt_set_mode_callback(mqtt_mode_cmd_cb_t cb);
