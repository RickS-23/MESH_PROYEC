idf_component_register(SRCS "mesh_service.c"
                    INCLUDE_DIRS "include"
                    REQUIRES config_service esp_wifi esp_event esp_netif esp_timer)
