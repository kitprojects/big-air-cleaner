#pragma once

#include <stdbool.h>

typedef enum {
    WIFI_STATE_IDLE,
    WIFI_STATE_AP,
    WIFI_STATE_CONNECTING,
    WIFI_STATE_CONNECTED,
    WIFI_STATE_FAILED,
} wifi_state_t;

// Initialize WiFi (loads creds from NVS, decides AP or STA)
void wifi_manager_init(void);

// Get current state
wifi_state_t wifi_manager_get_state(void);

// Check if we have stored credentials
bool wifi_manager_has_creds(void);

// Save new credentials and connect
bool wifi_manager_set_creds(const char *ssid, const char *password);

// Clear credentials (factory reset)
void wifi_manager_clear_creds(void);

// Force AP mode
void wifi_manager_start_ap(void);

// Scan for networks (returns JSON array)
char* wifi_manager_scan(void);

// Get current IP address (NULL if not connected)
const char* wifi_manager_get_ip(void);
