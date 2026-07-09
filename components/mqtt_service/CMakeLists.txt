idf_component_register(SRCS "mqtt_service.c"
                    INCLUDE_DIRS "include"
                    REQUIRES config_service
                    PRIV_REQUIRES mqtt)
