#include "esp_log.h"
#include "esp_netif.h"
#include "nvs_flash.h"

#include "app_config.h"
#include "mesh_service.h"
#include "mqtt_service.h"
#include "serial_console_service.h"

static const char *TAG = "gateway_main";

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());

    ESP_LOGI(TAG, "Starting %s as %s", app_config_project_name(), app_config_role_name());
    ESP_ERROR_CHECK(mesh_service_init());

    esp_err_t root_ip_err = mesh_service_wait_root_ip(30000);
    if (root_ip_err == ESP_OK) {
        esp_netif_ip_info_t ip_info = {0};
        if (mesh_service_root_ip_info(&ip_info) == ESP_OK) {
            ESP_LOGI(TAG, "Root IP ready before MQTT ip=" IPSTR " gateway=" IPSTR " netmask=" IPSTR,
                     IP2STR(&ip_info.ip),
                     IP2STR(&ip_info.gw),
                     IP2STR(&ip_info.netmask));
        } else {
            ESP_LOGI(TAG, "Root IP ready before MQTT");
        }
    } else {
        ESP_LOGW(TAG, "Root IP timeout before MQTT: %s; starting MQTT anyway", esp_err_to_name(root_ip_err));
    }

    ESP_ERROR_CHECK(mqtt_service_init());
    ESP_ERROR_CHECK(serial_console_service_start());

}
