#include "ota.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_app_format.h"
#include <string.h>
#include <sys/param.h>

static const char *TAG = "ota";

// Max firmware size (match ota partition size)
#define OTA_MAX_SIZE (0x1B0000)

static esp_ota_handle_t ota_handle = 0;
static const esp_partition_t *update_partition = NULL;
static size_t bytes_written = 0;

static esp_err_t ota_upload_handler(httpd_req_t *req)
{
    char buf[1024];
    int received;
    int remaining = req->content_len;
    bool first_chunk = true;
    esp_err_t err;

    ESP_LOGI(TAG, "OTA upload started, size: %d", req->content_len);

    if (req->content_len > OTA_MAX_SIZE) {
        ESP_LOGE(TAG, "Firmware too large: %d > %d", req->content_len, OTA_MAX_SIZE);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Firmware too large");
        return ESP_FAIL;
    }

    update_partition = esp_ota_get_next_update_partition(NULL);
    if (update_partition == NULL) {
        ESP_LOGE(TAG, "No OTA partition found");
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No OTA partition");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Writing to partition: %s", update_partition->label);

    while (remaining > 0) {
        received = httpd_req_recv(req, buf, MIN(remaining, sizeof(buf)));
        if (received <= 0) {
            if (received == HTTPD_SOCK_ERR_TIMEOUT) {
                continue;
            }
            ESP_LOGE(TAG, "Receive error");
            if (ota_handle) {
                esp_ota_abort(ota_handle);
                ota_handle = 0;
            }
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Receive failed");
            return ESP_FAIL;
        }

        if (first_chunk) {
            // Validate firmware header
            if (received < sizeof(esp_image_header_t)) {
                ESP_LOGE(TAG, "First chunk too small");
                httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid firmware");
                return ESP_FAIL;
            }

            esp_image_header_t *header = (esp_image_header_t *)buf;
            if (header->magic != ESP_IMAGE_HEADER_MAGIC) {
                ESP_LOGE(TAG, "Invalid firmware magic: 0x%02x", header->magic);
                httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid firmware");
                return ESP_FAIL;
            }

            err = esp_ota_begin(update_partition, OTA_WITH_SEQUENTIAL_WRITES, &ota_handle);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
                httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA begin failed");
                return ESP_FAIL;
            }

            bytes_written = 0;
            first_chunk = false;
        }

        err = esp_ota_write(ota_handle, buf, received);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed: %s", esp_err_to_name(err));
            esp_ota_abort(ota_handle);
            ota_handle = 0;
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Write failed");
            return ESP_FAIL;
        }

        bytes_written += received;
        remaining -= received;

        // Log progress every 100KB
        if ((bytes_written % (100 * 1024)) < received) {
            ESP_LOGI(TAG, "Progress: %zu / %d bytes", bytes_written, req->content_len);
        }
    }

    err = esp_ota_end(ota_handle);
    ota_handle = 0;
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA end failed");
        return ESP_FAIL;
    }

    err = esp_ota_set_boot_partition(update_partition);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Set boot partition failed");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "OTA successful, rebooting...");
    
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true,\"message\":\"Firmware updated, rebooting...\"}");

    // Delay then reboot
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();

    return ESP_OK;
}

static esp_err_t ota_status_handler(httpd_req_t *req)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_app_desc_t *app_desc = esp_app_get_description();
    
    char resp[256];
    snprintf(resp, sizeof(resp),
        "{\"partition\":\"%s\",\"version\":\"%s\",\"date\":\"%s\",\"time\":\"%s\"}",
        running->label,
        app_desc->version,
        app_desc->date,
        app_desc->time
    );
    
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, resp);
    return ESP_OK;
}

void ota_register_handlers(httpd_handle_t server)
{
    httpd_uri_t upload = {
        .uri = "/api/ota",
        .method = HTTP_POST,
        .handler = ota_upload_handler,
    };
    httpd_register_uri_handler(server, &upload);

    httpd_uri_t status = {
        .uri = "/api/ota",
        .method = HTTP_GET,
        .handler = ota_status_handler,
    };
    httpd_register_uri_handler(server, &status);

    ESP_LOGI(TAG, "OTA handlers registered");
}
