#include "sensor_manager.h"
#include <math.h>
#include <stdlib.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "sensor_driver.h"

typedef struct device {
    struct device *next;
    sensor_instance_t instance;
    const sensor_driver_t *driver;  // Last successful binding; NULL until identified.
    bool active;
    esp_err_t error;
} device_t;

typedef struct {
    sensor_bus_pins_t pins;
    i2c_master_bus_handle_t handle;
    device_t *devices;
} bus_t;

struct sensor_manager {
    bus_t buses[SENSOR_BUS_COUNT];
};

static const char *TAG = "discovery";

esp_err_t sensor_manager_create(const sensor_layout_t *layout, sensor_manager_t **out)
{
    if (!out || !layout) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    const sensor_bus_pins_t *pins = layout->buses;
    if (pins[0].sda == pins[0].scl || pins[1].sda == pins[1].scl ||
        pins[0].sda == pins[1].sda || pins[0].sda == pins[1].scl ||
        pins[0].scl == pins[1].sda || pins[0].scl == pins[1].scl) {
        return ESP_ERR_INVALID_ARG;
    }
    sensor_manager_t *m = calloc(1, sizeof(*m));
    if (!m) {
        return ESP_ERR_NO_MEM;
    }
    for (size_t i = 0; i < SENSOR_BUS_COUNT; ++i) {
        m->buses[i].pins = pins[i];
    }
    *out = m;
    return ESP_OK;
}

static device_t *find_device(bus_t *bus, uint8_t address)
{
    for (device_t *d = bus->devices; d; d = d->next) {
        if (d->instance.endpoint.address == address) {
            return d;
        }
    }
    return NULL;
}

// Keep one endpoint per responding candidate address. Repeated scans reuse it,
// even after failed identification. Only positively bound devices publish samples.
static esp_err_t add_endpoint(bus_t *bus, uint8_t address, device_t **out)
{
    device_t *d = calloc(1, sizeof(*d));
    if (!d) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = i2c_bus_attach(bus->handle, address, &d->instance.endpoint);
    if (err != ESP_OK) {
        free(d);
        return err;
    }
    d->next = bus->devices;
    bus->devices = d;
    *out = d;
    return ESP_OK;
}

static esp_err_t bind_device(device_t *d, const sensor_driver_t *driver)
{
    if (d->active && d->driver == driver) {
        return ESP_OK;
    }
    // A replacement at the same address may require different calibration state.
    free(d->instance.state);
    d->instance.state = NULL;
    if (driver->state_size) {
        d->instance.state = calloc(1, driver->state_size);
        if (!d->instance.state) {
            return ESP_ERR_NO_MEM;
        }
    }
    esp_err_t err = driver->init ? driver->init(&d->instance) : ESP_OK;
    if (err == ESP_OK) {
        d->driver = driver;
        d->active = true;
    }
    return err;
}

static void discover_address(bus_t *bus, unsigned port, uint8_t address)
{
    device_t *d = find_device(bus, address);
    esp_err_t err = i2c_bus_probe(bus->handle, address);
    if (err == ESP_OK && !d) {
        err = add_endpoint(bus, address, &d);
    }
    if (err == ESP_OK) {
        const sensor_driver_t *driver;
        err = sensor_driver_match(&d->instance.endpoint, &driver);
        if (err == ESP_OK) {
            bool changed = !d->active || d->driver != driver;
            err = bind_device(d, driver);
            if (err == ESP_OK && changed) {
                ESP_LOGI(TAG, "bus=%u addr=0x%02X discovered %s", port, address, driver->name);
            }
        }
    }
    if (d) {
        d->error = err;
        if (err != ESP_OK) {
            d->active = false;
        }
    }
    if (err == ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "bus=%u addr=0x%02X identification unresolved: %s", port, address, esp_err_to_name(err));
    } else if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        ESP_LOGW(TAG, "bus=%u addr=0x%02X discovery: %s", port, address, esp_err_to_name(err));
    }
}

void sensor_manager_discover(sensor_manager_t *m)
{
    for (unsigned port = 0; port < SENSOR_BUS_COUNT; ++port) {
        bus_t *bus = &m->buses[port];
        if (!bus->handle) {
            esp_err_t err = i2c_bus_open(port, bus->pins.sda, bus->pins.scl, &bus->handle);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "bus=%u init failed: %s", port, esp_err_to_name(err));
                continue;
            }
        }
        for (unsigned address = 0x08; address <= 0x77; ++address) {
            if (sensor_driver_has_candidate(address)) {
                discover_address(bus, port, address);
            }
        }
    }
}

size_t sensor_manager_list(const sensor_manager_t *m, sensor_info_t *out, size_t capacity)
{
    size_t count = 0;
    for (unsigned port = 0; port < SENSOR_BUS_COUNT; ++port) {
        for (const device_t *d = m->buses[port].devices; d; d = d->next) {
            if (d->active) {
                if (count < capacity) {
                    out[count] = (sensor_info_t){
                        .source = {.bus_id = port, .address = d->instance.endpoint.address,
                                   .protocol = d->driver->name},
                        .metrics = d->driver->metrics,
                    };
                }
                ++count;
            }
        }
    }
    return count;
}

static sensor_status_t classify(esp_err_t err)
{
    switch (err) {
    case ESP_OK: return SENSOR_OK;
    case ESP_ERR_NOT_FOUND: return SENSOR_OFFLINE;
    case ESP_ERR_TIMEOUT: return SENSOR_TIMEOUT;
    case ESP_ERR_INVALID_CRC: return SENSOR_INVALID_DATA;
    case ESP_ERR_INVALID_STATE:
    case ESP_ERR_NOT_SUPPORTED:
    case ESP_ERR_NO_MEM: return SENSOR_INIT_ERROR;
    default: return SENSOR_COMM_ERROR;
    }
}

void sensor_manager_collect(sensor_manager_t *m, sensor_sample_fn report, void *context)
{
    for (unsigned port = 0; port < SENSOR_BUS_COUNT; ++port) {
        for (device_t *d = m->buses[port].devices; d; d = d->next) {
            if (!d->driver) {
                continue;
            }
            sensor_sample_t sample = {
                .source = {.bus_id = port, .address = d->instance.endpoint.address, .protocol = d->driver->name},
            };
            for (size_t i = 0; i < SENSOR_METRIC_COUNT; ++i) {
                sample.values[i].value = NAN;
            }
            if (d->active) {
                d->error = d->driver->read(&d->instance, sample.values);
                if (d->error != ESP_OK && d->error != ESP_ERR_INVALID_CRC) {
                    d->active = false;
                    if (d->error == ESP_ERR_INVALID_RESPONSE &&
                        i2c_bus_probe(m->buses[port].handle, sample.source.address) == ESP_ERR_NOT_FOUND) {
                        d->error = ESP_ERR_NOT_FOUND;
                    }
                }
            }
            sample.timestamp_us = esp_timer_get_time();
            sample.error = d->error;
            sample.status = classify(d->error);
            report(&sample, context);
        }
    }
}

esp_err_t sensor_manager_destroy(sensor_manager_t *m)
{
    if (!m) {
        return ESP_ERR_INVALID_ARG;
    }
    for (unsigned port = 0; port < SENSOR_BUS_COUNT; ++port) {
        bus_t *bus = &m->buses[port];
        while (bus->devices) {
            device_t *d = bus->devices;
            esp_err_t err = i2c_bus_detach(&d->instance.endpoint);
            if (err != ESP_OK) {
                return err;
            }
            bus->devices = d->next;
            free(d->instance.state);
            free(d);
        }
        if (bus->handle) {
            esp_err_t err = i2c_bus_close(bus->handle);
            if (err != ESP_OK) {
                return err;
            }
            bus->handle = NULL;
        }
    }
    free(m);
    return ESP_OK;
}
