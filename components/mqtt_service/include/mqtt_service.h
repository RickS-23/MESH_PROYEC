#pragma once

#include <stdbool.h>

#include "esp_err.h"

esp_err_t mqtt_service_init(void);
bool mqtt_service_is_connected(void);
esp_err_t mqtt_service_publish(const char *payload);
esp_err_t mqtt_service_publish_to(const char *topic, const char *payload);
