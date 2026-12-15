#pragma once

#include "driver/i2c_master.h"

// Each device borrows its parent bus. Detach all devices before closing the bus.
typedef struct {
    i2c_master_bus_handle_t bus;
    i2c_master_dev_handle_t handle;
    uint8_t address;
} i2c_endpoint_t;

esp_err_t i2c_bus_open(unsigned port, int sda, int scl, i2c_master_bus_handle_t *out);
esp_err_t i2c_bus_close(i2c_master_bus_handle_t bus);
esp_err_t i2c_bus_attach(i2c_master_bus_handle_t bus, uint8_t address, i2c_endpoint_t *out);
esp_err_t i2c_bus_detach(i2c_endpoint_t *dev);
esp_err_t i2c_bus_probe(i2c_master_bus_handle_t bus, uint8_t address);
esp_err_t i2c_bus_write(const i2c_endpoint_t *dev, const uint8_t *data, size_t size);
esp_err_t i2c_bus_read(const i2c_endpoint_t *dev, uint8_t *data, size_t size);
