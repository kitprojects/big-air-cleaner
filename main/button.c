#include "button.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "button";

#define LONG_PRESS_MS 10000
#define POLL_MS 100

static int s_gpio = -1;
static button_long_press_cb_t s_callback = NULL;
static int64_t s_press_start = 0;
static bool s_triggered = false;

static void button_task(void *arg)
{
    while (1) {
        int level = gpio_get_level(s_gpio);
        int64_t now = esp_timer_get_time() / 1000;  // ms
        
        if (level == 0) {  // pressed (active low)
            if (s_press_start == 0) {
                s_press_start = now;
                s_triggered = false;
            } else if (!s_triggered && (now - s_press_start) >= LONG_PRESS_MS) {
                ESP_LOGI(TAG, "Long press detected!");
                s_triggered = true;
                if (s_callback) {
                    s_callback();
                }
            }
        } else {
            s_press_start = 0;
            s_triggered = false;
        }
        
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}

void button_init(int gpio, button_long_press_cb_t on_long_press)
{
    s_gpio = gpio;
    s_callback = on_long_press;
    
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << gpio),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);
    
    xTaskCreate(button_task, "button", 2048, NULL, 5, NULL);
    ESP_LOGI(TAG, "Button initialized on GPIO %d", gpio);
}

int button_get_hold_ms(void)
{
    if (s_press_start == 0) return 0;
    return (int)((esp_timer_get_time() / 1000) - s_press_start);
}
