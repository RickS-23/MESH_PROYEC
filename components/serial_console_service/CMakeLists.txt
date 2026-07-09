idf_component_register(SRCS "serial_console_service.c"
                    INCLUDE_DIRS "include"
                    REQUIRES config_service json mesh_service mqtt_service)
