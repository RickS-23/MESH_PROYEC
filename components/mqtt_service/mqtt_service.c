#include "mqtt_service.h"

#include <string.h>

#include "app_config.h"
#include "esp_log.h"

#if CONFIG_MESH_MQTT_ENABLED
#include "mqtt_client.h"
#endif

static const char *TAG = "mqtt_service";

#if CONFIG_MESH_MQTT_ENABLED
static esp_mqtt_client_handle_t s_client;
static bool s_connected;

static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)handler_args;
    (void)base;
    esp_mqtt_event_handle_t event = event_data;

    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED:
        s_connected = true;
        ESP_LOGI(TAG, "MQTT connected");
        break;
    case MQTT_EVENT_DISCONNECTED:
        s_connected = false;
        ESP_LOGW(TAG, "MQTT disconnected");
        break;
    case MQTT_EVENT_ERROR:
        s_connected = false;
        ESP_LOGW(TAG, "MQTT error; mesh will continue");
        if (event != NULL && event->error_handle != NULL) {
            ESP_LOGW(TAG, "MQTT error_type=%d esp_tls_last_esp_err=0x%x esp_tls_stack_err=0x%x sock_errno=%d",
                     event->error_handle->error_type,
                     event->error_handle->esp_tls_last_esp_err,
                     event->error_handle->esp_tls_stack_err,
                     event->error_handle->esp_transport_sock_errno);
        }
        break;
    default:
        ESP_LOGD(TAG, "MQTT event=%ld msg_id=%d", event_id, event != NULL ? event->msg_id : 0);
        break;
    }
}
#endif

esp_err_t mqtt_service_init(void)
{
#if CONFIG_MESH_MQTT_ENABLED
    if (!app_config_mqtt_enabled() || app_config_role() != APP_NODE_ROLE_GATEWAY) {
        ESP_LOGI(TAG, "MQTT disabled");
        return ESP_OK;
    }

    esp_mqtt_client_config_t cfg = {
        .broker.address.uri = app_config_mqtt_uri(),
        .credentials.username = app_config_mqtt_username(),
        .credentials.authentication.password = app_config_mqtt_password(),
    };

    ESP_LOGI(TAG, "MQTT starting broker=%s topic=%s qos=1 retain=0 user=%s tls=no",
             app_config_mqtt_uri(),
             app_config_mqtt_topic(),
             strlen(app_config_mqtt_username()) > 0 ? "set" : "empty");

    s_client = esp_mqtt_client_init(&cfg);
    if (s_client == NULL) {
        ESP_LOGW(TAG, "MQTT client init failed; mesh will continue");
        return ESP_OK;
    }

    esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    esp_err_t err = esp_mqtt_client_start(s_client);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "MQTT start failed: %s; mesh will continue", esp_err_to_name(err));
        return ESP_OK;
    }

    return ESP_OK;
#else
    ESP_LOGI(TAG, "MQTT disabled at build time");
    return ESP_OK;
#endif
}

bool mqtt_service_is_connected(void)
{
#if CONFIG_MESH_MQTT_ENABLED
    return s_connected;
#else
    return false;
#endif
}

esp_err_t mqtt_service_publish(const char *payload)
{
    return mqtt_service_publish_to(app_config_mqtt_topic(), payload);
}

esp_err_t mqtt_service_publish_to(const char *topic, const char *payload)
{
#if CONFIG_MESH_MQTT_ENABLED
    if (!app_config_mqtt_enabled() || s_client == NULL || topic == NULL || payload == NULL) {
        return ESP_OK;
    }
    if (!s_connected) {
        ESP_LOGW(TAG, "MQTT unavailable; payload kept on serial only");
        return ESP_OK;
    }

    int msg_id = esp_mqtt_client_publish(s_client, topic, payload, 0, 1, 0);
    return msg_id >= 0 ? ESP_OK : ESP_FAIL;
#else
    (void)topic;
    (void)payload;
    return ESP_OK;
#endif
}
