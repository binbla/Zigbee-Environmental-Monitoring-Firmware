#include "endpoints.h"
#include <stdlib.h>
#include "esp_log.h"
#include "esp_zigbee.h"
#include "ezbee/zha.h"

enum { BUS_COUNT = 7, SLOTS_PER_BUS = 32 };
static const char *TAG = "zems_endpoints";

esp_err_t endpoints_snapshot(const sensor_manager_t *sensors, zigbee_manager_t **out)
{
    *out = NULL;
    size_t count = sensor_manager_list(sensors, NULL, 0);
    zigbee_manager_t *map = calloc(1, sizeof(*map) + count * sizeof(endpoint_t));
    if (!map) {
        return ESP_ERR_NO_MEM;
    }
    portMUX_INITIALIZE(&map->sample_lock);
    sensor_info_t *found = count ? malloc(count * sizeof(*found)) : NULL;
    if (count && !found) {
        free(map);
        return ESP_ERR_NO_MEM;
    }
    sensor_manager_list(sensors, found, count);
    uint8_t next[BUS_COUNT] = {0};
    for (size_t i = 0; i < count; ++i) {
        unsigned bus = found[i].source.bus_id;
        if (bus >= BUS_COUNT || next[bus] == SLOTS_PER_BUS) {
            ESP_LOGW(TAG, "bus=%u addr=0x%02x has no application endpoint slot", bus, found[i].source.address);
            continue;
        }
        map->entries[map->count++] = (endpoint_t){
            .sensor = found[i], .id = (bus << 5) + next[bus]++ + 1,
        };
    }
    free(found);
    *out = map;
    return ESP_OK;
}

// On success the endpoint owns the cluster, including its attribute storage.
static esp_err_t attach(ezb_af_ep_desc_t ep, ezb_zcl_cluster_desc_t cluster)
{
    if (!cluster) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = esp_zigbee_err_to_esp(ezb_af_endpoint_add_cluster_desc(ep, cluster));
    if (err != ESP_OK) {
        ezb_zcl_free_cluster_desc(cluster);
    }
    return err;
}

static esp_err_t add_basic(ezb_af_ep_desc_t ep)
{
    const ezb_zcl_basic_cluster_server_config_t config = {
        .zcl_version = EZB_ZCL_BASIC_ZCL_VERSION_DEFAULT_VALUE,
        .power_source = EZB_ZCL_BASIC_POWER_SOURCE_DC_SOURCE,
    };
    ezb_zcl_cluster_desc_t basic = ezb_zcl_basic_create_cluster_desc(&config, EZB_ZCL_CLUSTER_SERVER);
    if (!basic) {
        return ESP_ERR_NO_MEM;
    }
    ezb_err_t err = ezb_zcl_basic_cluster_desc_add_attr(basic, EZB_ZCL_ATTR_BASIC_MANUFACTURER_NAME_ID, "\x04" "ZEMS");
    if (err == EZB_ERR_NONE) {
        err = ezb_zcl_basic_cluster_desc_add_attr(basic, EZB_ZCL_ATTR_BASIC_MODEL_IDENTIFIER_ID, "\x08" "ZEMS-ZED");
    }
    if (err != EZB_ERR_NONE) {
        ezb_zcl_free_cluster_desc(basic);
        return esp_zigbee_err_to_esp(err);
    }
    return attach(ep, basic);
}

static esp_err_t add_endpoint(ezb_af_device_desc_t device, const endpoint_t *entry)
{
    const ezb_af_ep_config_t config = {
        .ep_id = entry->id, .app_profile_id = EZB_AF_HA_PROFILE_ID,
        .app_device_id = EZB_ZHA_SIMPLE_SENSOR_DEVICE_ID,
    };
    ezb_af_ep_desc_t ep = ezb_af_create_endpoint_desc(&config);
    if (!ep) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = add_basic(ep);
    if (err == ESP_OK && (entry->sensor.metrics & (1u << SENSOR_TEMPERATURE_C))) {
        const ezb_zcl_temperature_measurement_cluster_server_config_t temp = {
            .measured_value = INT16_MIN, .min_measured_value = -4000, .max_measured_value = 12500,
        };
        err = attach(ep, ezb_zcl_temperature_measurement_create_cluster_desc(&temp, EZB_ZCL_CLUSTER_SERVER));
    }
    if (err == ESP_OK && (entry->sensor.metrics & (1u << SENSOR_HUMIDITY_PERCENT))) {
        const ezb_zcl_rel_humidity_measurement_cluster_server_config_t rh = {
            .measured_value = UINT16_MAX, .min_measured_value = 0, .max_measured_value = 10000,
        };
        err = attach(ep, ezb_zcl_rel_humidity_measurement_create_cluster_desc(&rh, EZB_ZCL_CLUSTER_SERVER));
    }
    if (err == ESP_OK) {
        err = esp_zigbee_err_to_esp(ezb_af_device_add_endpoint_desc(device, ep));
    }
    if (err != ESP_OK) {
        ezb_af_free_endpoint_desc(ep);
    }
    return err;
}

esp_err_t endpoints_register(const zigbee_manager_t *map)
{
    if (!map->count) {
        ESP_LOGW(TAG, "No boot sensors; starting network without sensor endpoints");
        return ESP_OK;
    }
    if (map->count > ezb_af_dev_get_max_endpoint_num()) {
        esp_err_t err = esp_zigbee_err_to_esp(ezb_af_dev_set_max_endpoint_num(map->count));
        if (err != ESP_OK) {
            return err;
        }
    }
    ezb_af_device_desc_t device = ezb_af_create_device_desc();
    if (!device) {
        return ESP_ERR_NO_MEM;
    }
    for (size_t i = 0; i < map->count; ++i) {
        esp_err_t err = add_endpoint(device, &map->entries[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Creating ep=%u failed: %s", map->entries[i].id, esp_err_to_name(err));
            ezb_af_free_device_desc(device);
            return err;
        }
    }
    esp_err_t err = esp_zigbee_err_to_esp(ezb_af_device_desc_register(device));
    if (err != ESP_OK) {
        ezb_af_free_device_desc(device);
        return err;
    }
    for (size_t i = 0; i < map->count; ++i) {
        const endpoint_t *e = &map->entries[i];
        ESP_LOGI(TAG, "Registered ep=%u bus=%u addr=0x%02x %s clusters=0x0000%s%s",
                 e->id, e->sensor.source.bus_id, e->sensor.source.address, e->sensor.source.protocol,
                 e->sensor.metrics & (1u << SENSOR_TEMPERATURE_C) ? ",0x0402" : "",
                 e->sensor.metrics & (1u << SENSOR_HUMIDITY_PERCENT) ? ",0x0405" : "");
    }
    return ESP_OK;
}
