idf_component_register(SRCS "telemetry_service.c"
                    INCLUDE_DIRS "include"
                    REQUIRES config_service mesh_service sensor_service json esp_timer heap)
