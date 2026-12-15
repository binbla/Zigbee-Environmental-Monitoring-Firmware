#pragma once

#include "sensor_manager.h"

typedef struct zigbee_manager zigbee_manager_t;

// Called once at boot. The handle and its topology live until reboot.
esp_err_t zigbee_manager_start(const sensor_manager_t *sensors, zigbee_manager_t **out);
// Copies the latest sample for a boot endpoint without waiting for the stack.
void zigbee_manager_submit(zigbee_manager_t *manager, const sensor_sample_t *sample);

typedef enum {
    ZIGBEE_STARTING,
    ZIGBEE_SEARCHING,
    ZIGBEE_ONLINE,
    ZIGBEE_RECOVERING,
    ZIGBEE_LEFT,
    ZIGBEE_STOPPED,
} zigbee_status_t;

zigbee_status_t zigbee_manager_status(void);
// On acceptance, the stack clears its persisted state and restarts the board.
esp_err_t zigbee_manager_request_reset(void);
