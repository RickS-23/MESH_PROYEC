#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#define NODE_ROLE_GATEWAY 1
#define NODE_ROLE_ROUTER  2
#define NODE_ROLE_LEAF    3

typedef enum {
    APP_NODE_ROLE_GATEWAY = NODE_ROLE_GATEWAY,
    APP_NODE_ROLE_ROUTER = NODE_ROLE_ROUTER,
    APP_NODE_ROLE_LEAF = NODE_ROLE_LEAF,
} app_node_role_t;

const char *app_config_project_name(void);
const char *app_config_node_id(void);
app_node_role_t app_config_role(void);
const char *app_config_role_name(void);
const char *app_config_wifi_ssid(void);
const char *app_config_wifi_password(void);
uint8_t app_config_mesh_channel(void);
uint32_t app_config_sample_period_ms(void);
bool app_config_mqtt_enabled(void);
const char *app_config_mqtt_uri(void);
const char *app_config_mqtt_username(void);
const char *app_config_mqtt_password(void);
const char *app_config_mqtt_topic(void);
esp_err_t app_config_mesh_id(uint8_t out_mesh_id[6]);
esp_err_t app_config_expected_router_mac(uint8_t out_mac[6]);
bool app_config_mac_is_zero(const uint8_t mac[6]);
void app_config_format_mac(const uint8_t mac[6], char *out, uint8_t out_len);
