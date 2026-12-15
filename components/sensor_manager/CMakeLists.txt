idf_component_register(SRCS "sensor_manager.c" INCLUDE_DIRS "include"
                       REQUIRES sensor_drivers PRIV_REQUIRES esp_timer i2c_bus)
