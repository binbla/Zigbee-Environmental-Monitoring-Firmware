#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    const char *protocol;  // Static driver name; bus and address identify the location.
    uint8_t bus_id;
    uint8_t address;  // Unshifted 7-bit I2C address.
} sensor_source_t;

typedef enum {
    SENSOR_TEMPERATURE_C,
    SENSOR_HUMIDITY_PERCENT,
    SENSOR_PRESSURE_PA,
    SENSOR_ILLUMINANCE_LX,
    SENSOR_VOC_INDEX,  // Dimensionless index, distinct from a gas concentration.
    SENSOR_METRIC_COUNT
} sensor_metric_t;

typedef struct {
    bool valid;
    float value;
} sensor_value_t;

typedef enum {
    SENSOR_OK,
    SENSOR_OFFLINE,
    SENSOR_TIMEOUT,
    SENSOR_INVALID_DATA,
    SENSOR_COMM_ERROR,
    SENSOR_INIT_ERROR
} sensor_status_t;

typedef struct {
    sensor_source_t source;
    int64_t timestamp_us;  // Monotonic time since boot at the end of this attempt.
    sensor_status_t status;
    esp_err_t error;
    sensor_value_t values[SENSOR_METRIC_COUNT];
} sensor_sample_t;
