#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_mesh.h"
#include "esp_netif.h"

#define MESH_SERVICE_MAX_PAYLOAD 1500

typedef struct {
    mesh_addr_t from;
    int flag;
    int size;
    char payload[MESH_SERVICE_MAX_PAYLOAD];
} mesh_packet_t;

typedef struct {
    uint32_t tx_ok;
    uint32_t tx_fail;
    uint32_t rx_ok;
    uint32_t rx_drop;
    uint32_t rx_fail;
    uint32_t tx_bytes;
    uint32_t rx_bytes;
} mesh_service_stats_t;

esp_err_t mesh_service_init(void);
esp_err_t mesh_service_send_to_router(const char *payload);
esp_err_t mesh_service_send_to_gateway(const char *payload);
bool mesh_service_receive(mesh_packet_t *out_packet, uint32_t timeout_ms);
int mesh_service_layer(void);
int mesh_service_node_count(void);
esp_err_t mesh_service_parent_mac(uint8_t out_mac[6]);
esp_err_t mesh_service_parent_mac_string(char *out, uint8_t out_len);
esp_err_t mesh_service_rssi(int8_t *out_rssi);
void mesh_service_stats_get(mesh_service_stats_t *out_stats);
void mesh_service_validate_leaf_parent(void);
bool mesh_service_is_connected(void);
void mesh_service_leaf_recover_if_disconnected(void);
uint32_t mesh_service_last_reconnection_time_ms(void);
bool mesh_service_root_has_ip(void);
esp_err_t mesh_service_wait_root_ip(uint32_t timeout_ms);
esp_err_t mesh_service_root_ip_info(esp_netif_ip_info_t *out_info);
