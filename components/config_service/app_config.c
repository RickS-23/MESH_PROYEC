#include "app_config.h"

#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"

static esp_err_t parse_mac_like(const char *text, uint8_t out[6])
{
    unsigned int b[6] = {0};
    if (sscanf(text, "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) {
        return ESP_ERR_INVALID_ARG;
    }
    for (int i = 0; i < 6; ++i) {
        if (b[i] > 0xff) {
            return ESP_ERR_INVALID_ARG;
        }
        out[i] = (uint8_t)b[i];
    }
    return ESP_OK;
}

const char *app_config_project_name(void)
{
    return CONFIG_MESH_PROJECT_NAME;
}

const char *app_config_node_id(void)
{
    return CONFIG_MESH_NODE_ID;
}

app_node_role_t app_config_role(void)
{
    return (app_node_role_t)CONFIG_MESH_NODE_ROLE;
}

const char *app_config_role_name(void)
{
    switch (app_config_role()) {
    case APP_NODE_ROLE_GATEWAY:
        return "gateway";
    case APP_NODE_ROLE_ROUTER:
        return "router";
    case APP_NODE_ROLE_LEAF:
        return "leaf";
    default:
        return "unknown";
    }
}

const char *app_config_wifi_ssid(void)
{
    return CONFIG_MESH_WIFI_SSID;
}

const char *app_config_wifi_password(void)
{
    return CONFIG_MESH_WIFI_PASSWORD;
}

uint8_t app_config_mesh_channel(void)
{
    return (uint8_t)CONFIG_MESH_CHANNEL;
}

uint32_t app_config_sample_period_ms(void)
{
    return (uint32_t)CONFIG_MESH_SAMPLE_PERIOD_MS;
}

bool app_config_mqtt_enabled(void)
{
#ifdef CONFIG_MESH_MQTT_ENABLED
    return CONFIG_MESH_MQTT_ENABLED;
#else
    return false;
#endif
}

const char *app_config_mqtt_uri(void)
{
    return CONFIG_MESH_MQTT_URI;
}

const char *app_config_mqtt_username(void)
{
    return CONFIG_MESH_MQTT_USERNAME;
}

const char *app_config_mqtt_password(void)
{
    return CONFIG_MESH_MQTT_PASSWORD;
}

const char *app_config_mqtt_topic(void)
{
    return CONFIG_MESH_MQTT_TOPIC;
}

esp_err_t app_config_mesh_id(uint8_t out_mesh_id[6])
{
    return parse_mac_like(CONFIG_MESH_ID, out_mesh_id);
}

esp_err_t app_config_expected_router_mac(uint8_t out_mac[6])
{
    return parse_mac_like(CONFIG_MESH_ROUTER_EXPECTED_MAC, out_mac);
}

bool app_config_mac_is_zero(const uint8_t mac[6])
{
    const uint8_t zero[6] = {0};
    return memcmp(mac, zero, 6) == 0;
}

void app_config_format_mac(const uint8_t mac[6], char *out, uint8_t out_len)
{
    snprintf(out, out_len, "%02x:%02x:%02x:%02x:%02x:%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}
