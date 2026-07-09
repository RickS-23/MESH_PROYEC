#include "telemetry_service.h"

#include <math.h>
#include <stdbool.h>
#include <string.h>

#include "app_config.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mesh_service.h"

#define JSON_BUFFER_SIZE MESH_SERVICE_MAX_PAYLOAD

static const char *TAG = "telemetry_service";
static uint32_t s_seq;
static char s_last_leaf_json[JSON_BUFFER_SIZE];
static TickType_t s_last_leaf_tick;
static uint32_t s_prev_total_bytes;
static int64_t s_prev_throughput_ms;

static float estimate_range_m(int8_t rssi)
{
    if (rssi >= 0) {
        return 0.0f;
    }
    return powf(10.0f, (-59.0f - (float)rssi) / 20.0f);
}

static float packet_loss_pct(const mesh_service_stats_t *stats)
{
    uint32_t total_tx = stats->tx_ok + stats->tx_fail;
    if (total_tx == 0) {
        return 0.0f;
    }
    return ((float)stats->tx_fail * 100.0f) / (float)total_tx;
}

static float throughput_kbps(const mesh_service_stats_t *stats, int64_t now_ms)
{
    uint32_t total_bytes = stats->tx_bytes + stats->rx_bytes;
    if (s_prev_throughput_ms == 0) {
        s_prev_throughput_ms = now_ms;
        s_prev_total_bytes = total_bytes;
        return 0.0f;
    }

    int64_t delta_ms = now_ms - s_prev_throughput_ms;
    uint32_t delta_bytes = total_bytes >= s_prev_total_bytes ? total_bytes - s_prev_total_bytes : 0;
    s_prev_throughput_ms = now_ms;
    s_prev_total_bytes = total_bytes;

    if (delta_ms <= 0) {
        return 0.0f;
    }
    return ((float)delta_bytes * 8.0f) / (float)delta_ms;
}

static void copy_json_string(cJSON *dst, const cJSON *src, const char *key, const char *fallback)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(src, key);
    cJSON_AddStringToObject(dst, key, cJSON_IsString(item) && item->valuestring != NULL ? item->valuestring : fallback);
}

static void copy_json_number(cJSON *dst, const cJSON *src, const char *key, double fallback)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(src, key);
    cJSON_AddNumberToObject(dst, key, cJSON_IsNumber(item) ? item->valuedouble : fallback);
}

static void copy_json_bool(cJSON *dst, const cJSON *src, const char *key, bool fallback)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(src, key);
    cJSON_AddBoolToObject(dst, key, cJSON_IsBool(item) ? cJSON_IsTrue(item) : fallback);
}

static cJSON *create_compact_node_json(const cJSON *src, const char *fallback_role)
{
    if (!cJSON_IsObject(src)) {
        return NULL;
    }

    cJSON *node = cJSON_CreateObject();
    if (node == NULL) {
        return NULL;
    }

    copy_json_string(node, src, "node_id", "unknown");
    copy_json_string(node, src, "role", fallback_role);
    copy_json_string(node, src, "status", "unknown");
    copy_json_number(node, src, "seq", -1);
    copy_json_number(node, src, "timestamp_ms", 0);
    copy_json_number(node, src, "uptime_ms", 0);
    copy_json_number(node, src, "mesh_layer", -1);
    copy_json_string(node, src, "parent", "-");
    copy_json_string(node, src, "parent_role", "unknown");
    copy_json_bool(node, src, "connected", false);
    copy_json_bool(node, src, "root_reachable", false);
    copy_json_number(node, src, "node_count", 0);
    copy_json_number(node, src, "rssi_dbm", 0);
    copy_json_number(node, src, "latency_ms", 0);
    copy_json_number(node, src, "throughput_kbps", 0);
    copy_json_number(node, src, "packet_loss_pct", 0);
    copy_json_number(node, src, "range_m", 0);
    copy_json_number(node, src, "reconnection_time_ms", 0);
    copy_json_number(node, src, "tx_ok", 0);
    copy_json_number(node, src, "tx_fail", 0);
    copy_json_number(node, src, "rx_ok", 0);
    copy_json_number(node, src, "rx_drop", 0);
    copy_json_number(node, src, "rx_fail", 0);
    copy_json_number(node, src, "tx_bytes", 0);
    copy_json_number(node, src, "rx_bytes", 0);
    copy_json_number(node, src, "free_heap", 0);
    copy_json_number(node, src, "temperature_c", 0);
    copy_json_number(node, src, "pressure_hpa", 0);
    copy_json_number(node, src, "altitude_m", 0);
    copy_json_number(node, src, "voltage_v", 0);
    copy_json_number(node, src, "current_ma", 0);
    copy_json_number(node, src, "avg_current_ma", 0);
    copy_json_number(node, src, "power_mw", 0);
    copy_json_number(node, src, "i2c_device_count", 0);
    copy_json_string(node, src, "ina219", "no");
    copy_json_string(node, src, "bmp280", "no");

    return node;
}

static void add_common_fields(cJSON *root, const char *status)
{
    char parent[18] = "unknown";
    int8_t rssi = 0;
    const int64_t now_ms = esp_timer_get_time() / 1000;
    mesh_service_stats_t stats = {0};
    bool connected = mesh_service_is_connected();
    const char *parent_role = "unknown";

    if (mesh_service_parent_mac_string(parent, sizeof(parent)) != ESP_OK) {
        strlcpy(parent, app_config_role() == APP_NODE_ROLE_GATEWAY ? "root" : "disconnected", sizeof(parent));
    }
    if (mesh_service_rssi(&rssi) != ESP_OK) {
        rssi = 0;
    }
    mesh_service_stats_get(&stats);

    if (app_config_role() == APP_NODE_ROLE_GATEWAY) {
        parent_role = "root";
    } else if (app_config_role() == APP_NODE_ROLE_ROUTER) {
        parent_role = "gateway";
    } else if (app_config_role() == APP_NODE_ROLE_LEAF) {
        parent_role = "router";
    }

    cJSON_AddStringToObject(root, "project", app_config_project_name());
    cJSON_AddStringToObject(root, "node_id", app_config_node_id());
    cJSON_AddStringToObject(root, "role", app_config_role_name());
    cJSON_AddNumberToObject(root, "seq", s_seq++);
    cJSON_AddNumberToObject(root, "timestamp_ms", now_ms);
    cJSON_AddNumberToObject(root, "uptime_ms", xTaskGetTickCount() * portTICK_PERIOD_MS);
    cJSON_AddNumberToObject(root, "mesh_layer", mesh_service_layer());
    cJSON_AddStringToObject(root, "parent", parent);
    cJSON_AddStringToObject(root, "parent_role", parent_role);
    cJSON_AddBoolToObject(root, "connected", connected);
    cJSON_AddBoolToObject(root, "root_reachable", connected);
    cJSON_AddNumberToObject(root, "node_count", mesh_service_node_count());
    cJSON_AddNumberToObject(root, "latency_ms", 0);
    cJSON_AddNumberToObject(root, "rssi_dbm", rssi);
    cJSON_AddNumberToObject(root, "throughput_kbps", throughput_kbps(&stats, now_ms));
    cJSON_AddNumberToObject(root, "packet_loss_pct", packet_loss_pct(&stats));
    cJSON_AddNumberToObject(root, "range_m", estimate_range_m(rssi));
    cJSON_AddNumberToObject(root, "reconnection_time_ms", mesh_service_last_reconnection_time_ms());
    cJSON_AddNumberToObject(root, "tx_ok", stats.tx_ok);
    cJSON_AddNumberToObject(root, "tx_fail", stats.tx_fail);
    cJSON_AddNumberToObject(root, "rx_ok", stats.rx_ok);
    cJSON_AddNumberToObject(root, "rx_drop", stats.rx_drop);
    cJSON_AddNumberToObject(root, "rx_fail", stats.rx_fail);
    cJSON_AddNumberToObject(root, "tx_bytes", stats.tx_bytes);
    cJSON_AddNumberToObject(root, "rx_bytes", stats.rx_bytes);
    cJSON_AddNumberToObject(root, "free_heap", heap_caps_get_free_size(MALLOC_CAP_DEFAULT));
    cJSON_AddStringToObject(root, "status", connected ? (status != NULL ? status : "ok") : "disconnected");
}

esp_err_t telemetry_build_sensor_json(const sensor_sample_t *sample, const char *status, char *out_json, int out_len)
{
    if (sample == NULL || out_json == NULL || out_len <= 0) {
        return ESP_ERR_INVALID_ARG;
    }

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return ESP_ERR_NO_MEM;
    }

    add_common_fields(root, status);
    cJSON_AddNumberToObject(root, "temperature_c", sample->temperature_c);
    cJSON_AddNumberToObject(root, "pressure_hpa", sample->pressure_hpa);
    cJSON_AddNumberToObject(root, "altitude_m", sample->altitude_m);
    cJSON_AddNumberToObject(root, "voltage_v", sample->voltage_v);
    cJSON_AddNumberToObject(root, "current_ma", sample->current_ma);
    cJSON_AddNumberToObject(root, "avg_current_ma", sample->avg_current_ma);
    cJSON_AddNumberToObject(root, "power_mw", sample->power_mw);
    cJSON_AddNumberToObject(root, "i2c_device_count", sample->i2c_device_count);
    cJSON_AddStringToObject(root, "ina219", sample->ina219_detected ? "yes" : "no");
    cJSON_AddStringToObject(root, "bmp280", sample->bmp280_detected ? "yes" : "no");

    bool ok = cJSON_PrintPreallocated(root, out_json, out_len, false);
    cJSON_Delete(root);
    return ok ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t telemetry_build_router_bundle_json(const char *router_json, const char *leaf_json, char *out_json, int out_len)
{
    if (router_json == NULL || out_json == NULL || out_len <= 0) {
        return ESP_ERR_INVALID_ARG;
    }

    cJSON *root = cJSON_CreateObject();
    cJSON *router_src = cJSON_Parse(router_json);
    cJSON *leaf_src = leaf_json != NULL && strlen(leaf_json) > 0 ? cJSON_Parse(leaf_json) : NULL;
    cJSON *router = create_compact_node_json(router_src, "router");
    cJSON *leaf = create_compact_node_json(leaf_src, "leaf");
    if (root == NULL || router == NULL) {
        cJSON_Delete(root);
        cJSON_Delete(router_src);
        cJSON_Delete(leaf_src);
        cJSON_Delete(router);
        cJSON_Delete(leaf);
        return ESP_ERR_INVALID_ARG;
    }

    cJSON_AddStringToObject(root, "project", app_config_project_name());
    cJSON_AddStringToObject(root, "node_id", app_config_node_id());
    cJSON_AddStringToObject(root, "role", "router_bundle");
    cJSON_AddNumberToObject(root, "seq", s_seq++);
    cJSON_AddNumberToObject(root, "timestamp_ms", esp_timer_get_time() / 1000);
    cJSON_AddNumberToObject(root, "mesh_layer", mesh_service_layer());
    cJSON_AddItemToObject(root, "router", router);
    if (leaf != NULL) {
        cJSON_AddItemToObject(root, "leaf", leaf);
    } else {
        cJSON_AddStringToObject(root, "leaf_status", "waiting_leaf_data");
    }

    bool ok = cJSON_PrintPreallocated(root, out_json, out_len, false);
    cJSON_Delete(router_src);
    cJSON_Delete(leaf_src);
    cJSON_Delete(root);
    return ok ? ESP_OK : ESP_ERR_NO_MEM;
}

static void telemetry_leaf_task(void *arg)
{
    (void)arg;
    char json[JSON_BUFFER_SIZE] = {0};

    while (true) {
        sensor_sample_t sample = {0};
        sensor_service_read(&sample);
        if (telemetry_build_sensor_json(&sample, sample.valid ? "ok" : "sensor_warning", json, sizeof(json)) == ESP_OK) {
            mesh_service_validate_leaf_parent();
            mesh_service_send_to_router(json);
            ESP_LOGD(TAG, "leaf sent telemetry to router");
        }
        vTaskDelay(pdMS_TO_TICKS(app_config_sample_period_ms()));
    }
}

static void telemetry_router_rx_task(void *arg)
{
    (void)arg;
    mesh_packet_t packet = {0};

    while (true) {
        if (mesh_service_receive(&packet, 1000)) {
            strlcpy(s_last_leaf_json, packet.payload, sizeof(s_last_leaf_json));
            s_last_leaf_tick = xTaskGetTickCount();
            ESP_LOGD(TAG, "router received leaf payload");
        }
    }
}

static void telemetry_router_tx_task(void *arg)
{
    (void)arg;
    char router_json[JSON_BUFFER_SIZE] = {0};

    while (true) {
        sensor_sample_t sample = {0};
        sensor_service_read(&sample);
        const bool leaf_is_fresh = s_last_leaf_tick != 0 &&
                                   (xTaskGetTickCount() - s_last_leaf_tick) <=
                                       pdMS_TO_TICKS(app_config_sample_period_ms() * 4);
        const char *leaf_json = leaf_is_fresh ? s_last_leaf_json : NULL;
        esp_err_t sensor_err = telemetry_build_sensor_json(&sample, sample.valid ? "ok" : "sensor_warning", router_json, sizeof(router_json));

        if (sensor_err == ESP_OK) {
            esp_err_t send_err = mesh_service_send_to_gateway(router_json);
            if (send_err != ESP_OK) {
                ESP_LOGW(TAG, "router telemetry send failed: %s", esp_err_to_name(send_err));
            }

            if (leaf_json != NULL) {
                esp_err_t leaf_send_err = mesh_service_send_to_gateway(leaf_json);
                if (leaf_send_err != ESP_OK) {
                    ESP_LOGW(TAG, "leaf telemetry forward failed: %s", esp_err_to_name(leaf_send_err));
                }
            }

            ESP_LOGD(TAG, "router sent own telemetry and forwarded fresh leaf telemetry");
        } else {
            ESP_LOGW(TAG, "router telemetry build failed: %s", esp_err_to_name(sensor_err));
        }
        vTaskDelay(pdMS_TO_TICKS(app_config_sample_period_ms()));
    }
}

esp_err_t telemetry_service_start(void)
{
    if (app_config_role() == APP_NODE_ROLE_LEAF) {
        xTaskCreate(telemetry_leaf_task, "telemetry_leaf", 6144, NULL, 5, NULL);
    } else if (app_config_role() == APP_NODE_ROLE_ROUTER) {
        xTaskCreate(telemetry_router_rx_task, "telemetry_router_rx", 6144, NULL, 6, NULL);
        xTaskCreate(telemetry_router_tx_task, "telemetry_router_tx", 6144, NULL, 5, NULL);
    } else {
        ESP_LOGI(TAG, "gateway telemetry generation disabled; gateway consumes mesh packets");
    }
    return ESP_OK;
}
