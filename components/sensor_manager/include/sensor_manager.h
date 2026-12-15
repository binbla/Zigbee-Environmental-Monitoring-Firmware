#pragma once

#include <stddef.h>
#include "sensor_types.h"

enum { SENSOR_BUS_COUNT = 2 };

typedef struct {
    int sda;
    int scl;
} sensor_bus_pins_t;

typedef struct {
    sensor_bus_pins_t buses[SENSOR_BUS_COUNT];  // Index selects the hardware controller.
} sensor_layout_t;

typedef struct sensor_manager sensor_manager_t;

// Single-task API. Discover at startup and periodically to find newly connected devices.
esp_err_t sensor_manager_create(const sensor_layout_t *layout, sensor_manager_t **out);
void sensor_manager_discover(sensor_manager_t *manager);

typedef struct {
    sensor_source_t source;
    uint32_t metrics;
} sensor_info_t;

// Enumerate currently identified devices on the caller's task. Returns the total
// count, writing at most capacity entries. Driver names have static lifetime.
size_t sensor_manager_list(const sensor_manager_t *manager, sensor_info_t *out, size_t capacity);

// A sample is valid for the duration of its synchronous callback. Copy it to retain it.
typedef void (*sensor_sample_fn)(const sensor_sample_t *sample, void *context);
void sensor_manager_collect(sensor_manager_t *manager, sensor_sample_fn report, void *context);
// On a release error, the manager retains ownership and destroy can be retried.
esp_err_t sensor_manager_destroy(sensor_manager_t *manager);
