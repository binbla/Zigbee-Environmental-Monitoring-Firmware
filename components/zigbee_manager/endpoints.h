#pragma once

#include "zigbee_manager.h"
#include "freertos/FreeRTOS.h"

typedef struct {
    sensor_info_t sensor;
    uint8_t id;
    bool reporting_paused[SENSOR_METRIC_COUNT];  // Accessed under the Zigbee stack lock.
    sensor_sample_t latest;  // Protected by the map's sample lock.
} endpoint_t;

struct zigbee_manager {
    portMUX_TYPE sample_lock;
    size_t count;
    endpoint_t entries[];
};

esp_err_t endpoints_snapshot(const sensor_manager_t *sensors, zigbee_manager_t **out);
esp_err_t endpoints_register(const zigbee_manager_t *map);
// Called with the stack lock held after successful registration.
void reporting_update(zigbee_manager_t *map, bool online);
