#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    float voltage_v;
    float current_ma;
    float avg_current_ma;
    float power_mw;
    float temperature_c;
    float pressure_hpa;
    float altitude_m;
    uint8_t i2c_device_count;
    bool ina219_detected;
    bool bmp280_detected;
    bool valid;
} sensor_sample_t;

esp_err_t sensor_service_init(void);
esp_err_t sensor_service_read(sensor_sample_t *out_sample);
