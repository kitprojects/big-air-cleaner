#pragma once

#include <stdint.h>
#include <stdbool.h>

typedef enum {
    FAN_MODE_AUTO,    // Remote commands work, local buttons temp override
    FAN_MODE_MANUAL   // Only physical buttons, ignore remote
} fan_mode_t;

// Callback when local control changes speed (via original controller buttons)
typedef void (*fan_local_change_cb_t)(uint8_t speed_pct);

// Initialize fan control
void fan_control_init(int pwm_gpio, int adc_gpio);

// Set fan speed (0-100%)
void fan_control_set_speed(uint8_t speed_pct, const char *source);

// Get current fan speed (0-100%)
uint8_t fan_control_get_speed(void);

// Register callback for local control changes
void fan_control_set_local_callback(fan_local_change_cb_t cb);

// Check if fan is being controlled locally (temp override in auto mode)
bool fan_control_is_local_mode(void);

// Clear local mode override (dashboard/MQTT can break out of local mode)
void fan_control_clear_local_mode(void);

// Mode control (auto/manual)
void fan_control_set_mode(fan_mode_t mode);
fan_mode_t fan_control_get_mode(void);

// Calibration - cycle through speeds on remote, firmware auto-detects bins
void fan_control_calibration_start(void);
void fan_control_calibration_stop(void);
bool fan_control_is_calibrating(void);
int fan_control_get_calibration_bins(int *bins, int max_bins);
int fan_control_get_raw_mv(void);

// Factory reset via button pattern (0-1-0-1 five times in 10 seconds)
void fan_control_set_reset_callback(void (*cb)(void));
