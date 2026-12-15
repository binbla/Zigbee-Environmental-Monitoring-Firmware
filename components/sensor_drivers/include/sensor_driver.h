#pragma once

#include "i2c_bus.h"
#include "sensor_types.h"

typedef struct {
    i2c_endpoint_t endpoint;
    void *state;  // Private to the driver, e.g. per-device calibration coefficients.
} sensor_instance_t;

// identify must be repeatable and side-effect free apart from the identification
// transaction. ESP_OK means compatible; ESP_ERR_NOT_SUPPORTED means definite
// mismatch. Other errors leave identification inconclusive until the next scan.
typedef struct {
    const char *name;
    const uint8_t *addresses;
    size_t address_count;
    uint32_t metrics;  // Bit i advertises support for sensor_metric_t i.
    esp_err_t (*identify)(const i2c_endpoint_t *endpoint);
    size_t state_size;  // Optional per-device storage, zeroed before init.
    esp_err_t (*init)(sensor_instance_t *instance);  // Optional, after unique match.
    esp_err_t (*read)(sensor_instance_t *instance, sensor_value_t values[SENSOR_METRIC_COUNT]);
} sensor_driver_t;

bool sensor_driver_has_candidate(uint8_t address);
// ESP_ERR_INVALID_STATE means multiple protocols matched this endpoint.
esp_err_t sensor_driver_match(const i2c_endpoint_t *endpoint, const sensor_driver_t **out);
