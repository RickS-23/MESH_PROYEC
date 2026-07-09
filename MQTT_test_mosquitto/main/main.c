#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "mqtt_client.h"
#include "nvs_flash.h"

#define WIFI_SSID "AkyledRED"
#define WIFI_PASS "12345afk"

#define MQTT_BROKER_URI "mqtt://10.242.103.185:1883"
#define MQTT_TOPIC "iotmesh/node1/telemetry"
#define MQTT_QOS 1
#define MQTT_RETAIN 0

#define WIFI_CONNECTED_BIT BIT0
#define MQTT_CONNECTED_BIT BIT1
#define PUBLISH_PERIOD_MS 3000

static const char *TAG = "MQTT_TEST";
static EventGroupHandle_t s_event_group;
static esp_mqtt_client_handle_t s_mqtt_client;
static uint32_t s_sequence = 1;

static void print_connection_parameters(void)
{
    ESP_LOGI(TAG, "Parametros MQTT:");
    ESP_LOGI(TAG, "  broker_uri=%s", MQTT_BROKER_URI);
    ESP_LOGI(TAG, "  topic=%s", MQTT_TOPIC);
    ESP_LOGI(TAG, "  qos=%d retain=%d", MQTT_QOS, MQTT_RETAIN);
    ESP_LOGI(TAG, "  usuario=<vacio> password=<vacio> tls=no");
}

static void print_ip_info(const esp_netif_ip_info_t *ip_info)
{
    ESP_LOGI(TAG, "WiFi conectado");
    ESP_LOGI(TAG, "  ip=" IPSTR, IP2STR(&ip_info->ip));
    ESP_LOGI(TAG, "  gateway=" IPSTR, IP2STR(&ip_info->gw));
    ESP_LOGI(TAG, "  netmask=" IPSTR, IP2STR(&ip_info->netmask));
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        ESP_LOGI(TAG, "Conectando WiFi a SSID: %s", WIFI_SSID);
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        ESP_LOGW(TAG, "WiFi desconectado, reintentando...");
        xEventGroupClearBits(s_event_group, WIFI_CONNECTED_BIT | MQTT_CONNECTED_BIT);
        esp_wifi_connect();
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        print_ip_info(&event->ip_info);
        xEventGroupSetBits(s_event_group, WIFI_CONNECTED_BIT);
    }
}

static void wifi_init_sta(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT,
                                                        ESP_EVENT_ANY_ID,
                                                        wifi_event_handler,
                                                        NULL,
                                                        NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT,
                                                        IP_EVENT_STA_GOT_IP,
                                                        wifi_event_handler,
                                                        NULL,
                                                        NULL));

    wifi_config_t wifi_config = {
        .sta = {
            .ssid = WIFI_SSID,
            .password = WIFI_PASS,
            .threshold.authmode = WIFI_AUTH_WPA2_PSK,
        },
    };

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
}

static void mqtt_event_handler(void *handler_args, esp_event_base_t base,
                               int32_t event_id, void *event_data)
{
    esp_mqtt_event_handle_t event = (esp_mqtt_event_handle_t)event_data;

    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "MQTT conectado");
        xEventGroupSetBits(s_event_group, MQTT_CONNECTED_BIT);
        break;

    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "MQTT desconectado");
        xEventGroupClearBits(s_event_group, MQTT_CONNECTED_BIT);
        break;

    case MQTT_EVENT_PUBLISHED:
        ESP_LOGI(TAG, "MQTT publicado msg_id=%d", event->msg_id);
        break;

    case MQTT_EVENT_ERROR:
        ESP_LOGE(TAG, "MQTT error");
        if (event->error_handle != NULL) {
            ESP_LOGE(TAG, "  error_type=%d", event->error_handle->error_type);
            ESP_LOGE(TAG, "  esp_tls_last_esp_err=0x%x", event->error_handle->esp_tls_last_esp_err);
            ESP_LOGE(TAG, "  esp_tls_stack_err=0x%x", event->error_handle->esp_tls_stack_err);
            ESP_LOGE(TAG, "  sock_errno=%d", event->error_handle->esp_transport_sock_errno);
        }
        break;

    default:
        break;
    }
}

static void mqtt_app_start(void)
{
    const esp_mqtt_client_config_t mqtt_cfg = {
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
        .broker.address.uri = MQTT_BROKER_URI,
#else
        .uri = MQTT_BROKER_URI,
#endif
    };

    s_mqtt_client = esp_mqtt_client_init(&mqtt_cfg);
    ESP_ERROR_CHECK(esp_mqtt_client_register_event(s_mqtt_client,
                                                   ESP_EVENT_ANY_ID,
                                                   mqtt_event_handler,
                                                   NULL));
    ESP_ERROR_CHECK(esp_mqtt_client_start(s_mqtt_client));
}

static void build_payload(char *payload, size_t payload_len)
{
    uint32_t seq = s_sequence++;
    int64_t timestamp_ms = esp_timer_get_time() / 1000;

    snprintf(payload, payload_len,
             "{\"project\":\"iotmesh_ece\","
             "\"node_id\":\"node1\","
             "\"role\":\"router\","
             "\"seq\":%" PRIu32 ","
             "\"timestamp_ms\":%" PRId64 ","
             "\"mesh_layer\":1,"
             "\"parent\":\"gateway\","
             "\"latency_ms\":25,"
             "\"rssi_dbm\":-60,"
             "\"throughput_kbps\":89.3,"
             "\"packet_loss_pct\":0.7,"
             "\"range_m\":19,"
             "\"reconnection_time_ms\":0,"
             "\"temperature_c\":25,"
             "\"pressure_hpa\":1012.2,"
             "\"current_ma\":96.9,"
             "\"avg_current_ma\":96.8,"
             "\"power_mw\":480.6,"
             "\"status\":\"ok\"}",
             seq, timestamp_ms);
}

static void publisher_task(void *pvParameters)
{
    char payload[512];

    while (true) {
        xEventGroupWaitBits(s_event_group, MQTT_CONNECTED_BIT, pdFALSE, pdTRUE, portMAX_DELAY);

        build_payload(payload, sizeof(payload));

        int msg_id = esp_mqtt_client_publish(s_mqtt_client,
                                             MQTT_TOPIC,
                                             payload,
                                             0,
                                             MQTT_QOS,
                                             MQTT_RETAIN);
        if (msg_id >= 0) {
            ESP_LOGI(TAG, "Publicando msg_id=%d topic=%s", msg_id, MQTT_TOPIC);
            printf("%s %s\n", MQTT_TOPIC, payload);
        } else {
            ESP_LOGE(TAG, "Fallo publicando en %s", MQTT_TOPIC);
        }

        vTaskDelay(pdMS_TO_TICKS(PUBLISH_PERIOD_MS));
    }
}

static void nvs_init(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
}

void app_main(void)
{
    s_event_group = xEventGroupCreate();
    if (s_event_group == NULL) {
        ESP_LOGE(TAG, "No se pudo crear event group");
        return;
    }

    print_connection_parameters();
    nvs_init();
    wifi_init_sta();

    xEventGroupWaitBits(s_event_group, WIFI_CONNECTED_BIT, pdFALSE, pdTRUE, portMAX_DELAY);
    mqtt_app_start();

    xTaskCreate(publisher_task, "publisher_task", 4096, NULL, 5, NULL);
}
