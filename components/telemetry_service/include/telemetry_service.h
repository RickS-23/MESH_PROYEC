#pragma once

#include "esp_err.h"
#include "sensor_service.h"

esp_err_t telemetry_service_start(void);
esp_err_t telemetry_build_sensor_json(const sensor_sample_t *sample, const char *status, char *out_json, int out_len);
esp_err_t telemetry_build_router_bundle_json(const char *router_json, const char *leaf_json, char *out_json, int out_len);
