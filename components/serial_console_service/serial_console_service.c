#include "serial_console_service.h"

#include <string.h>

#include "app_config.h"
#include "cJSON.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mesh_service.h"
#include "mqtt_service.h"

static const char *TAG = "serial_console";
#define GATEWAY_STALE_FACTOR 4

static mesh_packet_t s_serial_packet;
static char s_router_payload[MESH_SERVICE_MAX_PAYLOAD] = "{\"status\":\"waiting_router_data\"}";
static char s_leaf_payload[MESH_SERVICE_MAX_PAYLOAD] = "{\"status\":\"waiting_leaf_data\"}";
static uint32_t s_gateway_mqtt_seq;

static const char *role_flow_text(void)
{
    switch (app_config_role()) {
    case APP_NODE_ROLE_GATEWAY:
        return "ROUTER -> GATEWAY -> SERIAL/MQTT";
    case APP_NODE_ROLE_ROUTER:
        return "LEAF -> ROUTER -> GATEWAY";
    case APP_NODE_ROLE_LEAF:
        return "LEAF -> ROUTER";
    default:
        return "unknown";
    }
}

static const char *json_string_or(const cJSON *object, const char *key, const char *fallback)
{
    const cJSON *item = object != NULL ? cJSON_GetObjectItemCaseSensitive(object, key) : NULL;
    return cJSON_IsString(item) && item->valuestring != NULL ? item->valuestring : fallback;
}

static int json_int_or(const cJSON *object, const char *key, int fallback)
{
    const cJSON *item = object != NULL ? cJSON_GetObjectItemCaseSensitive(object, key) : NULL;
    return cJSON_IsNumber(item) ? item->valueint : fallback;
}

static double json_double_or(const cJSON *object, const char *key, double fallback)
{
    const cJSON *item = object != NULL ? cJSON_GetObjectItemCaseSensitive(object, key) : NULL;
    return cJSON_IsNumber(item) ? item->valuedouble : fallback;
}

static bool json_has_string_value(const cJSON *object, const char *key, const char *value)
{
    const cJSON *item = object != NULL ? cJSON_GetObjectItemCaseSensitive(object, key) : NULL;
    return cJSON_IsString(item) && item->valuestring != NULL && strcmp(item->valuestring, value) == 0;
}

static const char *mqtt_parent_or(const cJSON *node_json)
{
    const char *role = json_string_or(node_json, "role", "");
    if (strcmp(role, "router") == 0) {
        return "gateway";
    }
    if (strcmp(role, "leaf") == 0) {
        return "node1";
    }
    if (strcmp(role, "gateway") == 0 || strcmp(role, "root") == 0) {
        return "none";
    }

    const char *parent_role = json_string_or(node_json, "parent_role", "");
    if (strcmp(parent_role, "gateway") == 0 || strcmp(parent_role, "router") == 0) {
        return parent_role;
    }
    return json_string_or(node_json, "parent", "-");
}

static const char *mqtt_node_id_for_role(const char *role)
{
    if (strcmp(role, "gateway") == 0 || strcmp(role, "root") == 0) {
        return "gateway";
    }
    if (strcmp(role, "router") == 0) {
        return "node1";
    }
    if (strcmp(role, "leaf") == 0) {
        return "node2";
    }
    return "unknown";
}

static const char *mqtt_role_for_role(const char *role)
{
    if (strcmp(role, "gateway") == 0 || strcmp(role, "root") == 0) {
        return "root";
    }
    if (strcmp(role, "router") == 0) {
        return "router";
    }
    if (strcmp(role, "leaf") == 0) {
        return "leaf";
    }
    return "unknown";
}

static const char *mqtt_topic_for_node_id(const char *node_id)
{
    if (strcmp(node_id, "gateway") == 0) {
        return "iotmesh/gateway/telemetry";
    }
    if (strcmp(node_id, "node1") == 0) {
        return "iotmesh/node1/telemetry";
    }
    if (strcmp(node_id, "node2") == 0) {
        return "iotmesh/node2/telemetry";
    }
    return "iotmesh/unknown/telemetry";
}

static esp_err_t build_mqtt_telemetry_json(const cJSON *node_json, char *out_json, size_t out_len, const char **out_topic)
{
    if (!cJSON_IsObject(node_json) || out_json == NULL || out_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    const char *source_role = json_string_or(node_json, "role", "unknown");
    const char *node_id = mqtt_node_id_for_role(source_role);
    const char *mqtt_role = mqtt_role_for_role(source_role);

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return ESP_ERR_NO_MEM;
    }

    cJSON_AddStringToObject(root, "project", app_config_project_name());
    cJSON_AddStringToObject(root, "node_id", node_id);
    cJSON_AddStringToObject(root, "role", mqtt_role);
    cJSON_AddNumberToObject(root, "seq", json_int_or(node_json, "seq", 0));
    cJSON_AddNumberToObject(root, "timestamp_ms", json_double_or(node_json, "timestamp_ms", 0));
    cJSON_AddNumberToObject(root, "mesh_layer", json_int_or(node_json, "mesh_layer", -1));
    cJSON_AddStringToObject(root, "parent", mqtt_parent_or(node_json));
    cJSON_AddNumberToObject(root, "latency_ms", json_double_or(node_json, "latency_ms", 0));
    cJSON_AddNumberToObject(root, "rssi_dbm", json_double_or(node_json, "rssi_dbm", 0));
    cJSON_AddNumberToObject(root, "throughput_kbps", json_double_or(node_json, "throughput_kbps", 0));
    cJSON_AddNumberToObject(root, "packet_loss_pct", json_double_or(node_json, "packet_loss_pct", 0));
    cJSON_AddNumberToObject(root, "range_m", json_double_or(node_json, "range_m", 0));
    cJSON_AddNumberToObject(root, "reconnection_time_ms", json_double_or(node_json, "reconnection_time_ms", 0));
    cJSON_AddNumberToObject(root, "temperature_c", json_double_or(node_json, "temperature_c", 0));
    cJSON_AddNumberToObject(root, "pressure_hpa", json_double_or(node_json, "pressure_hpa", 0));
    cJSON_AddNumberToObject(root, "current_ma", json_double_or(node_json, "current_ma", 0));
    cJSON_AddNumberToObject(root, "avg_current_ma", json_double_or(node_json, "avg_current_ma", 0));
    cJSON_AddNumberToObject(root, "power_mw", json_double_or(node_json, "power_mw", 0));
    cJSON_AddStringToObject(root, "status", json_string_or(node_json, "status", "unknown"));

    bool ok = cJSON_PrintPreallocated(root, out_json, out_len, false);
    cJSON_Delete(root);
    if (ok && out_topic != NULL) {
        *out_topic = mqtt_topic_for_node_id(node_id);
    }
    return ok ? ESP_OK : ESP_ERR_NO_MEM;
}

static void publish_mqtt_telemetry_node(const cJSON *node_json)
{
    char mqtt_payload[MESH_SERVICE_MAX_PAYLOAD] = {0};
    const char *topic = NULL;
    esp_err_t err = build_mqtt_telemetry_json(node_json, mqtt_payload, sizeof(mqtt_payload), &topic);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "MQTT JSON conversion failed: %s", esp_err_to_name(err));
        return;
    }

    err = mqtt_service_publish_to(topic, mqtt_payload);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "MQTT publish failed: %s", esp_err_to_name(err));
    }
}

static void publish_gateway_mqtt_payload(const cJSON *root)
{
    if (!cJSON_IsObject(root)) {
        return;
    }

    if (json_has_string_value(root, "role", "router_bundle")) {
        const cJSON *router = cJSON_GetObjectItemCaseSensitive(root, "router");
        const cJSON *leaf = cJSON_GetObjectItemCaseSensitive(root, "leaf");
        publish_mqtt_telemetry_node(router);
        if (cJSON_IsObject(leaf)) {
            publish_mqtt_telemetry_node(leaf);
        }
        return;
    }

    publish_mqtt_telemetry_node(root);
}

static void publish_gateway_mqtt_status(const char *parent, int8_t rssi)
{
    mesh_service_stats_t stats = {0};
    mesh_service_stats_get(&stats);

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return;
    }

    cJSON_AddStringToObject(root, "role", "gateway");
    cJSON_AddNumberToObject(root, "seq", s_gateway_mqtt_seq++);
    cJSON_AddNumberToObject(root, "timestamp_ms", esp_timer_get_time() / 1000);
    cJSON_AddNumberToObject(root, "mesh_layer", mesh_service_layer());
    cJSON_AddStringToObject(root, "parent", parent != NULL ? parent : "-");
    cJSON_AddNumberToObject(root, "latency_ms", 0);
    cJSON_AddNumberToObject(root, "rssi_dbm", rssi);
    cJSON_AddNumberToObject(root, "throughput_kbps", 0);
    cJSON_AddNumberToObject(root, "packet_loss_pct", 0);
    cJSON_AddNumberToObject(root, "range_m", 0);
    cJSON_AddNumberToObject(root, "reconnection_time_ms", mesh_service_last_reconnection_time_ms());
    cJSON_AddNumberToObject(root, "temperature_c", 0);
    cJSON_AddNumberToObject(root, "pressure_hpa", 0);
    cJSON_AddNumberToObject(root, "current_ma", 0);
    cJSON_AddNumberToObject(root, "avg_current_ma", 0);
    cJSON_AddNumberToObject(root, "power_mw", 0);
    cJSON_AddStringToObject(root, "status", mesh_service_layer() > 0 ? "ok" : "starting");

    publish_mqtt_telemetry_node(root);
    cJSON_Delete(root);
}

static void print_gateway_table_row(const char *node,
                                    const char *role,
                                    const char *status,
                                    int layer,
                                    const char *parent,
                                    int rssi,
                                    double temp,
                                    double volt,
                                    double curr,
                                    double power,
                                    int i2c_count,
                                    const char *ina219,
                                    const char *bmp280,
                                    double packet_loss,
                                    double throughput,
                                    int uptime_s,
                                    int heap_kb,
                                    int seq)
{
    printf("| %-15s | %-11s | %-15s | %5d | %-17s | %5d | %7.2f | %7.2f | %8.1f | %8.1f | %3d | %-6s | %-6s | %5.1f | %6.1f | %5d | %7d | %4d |\n",
           node, role, status, layer, parent, rssi, temp, volt, curr, power, i2c_count, ina219, bmp280,
           packet_loss, throughput, uptime_s, heap_kb, seq);
}

static void print_gateway_node_row_from_json(const char *fallback_node,
                                             const char *fallback_role,
                                             const cJSON *node_json,
                                             const char *missing_status)
{
    if (!cJSON_IsObject(node_json)) {
        print_gateway_table_row(fallback_node, fallback_role, missing_status, -1, "-", 0, 0, 0, 0, 0, 0, "no", "no", 0, 0, 0, 0, -1);
        return;
    }

    print_gateway_table_row(json_string_or(node_json, "node_id", fallback_node),
                            json_string_or(node_json, "role", fallback_role),
                            json_string_or(node_json, "status", "unknown"),
                            json_int_or(node_json, "mesh_layer", -1),
                            json_string_or(node_json, "parent", "-"),
                            json_int_or(node_json, "rssi_dbm", 0),
                            json_double_or(node_json, "temperature_c", 0),
                            json_double_or(node_json, "voltage_v", 0),
                            json_double_or(node_json, "current_ma", 0),
                            json_double_or(node_json, "power_mw", 0),
                            json_int_or(node_json, "i2c_device_count", 0),
                            json_string_or(node_json, "ina219", "no"),
                            json_string_or(node_json, "bmp280", "no"),
                            json_double_or(node_json, "packet_loss_pct", 0),
                            json_double_or(node_json, "throughput_kbps", 0),
                            json_int_or(node_json, "uptime_ms", 0) / 1000,
                            json_int_or(node_json, "free_heap", 0) / 1024,
                            json_int_or(node_json, "seq", -1));
}

static void print_gateway_nodes_table(const char *router_payload,
                                      const char *leaf_payload,
                                      const char *gateway_parent,
                                      int gateway_rssi,
                                      uint32_t router_age_ms,
                                      uint32_t leaf_age_ms)
{
    const uint32_t stale_ms = app_config_sample_period_ms() * GATEWAY_STALE_FACTOR;
    const bool router_is_fresh = router_age_ms <= stale_ms;
    const bool leaf_is_fresh = leaf_age_ms <= stale_ms;
    cJSON *router_root = router_is_fresh ? cJSON_Parse(router_payload) : NULL;
    cJSON *leaf_root = leaf_is_fresh ? cJSON_Parse(leaf_payload) : NULL;
    const cJSON *router = NULL;
    const cJSON *leaf = NULL;

    if (cJSON_IsObject(router_root) && strcmp(json_string_or(router_root, "role", ""), "router_bundle") == 0) {
        router = cJSON_GetObjectItemCaseSensitive(router_root, "router");
        leaf = cJSON_GetObjectItemCaseSensitive(router_root, "leaf");
    } else {
        router = router_root;
        leaf = leaf_root;
    }

    printf("\nNODES\n");
    printf("router_rx_ms: %lu leaf_rx_ms: %lu\n", (unsigned long)router_age_ms, (unsigned long)leaf_age_ms);
    printf("+-----------------+-------------+-----------------+-------+-------------------+-------+---------+---------+----------+----------+-----+--------+--------+-------+--------+-------+---------+------+\n");
    printf("| node            | role        | status          | layer | parent            | rssi  | temp C  | volt V  | curr mA  | power mW | i2c | ina219 | bmp280 | loss%% | kbps   | up_s  | heap KB | seq  |\n");
    printf("+-----------------+-------------+-----------------+-------+-------------------+-------+---------+---------+----------+----------+-----+--------+--------+-------+--------+-------+---------+------+\n");
    print_gateway_table_row(app_config_node_id(),
                            app_config_role_name(),
                            mesh_service_layer() > 0 ? "online" : "starting",
                            mesh_service_layer(),
                            gateway_parent,
                            gateway_rssi,
                            0,
                            0,
                            0,
                            0,
                            0,
                            "n/a",
                            "n/a",
                            0,
                            0,
                            (int)((xTaskGetTickCount() * portTICK_PERIOD_MS) / 1000),
                            (int)(heap_caps_get_free_size(MALLOC_CAP_DEFAULT) / 1024),
                            -1);
    print_gateway_node_row_from_json("router-esp32", "router", router, router_is_fresh ? "waiting" : "disconnected");
    if (cJSON_IsObject(leaf)) {
        print_gateway_node_row_from_json("leaf-esp32", "leaf", leaf, "disconnected");
    } else {
        print_gateway_table_row("leaf-esp32",
                                "leaf",
                                leaf_is_fresh ? "waiting" : "disconnected",
                                -1,
                                "-",
                                0,
                                0,
                                0,
                                0,
                                0,
                                0,
                                "no",
                                "no",
                                0,
                                0,
                                0,
                                0,
                                -1);
    }
    printf("+-----------------+-------------+-----------------+-------+-------------------+-------+---------+---------+----------+----------+-----+--------+--------+-------+--------+-------+---------+------+\n");

    cJSON_Delete(router_root);
    cJSON_Delete(leaf_root);
}

static void print_status_panel(const char *router_payload,
                               const char *leaf_payload,
                               uint32_t router_age_ms,
                               uint32_t leaf_age_ms)
{
    char parent[18] = "none";
    uint8_t parent_mac[6] = {0};
    bool has_parent = false;
    int8_t rssi = 0;
    mesh_service_stats_t stats = {0};

    if (mesh_service_parent_mac(parent_mac) == ESP_OK) {
        has_parent = true;
        app_config_format_mac(parent_mac, parent, sizeof(parent));
    } else {
        strlcpy(parent, "disconnected", sizeof(parent));
    }
    if (mesh_service_rssi(&rssi) != ESP_OK) {
        rssi = 0;
    }
    mesh_service_stats_get(&stats);

    printf("\n========== %s | %s ==========\n", app_config_node_id(), app_config_role_name());
    printf("flow      : %s\n", role_flow_text());
    printf("uptime_ms : %lu\n", (unsigned long)(xTaskGetTickCount() * portTICK_PERIOD_MS));
    printf("mesh      : layer=%d nodes=%d parent=%s rssi=%d dBm\n",
           mesh_service_layer(), mesh_service_node_count(), parent, rssi);
    printf("traffic   : tx_ok=%lu tx_fail=%lu rx_ok=%lu rx_drop=%lu rx_fail=%lu\n",
           (unsigned long)stats.tx_ok,
           (unsigned long)stats.tx_fail,
           (unsigned long)stats.rx_ok,
           (unsigned long)stats.rx_drop,
           (unsigned long)stats.rx_fail);
    printf("memory    : free_heap=%lu bytes\n",
           (unsigned long)heap_caps_get_free_size(MALLOC_CAP_DEFAULT));

    if (app_config_role() == APP_NODE_ROLE_GATEWAY) {
        printf("mqtt      : enabled=%s connected=%s\n",
               app_config_mqtt_enabled() ? "true" : "false",
               mqtt_service_is_connected() ? "true" : "false");
        publish_gateway_mqtt_status(parent, rssi);
        print_gateway_nodes_table(router_payload, leaf_payload, parent, rssi, router_age_ms, leaf_age_ms);
    } else if (app_config_role() == APP_NODE_ROLE_ROUTER) {
        printf("role_note : recibe leaf, agrega datos propios y reenvia al gateway\n");
    } else if (app_config_role() == APP_NODE_ROLE_LEAF) {
        uint8_t expected_router[6] = {0};
        char expected_router_text[18] = "not_configured";
        const char *path_status = "parent_fallback";

        if (app_config_expected_router_mac(expected_router) == ESP_OK &&
            !app_config_mac_is_zero(expected_router)) {
            app_config_format_mac(expected_router, expected_router_text, sizeof(expected_router_text));
            if (!has_parent) {
                path_status = "disconnected";
            } else if (memcmp(parent_mac, expected_router, sizeof(parent_mac)) == 0) {
                path_status = "parent_is_router";
            } else {
                path_status = "target_router";
            }
        }

        printf("path      : target_router=%s status=%s\n", expected_router_text, path_status);
        printf("role_note : envia telemetria hacia el router esperado\n");
    }
    printf("========================================\n");
}

static void serial_console_task(void *arg)
{
    (void)arg;
    TickType_t last_router_rx_tick = 0;
    TickType_t last_leaf_rx_tick = 0;

    while (true) {
        if (app_config_role() == APP_NODE_ROLE_GATEWAY) {
            while (mesh_service_receive(&s_serial_packet, 0)) {
                cJSON *root = cJSON_Parse(s_serial_packet.payload);
                const char *role = json_string_or(root, "role", "");
                if (strcmp(role, "router_bundle") == 0) {
                    strlcpy(s_router_payload, s_serial_packet.payload, sizeof(s_router_payload));
                    last_router_rx_tick = xTaskGetTickCount();
                    last_leaf_rx_tick = xTaskGetTickCount();
                } else if (strcmp(role, "router") == 0) {
                    strlcpy(s_router_payload, s_serial_packet.payload, sizeof(s_router_payload));
                    last_router_rx_tick = xTaskGetTickCount();
                } else if (strcmp(role, "leaf") == 0) {
                    strlcpy(s_leaf_payload, s_serial_packet.payload, sizeof(s_leaf_payload));
                    last_leaf_rx_tick = xTaskGetTickCount();
                } else {
                    ESP_LOGW(TAG, "gateway received unknown telemetry role=%s", role);
                }
                publish_gateway_mqtt_payload(root);
                cJSON_Delete(root);
            }
        }

        uint32_t router_age_ms = UINT32_MAX;
        uint32_t leaf_age_ms = UINT32_MAX;
        if (last_router_rx_tick != 0) {
            router_age_ms = (uint32_t)((xTaskGetTickCount() - last_router_rx_tick) * portTICK_PERIOD_MS);
        }
        if (last_leaf_rx_tick != 0) {
            leaf_age_ms = (uint32_t)((xTaskGetTickCount() - last_leaf_rx_tick) * portTICK_PERIOD_MS);
        }
        print_status_panel(s_router_payload, s_leaf_payload, router_age_ms, leaf_age_ms);

        vTaskDelay(pdMS_TO_TICKS(app_config_sample_period_ms()));
    }
}

esp_err_t serial_console_service_start(void)
{
    xTaskCreate(serial_console_task, "serial_console", 6144, NULL, 4, NULL);
    ESP_LOGI(TAG, "serial dashboard enabled for %s", app_config_role_name());
    return ESP_OK;
}
