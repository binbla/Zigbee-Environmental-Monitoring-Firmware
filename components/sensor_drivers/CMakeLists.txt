idf_component_register(SRCS "sensor_driver.c" "sht40/sht40.c" INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "sht40" REQUIRES i2c_bus)
