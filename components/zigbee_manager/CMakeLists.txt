idf_component_register(SRCS "network.c" "endpoints.c" "reporting.c" INCLUDE_DIRS "include"
                       REQUIRES sensor_manager PRIV_REQUIRES nvs_flash esp_timer)
