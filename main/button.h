#pragma once

#include <stdbool.h>

typedef void (*button_long_press_cb_t)(void);

// Initialize button on specified GPIO
// Calls callback when held for 10 seconds
void button_init(int gpio, button_long_press_cb_t on_long_press);

// Get current hold duration in ms (0 if not held)
int button_get_hold_ms(void);
