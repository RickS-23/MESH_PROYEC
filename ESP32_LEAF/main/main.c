#include "esp_log.h"
#include "nvs_flash.h"
#include <stdio.h>

#include "app_config.h"
#include "mesh_service.h"
#include "serial_console_service.h"
#include "sensor_service.h"
#include "telemetry_service.h"

static const char *TAG = "leaf_main";

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());

    ESP_LOGI(TAG, "Starting %s as %s", app_config_project_name(), app_config_role_name());
    ESP_ERROR_CHECK(mesh_service_init());
    ESP_ERROR_CHECK(sensor_service_init());
    ESP_ERROR_CHECK(telemetry_service_start());
    ESP_ERROR_CHECK(serial_console_service_start());

}
