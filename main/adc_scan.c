#include "adc_scan.h"
#include "esp_log.h"
#include "esp_adc/adc_oneshot.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include <stdio.h>

static const char *TAG = "adc_scan";

static adc_oneshot_unit_handle_t adc1_handle = NULL;
static int adc_values[10] = {0};

void adc_scan_init(void) {
    // Disable pulls on all ADC1 pins (GPIO 1-10)
    for (int pin = 1; pin <= 10; pin++) {
        gpio_config_t io_conf = {
            .pin_bit_mask = (1ULL << pin),
            .mode = GPIO_MODE_DISABLE,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        gpio_config(&io_conf);
    }
    ESP_LOGI(TAG, "Disabled pulls on GPIO 1-10");
    
    adc_oneshot_unit_init_cfg_t init_config = {
        .unit_id = ADC_UNIT_1,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&init_config, &adc1_handle));
    
    adc_oneshot_chan_cfg_t chan_config = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_13,
    };
    
    for (int ch = 0; ch < 10; ch++) {
        adc_oneshot_config_channel(adc1_handle, ch, &chan_config);
    }
    
    ESP_LOGI(TAG, "ADC scan initialized (13-bit)");
}

void adc_scan_update(void) {
    if (!adc1_handle) return;
    
    for (int ch = 0; ch < 10; ch++) {
        int raw = 0;
        if (adc_oneshot_read(adc1_handle, ch, &raw) == ESP_OK) {
            adc_values[ch] = (raw * 3100) / 8191;
        } else {
            adc_values[ch] = -1;
        }
    }
}

void adc_scan_get_json(char *buf, size_t buflen) {
    adc_scan_update();
    snprintf(buf, buflen,
        "{\"g1\":%d,\"g2\":%d,\"g3\":%d,\"g4\":%d,\"g5\":%d,"
        "\"g6\":%d,\"g7\":%d,\"g8\":%d,\"g9\":%d,\"g10\":%d}",
        adc_values[0], adc_values[1], adc_values[2], adc_values[3], adc_values[4],
        adc_values[5], adc_values[6], adc_values[7], adc_values[8], adc_values[9]);
}
