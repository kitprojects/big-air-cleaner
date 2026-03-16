#pragma once

#include "esp_http_server.h"

// Register OTA upload handler with HTTP server
void ota_register_handlers(httpd_handle_t server);
