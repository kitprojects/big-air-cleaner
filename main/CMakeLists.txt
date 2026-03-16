idf_component_register(
    SRCS "main.c" "wifi_manager.c" "web_server.c" "auth.c" "button.c" "nvs_config.c" 
         "fan_control.c" "mqtt.c" "ota.c" "adc_scan.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "cert/server.crt" "cert/server.key" "web/provision.html" "web/dashboard.html"
    PRIV_REQUIRES nvs_flash esp_wifi esp_http_server esp_https_server mdns mbedtls 
                  esp_timer esp_driver_gpio driver esp_adc mqtt esp_app_format app_update json
)
