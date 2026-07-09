idf_component_register(SRCS "sensor_service.c"
                    INCLUDE_DIRS "include"
                    REQUIRES config_service driver esp_timer)
