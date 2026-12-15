#include "sht40.h"
#include "esp_log.h"

static const sensor_driver_t *const drivers[] = {&sht40_driver};
static const size_t driver_count = sizeof(drivers) / sizeof(drivers[0]);

static bool supports_address(const sensor_driver_t *driver, uint8_t address)
{
    for (size_t i = 0; i < driver->address_count; ++i) {
        if (driver->addresses[i] == address) {
            return true;
        }
    }
    return false;
}

bool sensor_driver_has_candidate(uint8_t address)
{
    for (size_t i = 0; i < driver_count; ++i) {
        if (supports_address(drivers[i], address)) {
            return true;
        }
    }
    return false;
}

esp_err_t sensor_driver_match(const i2c_endpoint_t *endpoint, const sensor_driver_t **out)
{
    const sensor_driver_t *match = NULL;
    esp_err_t inconclusive = ESP_OK;
    *out = NULL;
    for (size_t i = 0; i < driver_count; ++i) {
        const sensor_driver_t *driver = drivers[i];
        if (!supports_address(driver, endpoint->address)) {
            continue;
        }
        esp_err_t err = driver->identify(endpoint);
        if (err == ESP_OK) {
            if (match) {
                ESP_LOGW("drivers", "addr=0x%02X matches both %s and %s", endpoint->address,
                         match->name, driver->name);
                return ESP_ERR_INVALID_STATE;
            }
            match = driver;
        } else if (err != ESP_ERR_NOT_SUPPORTED) {
            inconclusive = err;
        }
    }
    if (inconclusive != ESP_OK) {
        return inconclusive;
    }
    *out = match;
    return match ? ESP_OK : ESP_ERR_NOT_SUPPORTED;
}
