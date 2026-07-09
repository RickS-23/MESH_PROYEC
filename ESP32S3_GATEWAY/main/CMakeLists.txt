idf_component_register(SRCS "main.c"
                    INCLUDE_DIRS "."
                    REQUIRES nvs_flash config_service mesh_service mqtt_service serial_console_service)
