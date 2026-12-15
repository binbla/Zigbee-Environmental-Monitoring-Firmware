#pragma once

#include "esp_err.h"

esp_err_t board_ui_start(void);


typedef enum {
    BOARD_SENSORS_CHECKING,
    BOARD_SENSORS_OK,
    BOARD_SENSORS_MISSING,
    BOARD_SENSORS_DEGRADED,
    BOARD_SENSORS_INIT_FAILED,
} board_sensor_status_t;

void board_ui_set_sensor_status(board_sensor_status_t status);
