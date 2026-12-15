#include "esp_timer.h"
#include "esp_system.h"
#include "board_config.h"
#include "board_ui.h"
#include "zigbee_manager.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#ifdef CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#endif

static const char *TAG = "sensors";
static const char *const metric_names[SENSOR_METRIC_COUNT] = {
    [SENSOR_TEMPERATURE_C] = "temperature_C", [SENSOR_HUMIDITY_PERCENT] = "humidity_pct",
    [SENSOR_PRESSURE_PA] = "pressure_Pa", [SENSOR_ILLUMINANCE_LX] = "illuminance_lx",
    [SENSOR_VOC_INDEX] = "VOC_index",
};
static const char *const status_names[] = {
    [SENSOR_OK] = "ok", [SENSOR_OFFLINE] = "offline (probe NACK)", [SENSOR_TIMEOUT] = "timeout",
    [SENSOR_INVALID_DATA] = "invalid data", [SENSOR_COMM_ERROR] = "communication failure",
    [SENSOR_INIT_ERROR] = "initialization failure",
};

typedef struct {
    zigbee_manager_t *zigbee;
    bool saw_sample;
    bool saw_error;
} acquisition_t;

static void report(const sensor_sample_t *sample, void *context)
{
    acquisition_t *acquisition = context;
    acquisition->saw_sample = true;
    zigbee_manager_submit(acquisition->zigbee, sample);
    const sensor_source_t *s = &sample->source;
    if (sample->status != SENSOR_OK) {
        acquisition->saw_error = true;
        ESP_LOGW(TAG, "bus=%u addr=0x%02X %s %s: %s", s->bus_id,
                 s->address, s->protocol, status_names[sample->status], esp_err_to_name(sample->error));
        return;
    }
    for (size_t k = 0; k < SENSOR_METRIC_COUNT; ++k) {
        if (sample->values[k].valid) {
            ESP_LOGI(TAG, "bus=%u addr=0x%02X %s %s=%.2f", s->bus_id,
                     s->address, s->protocol, metric_names[k], sample->values[k].value);
        }
    }
}

static void log_reset_reason(void)
{
    static const char *const names[] = {
        [ESP_RST_UNKNOWN] = "unknown",
        [ESP_RST_POWERON] = "power-on",
        [ESP_RST_EXT] = "external pin",
        [ESP_RST_SW] = "software",
        [ESP_RST_PANIC] = "panic",
        [ESP_RST_INT_WDT] = "interrupt watchdog",
        [ESP_RST_TASK_WDT] = "task watchdog",
        [ESP_RST_WDT] = "watchdog",
        [ESP_RST_BROWNOUT] = "brownout",
        [ESP_RST_USB] = "USB peripheral",
        [ESP_RST_JTAG] = "JTAG",
        [ESP_RST_PWR_GLITCH] = "power glitch",
        [ESP_RST_CPU_LOCKUP] = "CPU lockup",
    };
    const unsigned reason = esp_reset_reason();
    const char *name = reason < sizeof(names) / sizeof(names[0]) ? names[reason] : NULL;
    ESP_LOGI("boot_diag", "Reset reason: %s (%u)", name ? name : "other", reason);
}

#ifdef CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
static void configure_usb_console(void)
{
    // 使用中断驱动的 USB CDC；收发缓冲区大小以字节为单位。
    usb_serial_jtag_driver_config_t config = {
        .tx_buffer_size = 2048,
        .rx_buffer_size = 256,
    };
    esp_err_t err = usb_serial_jtag_driver_install(&config);
    if (err == ESP_OK) {
        usb_serial_jtag_vfs_use_driver();
        ESP_LOGI("boot_diag", "USB Serial/JTAG: buffered console");
    } else {
        ESP_LOGW("boot_diag", "USB console driver unavailable: %s", esp_err_to_name(err));
    }
}
#endif

#ifdef CONFIG_ZEMS_USB_WARM_RESTART
static void restart_after_hardware_boot(void)
{
    const esp_reset_reason_t reason = esp_reset_reason();
    if (reason == ESP_RST_POWERON || reason == ESP_RST_EXT) {
        // 等待约 500 ms 供 USB 枚举，然后执行一次软件重启。
        vTaskDelay(pdMS_TO_TICKS(500));
        esp_restart();
    }
}
#endif

void app_main(void)
{
#ifdef CONFIG_ZEMS_USB_WARM_RESTART
    restart_after_hardware_boot();
#endif
#ifdef CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    configure_usb_console();
#endif
    log_reset_reason();
    esp_err_t ui_err = board_ui_start();
    if (ui_err != ESP_OK) {
        ESP_LOGW(TAG, "Board UI unavailable: %s", esp_err_to_name(ui_err));
    }
    sensor_manager_t *manager;
    esp_err_t err = sensor_manager_create(&board_layout, &manager);
    if (err != ESP_OK) {
        board_ui_set_sensor_status(BOARD_SENSORS_INIT_FAILED);
        ESP_LOGE(TAG, "Creating sensor manager failed: %s", esp_err_to_name(err));
        return;
    }
    sensor_manager_discover(manager);
    zigbee_manager_t *zigbee;
    esp_err_t network_err = zigbee_manager_start(manager, &zigbee);
    if (network_err != ESP_OK) {
        ESP_LOGE(TAG, "Starting Zigbee task failed: %s", esp_err_to_name(network_err));
    }
    TickType_t last_sample = xTaskGetTickCount();
    // 每 30 秒重新发现传感器，处理新接入或恢复连接的设备。
    int64_t next_discovery_us = esp_timer_get_time() + 30 * 1000000LL;
    while (true) {
        int64_t now = esp_timer_get_time();
        if (now >= next_discovery_us) {
            sensor_manager_discover(manager);
            next_discovery_us = now + 30 * 1000000LL;
        }
        acquisition_t acquisition = {.zigbee = zigbee};
        sensor_manager_collect(manager, report, &acquisition);
        board_sensor_status_t health = BOARD_SENSORS_MISSING;
        if (acquisition.saw_sample) {
            health = acquisition.saw_error ? BOARD_SENSORS_DEGRADED : BOARD_SENSORS_OK;
        }
        board_ui_set_sensor_status(health);
        // 每 2 秒采样一次，以采样任务的周期起点计算下一轮。
        xTaskDelayUntil(&last_sample, pdMS_TO_TICKS(2000));
    }
}
