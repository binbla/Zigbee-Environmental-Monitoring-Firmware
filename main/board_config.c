#include "board_config.h"

const sensor_layout_t board_layout = {
    // 总线编号参与 Zigbee 端点编码；每组引脚按 SDA、SCL 顺序列出。
    .buses = {
        [0] = {.sda = 0, .scl = 1},
        [1] = {.sda = 4, .scl = 5},
    },
};
