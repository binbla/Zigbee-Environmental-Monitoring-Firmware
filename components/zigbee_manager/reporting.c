#include "endpoints.h"
#include <math.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_zigbee.h"

static const char *TAG = "zems_reporting";

void zigbee_manager_submit(zigbee_manager_t *map, const sensor_sample_t *sample)
{
    if (!map) {
        return;
    }
    for (size_t i = 0; i < map->count; ++i) {
        endpoint_t *entry = &map->entries[i];
        const sensor_source_t *source = &entry->sensor.source;
        if (sample->source.bus_id == source->bus_id && sample->source.address == source->address) {
            portENTER_CRITICAL(&map->sample_lock);
            entry->latest = *sample;
            portEXIT_CRITICAL(&map->sample_lock);
            return;
        }
    }
}

static void update_value(endpoint_t *entry, sensor_metric_t metric, uint16_t cluster,
                         void *value, bool ready)
{
    const uint16_t measured_value = 0x0000;
    ezb_zcl_reporting_info_t info = ezb_zcl_reporting_info_find(
        entry->id, cluster, EZB_ZCL_CLUSTER_SERVER, measured_value, EZB_ZCL_STD_MANUF_CODE);
    bool *paused = &entry->reporting_paused[metric];
    // Stop before writing an unknown value so this transition cannot trigger a report.
    if (!info) {
        *paused = false;
    } else if (!ready) {
        ezb_err_t err = ezb_zcl_reporting_stop_attr_report(info);
        if (err == EZB_ERR_NONE) {
            *paused = true;
        } else {
            ESP_LOGW(TAG, "Pause failed ep=%u cluster=0x%04x err=0x%x", entry->id, cluster, (unsigned)err);
        }
    }

    ezb_zcl_status_t status = ezb_zcl_set_attr_value(entry->id, cluster, EZB_ZCL_CLUSTER_SERVER,
                                                   measured_value, EZB_ZCL_STD_MANUF_CODE, value, false);
    if (status != EZB_ZCL_STATUS_SUCCESS) {
        ESP_LOGW(TAG, "Update failed ep=%u cluster=0x%04x attr=0x0000 status=0x%x", entry->id, cluster, status);
        return;
    }
    if (ready && *paused) {
        ezb_err_t err = ezb_zcl_reporting_start_attr_report(info);
        if (err == EZB_ERR_NONE) {
            *paused = false;
            ESP_LOGI(TAG, "Resumed ep=%u cluster=0x%04x attr=0x0000", entry->id, cluster);
        } else {
            ESP_LOGW(TAG, "Resume failed ep=%u cluster=0x%04x err=0x%x", entry->id, cluster, (unsigned)err);
        }
    }
}

static bool in_range(sensor_value_t value, float min, float max)
{
    return value.valid && isfinite(value.value) && value.value >= min && value.value <= max;
}

void reporting_update(zigbee_manager_t *map, bool online)
{
    for (size_t i = 0; i < map->count; ++i) {
        endpoint_t *entry = &map->entries[i];
        portENTER_CRITICAL(&map->sample_lock);
        const sensor_sample_t sample = entry->latest;
        portEXIT_CRITICAL(&map->sample_lock);
        // 样本有效期为 6 秒；超时后属性设为未知，暂停该测量项的上报。
        const bool current = sample.source.protocol && sample.status == SENSOR_OK &&
                             esp_timer_get_time() - sample.timestamp_us < 6000000 &&
                             strcmp(sample.source.protocol, entry->sensor.source.protocol) == 0;
        if (entry->sensor.metrics & (1u << SENSOR_TEMPERATURE_C)) {
            const sensor_value_t v = sample.values[SENSOR_TEMPERATURE_C];
            const bool valid = current && in_range(v, -40, 125);
            int16_t temperature = valid ? lroundf(v.value * 100.0f) : INT16_MIN;
            update_value(entry, SENSOR_TEMPERATURE_C, EZB_ZCL_CLUSTER_ID_TEMPERATURE_MEASUREMENT,
                         &temperature, online && valid);
        }
        if (entry->sensor.metrics & (1u << SENSOR_HUMIDITY_PERCENT)) {
            const sensor_value_t v = sample.values[SENSOR_HUMIDITY_PERCENT];
            const bool valid = current && in_range(v, 0, 100);
            uint16_t humidity = valid ? lroundf(v.value * 100.0f) : UINT16_MAX;
            update_value(entry, SENSOR_HUMIDITY_PERCENT, EZB_ZCL_CLUSTER_ID_REL_HUMIDITY_MEASUREMENT,
                         &humidity, online && valid);
        }
    }
}
