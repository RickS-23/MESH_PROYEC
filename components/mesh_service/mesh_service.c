#include "mesh_service.h"

#include <string.h>

#include "app_config.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_mesh_internal.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define ROOT_HAS_IP_BIT BIT0

static const char *TAG = "mesh_service";
static QueueHandle_t s_rx_queue;
static EventGroupHandle_t s_root_event_group;
static esp_netif_t *s_mesh_netif_sta;
static uint8_t s_expected_router_mac[6];
static mesh_service_stats_t s_stats;
static bool s_leaf_disconnect_pending;
static bool s_parent_connected;
static bool s_root_has_ip;
static esp_netif_ip_info_t s_root_ip_info;
static int64_t s_disconnected_since_ms;
static uint32_t s_last_reconnection_time_ms;

static void expected_router_ap_mac(uint8_t out_mac[6])
{
    memcpy(out_mac, s_expected_router_mac, 6);
    out_mac[5]++;
}

static bool mac_matches_expected_router_or_ap(const uint8_t mac[6])
{
    if (mac == NULL || app_config_mac_is_zero(s_expected_router_mac)) {
        return false;
    }

    uint8_t expected_router_ap[6] = {0};
    expected_router_ap_mac(expected_router_ap);

    return memcmp(mac, s_expected_router_mac, 6) == 0 ||
           memcmp(mac, expected_router_ap, 6) == 0;
}

static void leaf_disconnect_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(600));
    ESP_LOGW(TAG, "leaf disconnects from non-router parent to keep searching");
    esp_err_t err = esp_mesh_disconnect();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "leaf mesh disconnect failed: %s", esp_err_to_name(err));
    }
    s_leaf_disconnect_pending = false;
    vTaskDelete(NULL);
}

static void leaf_schedule_disconnect(void)
{
    if (s_leaf_disconnect_pending) {
        return;
    }
    s_leaf_disconnect_pending = true;
    xTaskCreate(leaf_disconnect_task, "leaf_disconnect", 3072, NULL, 7, NULL);
}

static void leaf_start_parent_scan(void)
{
    wifi_scan_config_t scan_config = {
        .channel = app_config_mesh_channel(),
        .show_hidden = true,
        .scan_type = WIFI_SCAN_TYPE_PASSIVE,
    };

    esp_wifi_scan_stop();
    esp_err_t err = esp_wifi_scan_start(&scan_config, false);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "leaf parent scan start failed: %s", esp_err_to_name(err));
    }
}

static void leaf_handle_scan_done(int ap_count)
{
    if (app_config_role() != APP_NODE_ROLE_LEAF || app_config_mac_is_zero(s_expected_router_mac)) {
        return;
    }

    uint8_t expected_ap[6] = {0};
    uint8_t mesh_id[6] = {0};
    expected_router_ap_mac(expected_ap);
    if (app_config_mesh_id(mesh_id) != ESP_OK) {
        ESP_LOGW(TAG, "leaf manual parent scan skipped: invalid mesh id");
        return;
    }

    bool parent_found = false;
    wifi_ap_record_t parent_record = {0};
    mesh_assoc_t parent_assoc = {0};

    for (int i = 0; i < ap_count; ++i) {
        int ie_len = 0;
        mesh_assoc_t assoc = {0};
        wifi_ap_record_t record = {0};

        esp_mesh_scan_get_ap_ie_len(&ie_len);
        if (esp_mesh_scan_get_ap_record(&record, &assoc) != ESP_OK) {
            continue;
        }

        if (ie_len != sizeof(assoc) ||
            memcmp(record.bssid, expected_ap, 6) != 0 ||
            memcmp(assoc.mesh_id, mesh_id, 6) != 0) {
            continue;
        }

        if (assoc.assoc >= assoc.assoc_cap) {
            char mac_text[18] = {0};
            app_config_format_mac(record.bssid, mac_text, sizeof(mac_text));
            ESP_LOGW(TAG, "router parent %s is full assoc=%u/%u",
                     mac_text,
                     (unsigned)assoc.assoc,
                     (unsigned)assoc.assoc_cap);
            break;
        }

        parent_found = true;
        parent_record = record;
        parent_assoc = assoc;
        break;
    }

    esp_mesh_flush_scan_result();

    if (!parent_found) {
        char mac_text[18] = {0};
        app_config_format_mac(expected_ap, mac_text, sizeof(mac_text));
        ESP_LOGW(TAG, "leaf did not find router AP %s; rescanning", mac_text);
        leaf_start_parent_scan();
        return;
    }

    wifi_config_t parent = {0};
    parent.sta.channel = parent_record.primary;
    parent.sta.bssid_set = true;
    memcpy(parent.sta.ssid, parent_record.ssid, sizeof(parent_record.ssid));
    memcpy(parent.sta.bssid, parent_record.bssid, sizeof(parent.sta.bssid));
    if (parent_record.authmode != WIFI_AUTH_OPEN) {
        memcpy(parent.sta.password, "meshpass", strlen("meshpass"));
    }

    esp_err_t err = esp_mesh_set_ap_authmode(parent_record.authmode);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "leaf set AP authmode failed: %s", esp_err_to_name(err));
    }

    mesh_addr_t parent_mesh_id = {0};
    memcpy(parent_mesh_id.addr, parent_assoc.mesh_id, sizeof(parent_mesh_id.addr));
    const int manual_layer = parent_assoc.layer + 1;
    char mac_text[18] = {0};
    app_config_format_mac(parent_record.bssid, mac_text, sizeof(mac_text));
    ESP_LOGW(TAG, "leaf pins parent router AP=%s layer=%d rssi=%d",
             mac_text,
             manual_layer,
             parent_record.rssi);
    err = esp_mesh_set_parent(&parent, &parent_mesh_id, MESH_LEAF, manual_layer);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "leaf set manual parent failed: %s", esp_err_to_name(err));
        leaf_start_parent_scan();
    }
}

static void mesh_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_base;

    switch (event_id) {
    case MESH_EVENT_STARTED:
        ESP_LOGI(TAG, "mesh started");
        if (app_config_role() == APP_NODE_ROLE_LEAF && !app_config_mac_is_zero(s_expected_router_mac)) {
            ESP_ERROR_CHECK(esp_mesh_set_self_organized(false, false));
            leaf_start_parent_scan();
        }
        break;
    case MESH_EVENT_STOPPED:
        ESP_LOGW(TAG, "mesh stopped");
        break;
    case MESH_EVENT_PARENT_CONNECTED:
        ESP_LOGI(TAG, "parent connected, layer=%d", esp_mesh_get_layer());
        s_parent_connected = true;
        if (app_config_role() == APP_NODE_ROLE_GATEWAY) {
            esp_err_t dhcp_err = esp_netif_dhcpc_start(s_mesh_netif_sta);
            if (dhcp_err == ESP_OK) {
                ESP_LOGI(TAG, "root DHCP client started");
            } else if (dhcp_err == ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED) {
                ESP_LOGI(TAG, "root DHCP client already started");
            } else {
                ESP_LOGW(TAG, "root DHCP client start failed: %s", esp_err_to_name(dhcp_err));
            }
        }
        if (s_disconnected_since_ms > 0) {
            int64_t now_ms = esp_timer_get_time() / 1000;
            s_last_reconnection_time_ms = (uint32_t)(now_ms - s_disconnected_since_ms);
            s_disconnected_since_ms = 0;
        }
        mesh_service_validate_leaf_parent();
        break;
    case MESH_EVENT_PARENT_DISCONNECTED:
        ESP_LOGW(TAG, "parent disconnected");
        s_parent_connected = false;
        s_disconnected_since_ms = esp_timer_get_time() / 1000;
        if (app_config_role() == APP_NODE_ROLE_GATEWAY) {
            s_root_has_ip = false;
            if (s_root_event_group != NULL) {
                xEventGroupClearBits(s_root_event_group, ROOT_HAS_IP_BIT);
            }
            esp_mesh_post_toDS_state(false);
            if (s_mesh_netif_sta != NULL) {
                esp_err_t dhcp_err = esp_netif_dhcpc_stop(s_mesh_netif_sta);
                if (dhcp_err != ESP_OK && dhcp_err != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) {
                    ESP_LOGW(TAG, "root DHCP client stop failed: %s", esp_err_to_name(dhcp_err));
                }
            }
        }
        if (app_config_role() == APP_NODE_ROLE_LEAF && !app_config_mac_is_zero(s_expected_router_mac)) {
            leaf_start_parent_scan();
        }
        break;
    case MESH_EVENT_TODS_STATE: {
        mesh_event_toDS_state_t *toDS = (mesh_event_toDS_state_t *)event_data;
        mesh_event_toDS_state_t state = toDS != NULL ? *toDS : MESH_TODS_UNREACHABLE;
        ESP_LOGI(TAG, "mesh toDS state=%s", state == MESH_TODS_REACHABLE ? "reachable" : "unreachable");
        break;
    }
    case MESH_EVENT_ROOT_FIXED:
        ESP_LOGI(TAG, "root fixed");
        break;
    case MESH_EVENT_SCAN_DONE: {
        mesh_event_scan_done_t *scan_done = (mesh_event_scan_done_t *)event_data;
        leaf_handle_scan_done(scan_done != NULL ? scan_done->number : 0);
        break;
    }
    default:
        ESP_LOGD(TAG, "mesh event=%ld", event_id);
        break;
    }
}

static void root_ip_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_base;

    if (app_config_role() != APP_NODE_ROLE_GATEWAY) {
        return;
    }

    if (event_id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = (const ip_event_got_ip_t *)event_data;
        if (event != NULL) {
            s_root_ip_info = event->ip_info;
            ESP_LOGI(TAG, "root got IP ip=" IPSTR " gateway=" IPSTR " netmask=" IPSTR,
                     IP2STR(&s_root_ip_info.ip),
                     IP2STR(&s_root_ip_info.gw),
                     IP2STR(&s_root_ip_info.netmask));
        } else {
            memset(&s_root_ip_info, 0, sizeof(s_root_ip_info));
            ESP_LOGI(TAG, "root got IP");
        }
        s_root_has_ip = true;
        if (s_root_event_group != NULL) {
            xEventGroupSetBits(s_root_event_group, ROOT_HAS_IP_BIT);
        }
        esp_mesh_post_toDS_state(true);
    } else if (event_id == IP_EVENT_STA_LOST_IP) {
        ESP_LOGW(TAG, "root lost IP");
        s_root_has_ip = false;
        memset(&s_root_ip_info, 0, sizeof(s_root_ip_info));
        if (s_root_event_group != NULL) {
            xEventGroupClearBits(s_root_event_group, ROOT_HAS_IP_BIT);
        }
        esp_mesh_post_toDS_state(false);
    }
}

static void mesh_rx_task(void *arg)
{
    (void)arg;
    uint8_t buffer[MESH_SERVICE_MAX_PAYLOAD] = {0};

    while (true) {
        mesh_packet_t packet = {0};
        mesh_data_t data = {
            .data = buffer,
            .size = sizeof(buffer) - 1,
        };

        esp_err_t err = esp_mesh_recv(&packet.from, &data, portMAX_DELAY, &packet.flag, NULL, 0);
        if (err != ESP_OK) {
            s_stats.rx_fail++;
            ESP_LOGW(TAG, "mesh recv failed: %s", esp_err_to_name(err));
            continue;
        }

        s_stats.rx_ok++;
        s_stats.rx_bytes += data.size;
        packet.size = data.size < MESH_SERVICE_MAX_PAYLOAD ? data.size : MESH_SERVICE_MAX_PAYLOAD - 1;
        memcpy(packet.payload, data.data, packet.size);
        packet.payload[packet.size] = '\0';

        if (s_rx_queue != NULL && xQueueSend(s_rx_queue, &packet, 0) != pdTRUE) {
            s_stats.rx_drop++;
            ESP_LOGW(TAG, "rx queue full, dropping packet");
        }
    }
}

static esp_err_t mesh_send_to_mac_or_root(const uint8_t *dest_mac, const char *payload)
{
    if (payload == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    mesh_addr_t dest = {0};
    mesh_addr_t *dest_ptr = NULL;
    if (dest_mac != NULL && !app_config_mac_is_zero(dest_mac)) {
        memcpy(dest.addr, dest_mac, 6);
        dest_ptr = &dest;
    }

    mesh_data_t data = {
        .data = (uint8_t *)payload,
        .size = strlen(payload) + 1,
        .proto = MESH_PROTO_BIN,
        .tos = MESH_TOS_P2P,
    };

    esp_err_t err = esp_mesh_send(dest_ptr, &data, MESH_DATA_P2P, NULL, 0);
    if (err != ESP_OK) {
        s_stats.tx_fail++;
        ESP_LOGW(TAG, "mesh send failed: %s", esp_err_to_name(err));
    } else {
        s_stats.tx_ok++;
        s_stats.tx_bytes += data.size;
    }
    return err;
}

esp_err_t mesh_service_init(void)
{
    esp_log_level_set("wifi", ESP_LOG_WARN);
    esp_log_level_set("mesh", ESP_LOG_WARN);
    esp_log_level_set("i2c", ESP_LOG_ERROR);
    esp_log_level_set("esp_netif_lwip", ESP_LOG_WARN);

    s_rx_queue = xQueueCreate(12, sizeof(mesh_packet_t));
    if (s_rx_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }
    s_root_event_group = xEventGroupCreate();
    if (s_root_event_group == NULL) {
        return ESP_ERR_NO_MEM;
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_netif_create_default_wifi_mesh_netifs(&s_mesh_netif_sta, NULL));

    wifi_init_config_t wifi_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wifi_cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_FLASH));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

    ESP_ERROR_CHECK(esp_mesh_init());
    ESP_ERROR_CHECK(esp_event_handler_register(MESH_EVENT, ESP_EVENT_ANY_ID, &mesh_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &root_ip_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, &root_ip_event_handler, NULL));

    mesh_cfg_t cfg = MESH_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(app_config_mesh_id(cfg.mesh_id.addr));
    cfg.channel = app_config_mesh_channel();
    cfg.router.ssid_len = strlen(app_config_wifi_ssid());
    memcpy((uint8_t *)cfg.router.ssid, app_config_wifi_ssid(), cfg.router.ssid_len);
    memcpy((uint8_t *)cfg.router.password, app_config_wifi_password(), strlen(app_config_wifi_password()));
    cfg.mesh_ap.max_connection = app_config_role() == APP_NODE_ROLE_GATEWAY ? 2 : 6;
    memcpy((uint8_t *)cfg.mesh_ap.password, "meshpass", strlen("meshpass"));

    ESP_ERROR_CHECK(esp_mesh_set_config(&cfg));

    if (app_config_role() == APP_NODE_ROLE_GATEWAY) {
        ESP_ERROR_CHECK(esp_mesh_set_type(MESH_ROOT));
    } else if (app_config_role() == APP_NODE_ROLE_LEAF) {
        ESP_ERROR_CHECK(esp_mesh_set_type(MESH_LEAF));
    } else {
        ESP_ERROR_CHECK(esp_mesh_set_type(MESH_IDLE));
    }

    ESP_ERROR_CHECK(app_config_expected_router_mac(s_expected_router_mac));
    if (app_config_role() == APP_NODE_ROLE_LEAF) {
        ESP_LOGI(TAG, "leaf waits briefly so router can attach to root first");
        vTaskDelay(pdMS_TO_TICKS(6000));
    }
    ESP_ERROR_CHECK(esp_mesh_start());

    if (app_config_role() != APP_NODE_ROLE_LEAF) {
        xTaskCreate(mesh_rx_task, "mesh_rx_task", 4096, NULL, 8, NULL);
    }

    ESP_LOGI(TAG, "mesh configured role=%s channel=%u ssid=%s", app_config_role_name(), app_config_mesh_channel(), app_config_wifi_ssid());
    return ESP_OK;
}

esp_err_t mesh_service_send_to_router(const char *payload)
{
    if (!app_config_mac_is_zero(s_expected_router_mac)) {
        return mesh_send_to_mac_or_root(s_expected_router_mac, payload);
    }

    uint8_t parent_mac[6] = {0};
    esp_err_t err = mesh_service_parent_mac(parent_mac);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "router MAC is not configured and parent is unavailable; leaf packet not sent");
        return err;
    }

    ESP_LOGW(TAG, "router expected MAC is not configured; leaf sends to current parent as fallback");
    return mesh_send_to_mac_or_root(parent_mac, payload);
}

esp_err_t mesh_service_send_to_gateway(const char *payload)
{
    return mesh_send_to_mac_or_root(NULL, payload);
}

bool mesh_service_receive(mesh_packet_t *out_packet, uint32_t timeout_ms)
{
    if (out_packet == NULL || s_rx_queue == NULL) {
        return false;
    }
    return xQueueReceive(s_rx_queue, out_packet, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

int mesh_service_layer(void)
{
    return esp_mesh_get_layer();
}

int mesh_service_node_count(void)
{
    return esp_mesh_get_total_node_num();
}

esp_err_t mesh_service_parent_mac(uint8_t out_mac[6])
{
    if (out_mac == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    mesh_addr_t parent = {0};
    esp_err_t err = esp_mesh_get_parent_bssid(&parent);
    if (err == ESP_OK) {
        memcpy(out_mac, parent.addr, 6);
    }
    return err;
}

esp_err_t mesh_service_parent_mac_string(char *out, uint8_t out_len)
{
    uint8_t mac[6] = {0};
    esp_err_t err = mesh_service_parent_mac(mac);
    if (err != ESP_OK) {
        return err;
    }
    app_config_format_mac(mac, out, out_len);
    return ESP_OK;
}

esp_err_t mesh_service_rssi(int8_t *out_rssi)
{
    if (out_rssi == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    wifi_ap_record_t ap_info = {0};
    esp_err_t err = esp_wifi_sta_get_ap_info(&ap_info);
    if (err != ESP_OK) {
        *out_rssi = 0;
        return err;
    }

    *out_rssi = ap_info.rssi;
    return ESP_OK;
}

void mesh_service_stats_get(mesh_service_stats_t *out_stats)
{
    if (out_stats == NULL) {
        return;
    }
    *out_stats = s_stats;
}

void mesh_service_validate_leaf_parent(void)
{
    if (app_config_role() != APP_NODE_ROLE_LEAF || app_config_mac_is_zero(s_expected_router_mac)) {
        return;
    }

    uint8_t parent_mac[6] = {0};
    if (mesh_service_parent_mac(parent_mac) != ESP_OK) {
        ESP_LOGW(TAG, "leaf parent validation skipped: parent MAC unavailable");
        return;
    }

    char parent_text[18] = {0};
    char expected_text[18] = {0};
    app_config_format_mac(parent_mac, parent_text, sizeof(parent_text));
    app_config_format_mac(s_expected_router_mac, expected_text, sizeof(expected_text));

    if (!mac_matches_expected_router_or_ap(parent_mac)) {
        ESP_LOGW(TAG, "leaf parent is %s but expected router is %s; disconnecting to avoid bypassing router",
                 parent_text,
                 expected_text);
        leaf_schedule_disconnect();
    } else {
        ESP_LOGI(TAG, "leaf parent matches expected router %s", parent_text);
    }
}

bool mesh_service_is_connected(void)
{
    if (app_config_role() == APP_NODE_ROLE_GATEWAY) {
        return mesh_service_layer() > 0;
    }
    return s_parent_connected && mesh_service_layer() > 0;
}

void mesh_service_leaf_recover_if_disconnected(void)
{
    if (app_config_role() == APP_NODE_ROLE_LEAF && !mesh_service_is_connected() &&
        !app_config_mac_is_zero(s_expected_router_mac)) {
        leaf_start_parent_scan();
    }
}

uint32_t mesh_service_last_reconnection_time_ms(void)
{
    return s_last_reconnection_time_ms;
}

bool mesh_service_root_has_ip(void)
{
    if (app_config_role() != APP_NODE_ROLE_GATEWAY) {
        return true;
    }
    return s_root_has_ip;
}

esp_err_t mesh_service_wait_root_ip(uint32_t timeout_ms)
{
    if (app_config_role() != APP_NODE_ROLE_GATEWAY) {
        return ESP_OK;
    }
    if (s_root_has_ip) {
        return ESP_OK;
    }
    if (s_root_event_group == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    EventBits_t bits = xEventGroupWaitBits(s_root_event_group,
                                           ROOT_HAS_IP_BIT,
                                           pdFALSE,
                                           pdTRUE,
                                           pdMS_TO_TICKS(timeout_ms));
    return (bits & ROOT_HAS_IP_BIT) != 0 ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t mesh_service_root_ip_info(esp_netif_ip_info_t *out_info)
{
    if (out_info == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (app_config_role() != APP_NODE_ROLE_GATEWAY || !s_root_has_ip) {
        return ESP_ERR_INVALID_STATE;
    }

    *out_info = s_root_ip_info;
    return ESP_OK;
}
