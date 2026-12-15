#include "sht40.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "sht40";

static uint8_t crc8_word(const uint8_t *word)
{
    uint8_t crc = 0xFF;
    for (unsigned i = 0; i < 2; ++i) {
        crc ^= word[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x80) ? (crc << 1) ^ 0x31 : crc << 1;
        }
    }
    return crc;
}

// 序列号和测量响应均包含两个大端数据字，每个数据字后跟一个 CRC。
// 等待至少 10 ms，覆盖高精度测量的转换时间。
static esp_err_t read_words(const i2c_endpoint_t *dev, uint8_t command, uint8_t data[6])
{
    esp_err_t err = i2c_bus_write(dev, &command, 1);
    if (err != ESP_OK) {
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(10) + 1);
    err = i2c_bus_read(dev, data, 6);
    if (err != ESP_OK) {
        return err;
    }
    bool valid = true;
    for (unsigned i = 0; i < 2; ++i) {
        if (crc8_word(&data[i * 3]) != data[i * 3 + 2]) {
            ESP_LOGW(TAG, "command=0x%02X word=%u CRC mismatch", command, i);
            valid = false;
        }
    }
    return valid ? ESP_OK : ESP_ERR_INVALID_CRC;
}

static esp_err_t sht40_identify(const i2c_endpoint_t *dev)
{
    uint8_t serial[6];
    return read_words(dev, 0x89, serial);
}

static esp_err_t sht40_read(sensor_instance_t *instance, sensor_value_t values[SENSOR_METRIC_COUNT])
{
    uint8_t data[6];
    esp_err_t err = read_words(&instance->endpoint, 0xFD, data);
    if (err != ESP_OK) {
        return err;
    }
    uint16_t raw_temp = (data[0] << 8) | data[1];
    uint16_t raw_rh = (data[3] << 8) | data[4];
    float temp = -45.0f + 175.0f * raw_temp / 65535.0f;
    float rh = -6.0f + 125.0f * raw_rh / 65535.0f;
    if (rh < 0.0f) {
        rh = 0.0f;
    } else if (rh > 100.0f) {
        rh = 100.0f;
    }
    values[SENSOR_TEMPERATURE_C] = (sensor_value_t){.valid = true, .value = temp};
    values[SENSOR_HUMIDITY_PERCENT] = (sensor_value_t){.valid = true, .value = rh};
    return ESP_OK;
}

static const uint8_t addresses[] = {0x44, 0x45, 0x46};

const sensor_driver_t sht40_driver = {
    .name = "SHT4x",
    .metrics = (1u << SENSOR_TEMPERATURE_C) | (1u << SENSOR_HUMIDITY_PERCENT),
    .addresses = addresses,
    .address_count = sizeof(addresses) / sizeof(addresses[0]),
    .identify = sht40_identify,
    .read = sht40_read,
};
