#pragma once
#include "esp_http_server.h"
void monitor_init(void);
esp_err_t monitor_http(httpd_req_t *r);
