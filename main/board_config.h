#pragma once

#include "sensor_manager.h"

extern const sensor_layout_t board_layout;

// BOOT 为低电平按键；RGB 是板载 WS2812 的数据引脚。
enum { BOARD_BOOT_GPIO = 9, BOARD_RGB_GPIO = 8 };
