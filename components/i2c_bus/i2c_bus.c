#include "i2c_bus.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "i2c_bus";
enum { TIMEOUT_MS = 50 };  // 单次 I²C 探测、读或写的超时，单位 ms。

static void scan(unsigned port, i2c_master_bus_handle_t bus)
{
    for (unsigned addr = 0x08; addr <= 0x77; ++addr) {
        esp_err_t err = i2c_master_probe(bus, addr, TIMEOUT_MS);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "bus=%u ACK at 0x%02X", port, addr);
        } else if (err != ESP_ERR_NOT_FOUND) {
            ESP_LOGW(TAG, "bus=%u scan stopped at 0x%02X: %s", port, addr, esp_err_to_name(err));
            break;
        }
    }
}

esp_err_t i2c_bus_open(unsigned port, int sda, int scl, i2c_master_bus_handle_t *out)
{
    if (!out || !GPIO_IS_VALID_OUTPUT_GPIO(sda) || !GPIO_IS_VALID_OUTPUT_GPIO(scl) || sda == scl) {
        return ESP_ERR_INVALID_ARG;
    }
    const gpio_config_t inputs = {
        .pin_bit_mask = (1ULL << sda) | (1ULL << scl),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    esp_err_t err = gpio_config(&inputs);
    if (err != ESP_OK) {
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(1) + 1);
    int sda_level = gpio_get_level(sda);
    int scl_level = gpio_get_level(scl);
    ESP_LOGI(TAG, "bus=%u before init: SDA GPIO%d=%d, SCL GPIO%d=%d",
             port, sda, sda_level, scl, scl_level);
    if (!sda_level || !scl_level) {
        ESP_LOGW(TAG, "bus=%u line low while idle; check wiring and pull-ups", port);
    }
    const i2c_master_bus_config_t cfg = {
        .i2c_port = port, .sda_io_num = sda, .scl_io_num = scl,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        // 开启内部弱上拉用于诊断。
        .flags.enable_internal_pullup = true,
    };
    err = i2c_new_master_bus(&cfg, out);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "bus=%u ready", port);
        scan(port, *out);
    }
    return err;
}

esp_err_t i2c_bus_close(i2c_master_bus_handle_t bus)
{
    return i2c_del_master_bus(bus);
}

esp_err_t i2c_bus_attach(i2c_master_bus_handle_t bus, uint8_t address, i2c_endpoint_t *out)
{
    // 设备使用未移位的 7 位地址，SCL 速率为 100 kHz。
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = address, .scl_speed_hz = 100000,
    };
    i2c_master_dev_handle_t handle;
    esp_err_t err = i2c_master_bus_add_device(bus, &cfg, &handle);
    if (err == ESP_OK) {
        *out = (i2c_endpoint_t){.bus = bus, .handle = handle, .address = address};
    }
    return err;
}

esp_err_t i2c_bus_detach(i2c_endpoint_t *dev)
{
    esp_err_t err = i2c_master_bus_rm_device(dev->handle);
    if (err == ESP_OK) {
        *dev = (i2c_endpoint_t){0};
    }
    return err;
}

esp_err_t i2c_bus_probe(i2c_master_bus_handle_t bus, uint8_t address)
{
    return i2c_master_probe(bus, address, TIMEOUT_MS);
}

esp_err_t i2c_bus_write(const i2c_endpoint_t *dev, const uint8_t *data, size_t size)
{
    return i2c_master_transmit(dev->handle, data, size, TIMEOUT_MS);
}

esp_err_t i2c_bus_read(const i2c_endpoint_t *dev, uint8_t *data, size_t size)
{
    return i2c_master_receive(dev->handle, data, size, TIMEOUT_MS);
}
