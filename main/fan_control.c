#include "fan_control.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "driver/ledc.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "nvs.h"
#include <math.h>
#include <string.h>

static const char *TAG = "fan";

// PWM config
#define PWM_FREQ_HZ     20000
#define PWM_RESOLUTION  LEDC_TIMER_10_BIT
#define PWM_MAX_DUTY    1023

// ADC/calibration config
#define ADC_SAMPLE_INTERVAL_MS  50
#define STABLE_DURATION_MS      400     // must be stable this long to capture bin
#define STABLE_THRESHOLD_MV     30      // max variance to be considered stable
#define BIN_MIN_DISTANCE_MV     50      // min distance between bins
#define MAX_BINS                12
#define CALIBRATION_TIMEOUT_MS  60000   // auto-exit after 60s

// Sync config
#define LOCAL_MODE_TIMEOUT_MS   30000
#define ADC_CHANGE_THRESHOLD    15

static int pwm_gpio = -1;
static int adc_gpio = -1;
static adc_oneshot_unit_handle_t adc_handle = NULL;
static adc_cali_handle_t adc_cali_handle = NULL;
static adc_channel_t adc_channel;

static uint8_t current_speed = 0;
static uint8_t last_adc_speed = 0;
static int last_adc_mv = 0;
static int64_t local_mode_until = 0;
static int64_t remote_cmd_until = 0;  // ignore ADC changes after remote command
static fan_local_change_cb_t local_cb = NULL;
static fan_mode_t current_mode = FAN_MODE_AUTO;

#define REMOTE_CMD_COOLDOWN_MS 3000  // ignore ADC for 3s after remote command

// Factory reset detection (0-1-0-1 pattern 5 times in 10 seconds)
#define RESET_PATTERN_CYCLES    5
#define RESET_PATTERN_WINDOW_MS 10000
static int last_bin = -1;
static int64_t reset_cycle_times[RESET_PATTERN_CYCLES];
static int reset_cycle_count = 0;
static void (*factory_reset_cb)(void) = NULL;

// Calibration state
static bool calibrating = false;
static int cal_bins[MAX_BINS];          // ADC mV values for each bin
static int cal_bin_count = 0;
static int64_t cal_start_time = 0;
static int stable_start_mv = 0;
static int64_t stable_start_time = 0;

// Rolling buffer for stability detection
#define ROLLING_SIZE 8
static int rolling_buf[ROLLING_SIZE];
static int rolling_idx = 0;

static void set_pwm_duty(uint8_t speed_pct)
{
    uint32_t duty = (speed_pct * PWM_MAX_DUTY) / 100;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

static int rolling_avg(void)
{
    int sum = 0;
    for (int i = 0; i < ROLLING_SIZE; i++) {
        sum += rolling_buf[i];
    }
    return sum / ROLLING_SIZE;
}

static int rolling_variance(void)
{
    int avg = rolling_avg();
    int var = 0;
    for (int i = 0; i < ROLLING_SIZE; i++) {
        int diff = rolling_buf[i] - avg;
        var += diff * diff;
    }
    return var / ROLLING_SIZE;
}

static bool is_new_bin(int mv)
{
    for (int i = 0; i < cal_bin_count; i++) {
        if (abs(cal_bins[i] - mv) < BIN_MIN_DISTANCE_MV) {
            return false;
        }
    }
    return true;
}

static void save_calibration(void)
{
    nvs_handle_t nvs;
    if (nvs_open("fan_cal", NVS_READWRITE, &nvs) == ESP_OK) {
        nvs_set_i32(nvs, "count", cal_bin_count);
        for (int i = 0; i < cal_bin_count; i++) {
            char key[8];
            snprintf(key, sizeof(key), "bin%d", i);
            nvs_set_i32(nvs, key, cal_bins[i]);
        }
        nvs_commit(nvs);
        nvs_close(nvs);
        ESP_LOGI(TAG, "Saved %d calibration bins", cal_bin_count);
    }
}

// Default calibration bins (hardcoded from initial calibration)
static const int default_cal_bins[] = {28, 929, 1188, 1525, 1751, 2013, 2267, 2524, 2820, 3100};
static const int default_cal_bin_count = 10;

static void load_calibration(void)
{
    nvs_handle_t nvs;
    bool loaded = false;
    
    if (nvs_open("fan_cal", NVS_READONLY, &nvs) == ESP_OK) {
        int32_t count = 0;
        if (nvs_get_i32(nvs, "count", &count) == ESP_OK && count > 0 && count <= MAX_BINS) {
            cal_bin_count = count;
            for (int i = 0; i < cal_bin_count; i++) {
                char key[8];
                snprintf(key, sizeof(key), "bin%d", i);
                int32_t val = 0;
                nvs_get_i32(nvs, key, &val);
                cal_bins[i] = val;
            }
            ESP_LOGI(TAG, "Loaded %d calibration bins from NVS", cal_bin_count);
            loaded = true;
        }
        nvs_close(nvs);
    }
    
    // Use defaults if nothing in NVS
    if (!loaded) {
        cal_bin_count = default_cal_bin_count;
        for (int i = 0; i < cal_bin_count; i++) {
            cal_bins[i] = default_cal_bins[i];
        }
        ESP_LOGI(TAG, "Using %d default calibration bins", cal_bin_count);
    }
}

// Sort bins ascending
static void sort_bins(void)
{
    for (int i = 0; i < cal_bin_count - 1; i++) {
        for (int j = i + 1; j < cal_bin_count; j++) {
            if (cal_bins[i] > cal_bins[j]) {
                int tmp = cal_bins[i];
                cal_bins[i] = cal_bins[j];
                cal_bins[j] = tmp;
            }
        }
    }
}

static uint8_t mv_to_speed(int mv)
{
    if (cal_bin_count < 2) {
        // No calibration, use linear mapping 0-3000mV -> 0-100%
        if (mv < 50) return 0;
        if (mv > 3000) return 100;
        return (mv * 100) / 3000;
    }
    
    // Find which bin we're closest to
    int closest_bin = 0;
    int closest_dist = abs(mv - cal_bins[0]);
    for (int i = 1; i < cal_bin_count; i++) {
        int dist = abs(mv - cal_bins[i]);
        if (dist < closest_dist) {
            closest_dist = dist;
            closest_bin = i;
        }
    }
    
    // Map bin index to percentage (0 = 0%, last = 100%)
    return (closest_bin * 100) / (cal_bin_count - 1);
}

// Get current bin index (-1 if no calibration)
static int mv_to_bin(int mv)
{
    if (cal_bin_count < 2) return -1;
    
    int closest_bin = 0;
    int closest_dist = abs(mv - cal_bins[0]);
    for (int i = 1; i < cal_bin_count; i++) {
        int dist = abs(mv - cal_bins[i]);
        if (dist < closest_dist) {
            closest_dist = dist;
            closest_bin = i;
        }
    }
    return closest_bin;
}

// Check for factory reset pattern (0-1-0-1 five times in 10 seconds)
static void check_reset_pattern(int bin)
{
    if (bin < 0 || cal_bin_count < 2) return;
    
    int64_t now = esp_timer_get_time() / 1000;
    
    // Detect 0→1 transition (one cycle complete)
    if (last_bin == 0 && bin == 1) {
        // Shift old times and add new
        for (int i = 0; i < RESET_PATTERN_CYCLES - 1; i++) {
            reset_cycle_times[i] = reset_cycle_times[i + 1];
        }
        reset_cycle_times[RESET_PATTERN_CYCLES - 1] = now;
        
        if (reset_cycle_count < RESET_PATTERN_CYCLES) {
            reset_cycle_count++;
        }
        
        // Check if we have enough cycles within the window
        if (reset_cycle_count >= RESET_PATTERN_CYCLES) {
            int64_t oldest = reset_cycle_times[0];
            if (now - oldest < RESET_PATTERN_WINDOW_MS) {
                ESP_LOGW(TAG, "Factory reset pattern detected!");
                if (factory_reset_cb) {
                    factory_reset_cb();
                }
                // Reset counter to avoid retriggering
                reset_cycle_count = 0;
            }
        }
    }
    
    last_bin = bin;
}

static void calibration_process(int mv)
{
    int64_t now = esp_timer_get_time() / 1000;
    
    // Check timeout
    if (now - cal_start_time > CALIBRATION_TIMEOUT_MS) {
        ESP_LOGI(TAG, "Calibration timeout, saving %d bins", cal_bin_count);
        fan_control_calibration_stop();
        return;
    }
    
    // Add to rolling buffer
    rolling_buf[rolling_idx] = mv;
    rolling_idx = (rolling_idx + 1) % ROLLING_SIZE;
    
    int avg = rolling_avg();
    int var = rolling_variance();
    
    // Check if stable (low variance)
    if (var < STABLE_THRESHOLD_MV * STABLE_THRESHOLD_MV) {
        if (stable_start_time == 0) {
            // Start stability timer
            stable_start_time = now;
            stable_start_mv = avg;
        } else if (now - stable_start_time > STABLE_DURATION_MS) {
            // Stable long enough, try to capture bin
            if (is_new_bin(avg) && cal_bin_count < MAX_BINS) {
                cal_bins[cal_bin_count++] = avg;
                ESP_LOGI(TAG, "Captured bin %d: %d mV", cal_bin_count, avg);
            }
            stable_start_time = 0; // reset to avoid re-capturing
        }
    } else {
        // Not stable, reset timer
        stable_start_time = 0;
    }
}

static void adc_task(void *arg)
{
    int raw, mv;
    static int filtered_mv = -1;  // EMA filtered value
    const int alpha = 3;  // EMA alpha = 3/16 ≈ 0.19, smooths aggressively
    
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(ADC_SAMPLE_INTERVAL_MS));
        
        // Oversample - take 16 readings and average
        int32_t raw_sum = 0;
        int valid_samples = 0;
        for (int i = 0; i < 16; i++) {
            if (adc_oneshot_read(adc_handle, adc_channel, &raw) == ESP_OK) {
                raw_sum += raw;
                valid_samples++;
            }
        }
        if (valid_samples == 0) continue;
        raw = raw_sum / valid_samples;
        
        // 13-bit ADC (0-8191) with 12dB attenuation = ~0-3100mV range
        mv = (raw * 3100) / 8191;
        
        // Apply EMA filter: filtered = alpha*new + (16-alpha)*old / 16
        if (filtered_mv < 0) {
            filtered_mv = mv;  // initialize
        } else {
            filtered_mv = (alpha * mv + (16 - alpha) * filtered_mv) / 16;
        }
        mv = filtered_mv;
        
        last_adc_mv = mv;
        
        if (calibrating) {
            calibration_process(mv);
            continue;
        }
        
        // Check for factory reset pattern
        int current_bin = mv_to_bin(mv);
        check_reset_pattern(current_bin);
        
        uint8_t adc_speed = mv_to_speed(mv);
        
        // Detect significant change from original controller
        // But ignore if we just received a remote command
        int64_t now = esp_timer_get_time() / 1000;
        int diff = abs((int)adc_speed - (int)last_adc_speed);
        if (diff >= ADC_CHANGE_THRESHOLD && now > remote_cmd_until) {
            ESP_LOGI(TAG, "Local control detected: %d%% -> %d%% (mv=%d)", 
                     last_adc_speed, adc_speed, mv);
            
            last_adc_speed = adc_speed;
            local_mode_until = now + LOCAL_MODE_TIMEOUT_MS;
            
            current_speed = adc_speed;
            set_pwm_duty(current_speed);
            
            if (local_cb) {
                local_cb(adc_speed);
            }
        } else if (diff >= ADC_CHANGE_THRESHOLD) {
            // Update last_adc_speed even during cooldown to avoid triggering later
            last_adc_speed = adc_speed;
        }
    }
}

static adc_channel_t gpio_to_adc_channel(int gpio)
{
    switch (gpio) {
        case 1: return ADC_CHANNEL_0;
        case 2: return ADC_CHANNEL_1;
        case 3: return ADC_CHANNEL_2;
        case 4: return ADC_CHANNEL_3;
        case 5: return ADC_CHANNEL_4;
        case 6: return ADC_CHANNEL_5;
        case 7: return ADC_CHANNEL_6;
        case 8: return ADC_CHANNEL_7;
        case 9: return ADC_CHANNEL_8;
        case 10: return ADC_CHANNEL_9;
        default: return ADC_CHANNEL_0;
    }
}

void fan_control_init(int pwm_pin, int adc_pin)
{
    pwm_gpio = pwm_pin;
    adc_gpio = adc_pin;
    
    // Disable GPIO 7 and 33 - they're shorted for mounting
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << 7) | (1ULL << 33),
        .mode = GPIO_MODE_DISABLE,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);
    ESP_LOGI(TAG, "Disabled GPIO 7 and 33 (shorted for mounting)");
    
    // Initialize PWM
    ledc_timer_config_t timer_conf = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = PWM_RESOLUTION,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = PWM_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ledc_timer_config(&timer_conf);
    
    ledc_channel_config_t channel_conf = {
        .gpio_num = pwm_gpio,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
        .hpoint = 0,
    };
    ledc_channel_config(&channel_conf);
    
    ESP_LOGI(TAG, "PWM initialized on GPIO %d @ %d Hz", pwm_gpio, PWM_FREQ_HZ);
    
    // Initialize ADC
    // Get ADC channel from GPIO - use IDF function instead of manual mapping
    adc_unit_t unit;
    adc_oneshot_io_to_channel(adc_gpio, &unit, &adc_channel);
    ESP_LOGI(TAG, "GPIO %d -> ADC unit %d channel %d", adc_gpio, unit, adc_channel);
    
    adc_oneshot_unit_init_cfg_t adc_config = {
        .unit_id = unit,
    };
    adc_oneshot_new_unit(&adc_config, &adc_handle);
    
    adc_oneshot_chan_cfg_t chan_config = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_13,  // S2 uses 13-bit
    };
    adc_oneshot_config_channel(adc_handle, adc_channel, &chan_config);
    
    adc_cali_line_fitting_config_t cali_config = {
        .unit_id = unit,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_13,
    };
    adc_cali_create_scheme_line_fitting(&cali_config, &adc_cali_handle);
    
    ESP_LOGI(TAG, "ADC initialized on GPIO %d (channel %d)", adc_gpio, adc_channel);
    
    // Load saved calibration
    load_calibration();
    
    // Start ADC task
    xTaskCreate(adc_task, "adc_task", 2048, NULL, 5, NULL);
    
    ESP_LOGI(TAG, "Fan control initialized");
}

void fan_control_set_speed(uint8_t speed_pct, const char *source)
{
    if (speed_pct > 100) speed_pct = 100;
    
    // In manual mode, only local commands work
    if (current_mode == FAN_MODE_MANUAL && source && strcmp(source, "local") != 0) {
        ESP_LOGD(TAG, "Ignoring %s command, in manual mode", source);
        return;
    }
    
    // In auto mode, respect local override timeout
    if (current_mode == FAN_MODE_AUTO && fan_control_is_local_mode() && source && strcmp(source, "local") != 0) {
        ESP_LOGD(TAG, "Ignoring %s command, in local override", source);
        return;
    }
    
    current_speed = speed_pct;
    set_pwm_duty(current_speed);
    
    // If remote command, set cooldown to ignore ADC changes
    if (source && strcmp(source, "local") != 0) {
        remote_cmd_until = esp_timer_get_time() / 1000 + REMOTE_CMD_COOLDOWN_MS;
        last_adc_speed = speed_pct;  // sync ADC tracking to avoid drift detection
    }
    
    ESP_LOGI(TAG, "Speed set to %d%% (source: %s)", speed_pct, source ? source : "unknown");
}

uint8_t fan_control_get_speed(void)
{
    return current_speed;
}

void fan_control_set_local_callback(fan_local_change_cb_t cb)
{
    local_cb = cb;
}

bool fan_control_is_local_mode(void)
{
    int64_t now = esp_timer_get_time() / 1000;
    return now < local_mode_until;
}

void fan_control_clear_local_mode(void)
{
    local_mode_until = 0;
    ESP_LOGI(TAG, "Local mode cleared");
}

void fan_control_set_mode(fan_mode_t mode)
{
    current_mode = mode;
    ESP_LOGI(TAG, "Mode set to %s", mode == FAN_MODE_AUTO ? "auto" : "manual");
}

fan_mode_t fan_control_get_mode(void)
{
    return current_mode;
}

// Calibration API
void fan_control_calibration_start(void)
{
    if (calibrating) return;
    
    ESP_LOGI(TAG, "Starting calibration - cycle through all speeds on remote");
    calibrating = true;
    cal_bin_count = 0;
    cal_start_time = esp_timer_get_time() / 1000;
    stable_start_time = 0;
    memset(rolling_buf, 0, sizeof(rolling_buf));
    rolling_idx = 0;
}

void fan_control_calibration_stop(void)
{
    if (!calibrating) return;
    
    calibrating = false;
    sort_bins();
    save_calibration();
    
    ESP_LOGI(TAG, "Calibration complete: %d bins", cal_bin_count);
    for (int i = 0; i < cal_bin_count; i++) {
        ESP_LOGI(TAG, "  Bin %d: %d mV -> %d%%", i, cal_bins[i], 
                 (cal_bin_count > 1) ? (i * 100) / (cal_bin_count - 1) : 0);
    }
}

bool fan_control_is_calibrating(void)
{
    return calibrating;
}

int fan_control_get_calibration_bins(int *bins, int max_bins)
{
    int count = (cal_bin_count < max_bins) ? cal_bin_count : max_bins;
    for (int i = 0; i < count; i++) {
        bins[i] = cal_bins[i];
    }
    return count;
}

int fan_control_get_raw_mv(void)
{
    return last_adc_mv;
}

void fan_control_set_reset_callback(void (*cb)(void))
{
    factory_reset_cb = cb;
}
