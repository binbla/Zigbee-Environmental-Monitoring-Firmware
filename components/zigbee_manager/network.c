#include <inttypes.h>
#include "zigbee_manager.h"
#include "endpoints.h"
#include <stdlib.h>
#include <stdatomic.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_zigbee.h"
#include "freertos/task.h"
#include "nvs_flash.h"

static atomic_int status = ZIGBEE_STARTING;

static const char *TAG = "zems_network";
static const uint32_t channel_mask = 0x07fff800;  // 2.4 GHz，扫描信道 11–26。
enum {
    RETRY_DELAY_MS = 2000,  // 失败后的固定等待时间，扫描耗时另计
    RETRY_TICK_US = 250000,  // 等待期间每 250 ms 检查是否到达重试时刻
    RECOVERY_RESULT_CHECK_MS = 30000,  // 栈接受恢复请求后，下一次检查结果的间隔
    RESTORE_ATTEMPTS = 3,  // 原网络恢复失败次数达到此值后，转为扫描入网
    ZED_KEEP_ALIVE_MS = 4000,  // Zigbee 终端保活周期
    MIN_JOIN_LQI = 32,  // 入网和恢复时筛选候选父节点的最低 LQI
    ATTRIBUTE_REFRESH_US = 1000000,  // 每秒刷新本地 ZCL 属性，上报周期由接收端配置
};

// The SDK has one stack and its signal handler has no user context. Access
// commissioning state only from the stack task or while holding the stack lock.
static struct {
    esp_timer_handle_t timer;
    ezb_bdb_comm_mode_mask_t pending;
    int64_t due_us;
    unsigned restore_failures;
    bool parent_recovery;
    bool needs_local_leave;
    bool awaiting_bdb;
} network;

static const char *mode_name(ezb_bdb_comm_mode_mask_t mode)
{
    return mode == EZB_BDB_MODE_INITIALIZATION ? "initialize/restore" : "scan/join";
}

static void cancel_retry(void)
{
    network.pending = 0;
    if (esp_timer_is_active(network.timer)) {
        esp_timer_stop(network.timer);
    }
}

static void arm_timer(ezb_bdb_comm_mode_mask_t mode, unsigned delay_ms)
{
    if (network.pending) {
        return;
    }
    network.pending = mode;
    network.due_us = esp_timer_get_time() + (int64_t)delay_ms * 1000;
    // Tick only while waiting. A busy stack lock defers the attempt one tick.
    esp_err_t err = esp_timer_start_periodic(network.timer, RETRY_TICK_US);
    if (err != ESP_OK) {
        network.pending = 0;
        ESP_LOGE(TAG, "Cannot schedule %s: %s", mode_name(mode), esp_err_to_name(err));
        return;
    }
}

static void schedule_retry(ezb_bdb_comm_mode_mask_t mode)
{
    if (network.pending) {
        return;
    }
    arm_timer(mode, RETRY_DELAY_MS);
    if (network.pending) {
        ESP_LOGI(TAG, "Retry %s in %u ms", mode_name(mode), (unsigned)RETRY_DELAY_MS);
    }
}

static void retry_after_failure(ezb_bdb_comm_mode_mask_t mode)
{
    if (mode == EZB_BDB_MODE_INITIALIZATION && !ezb_bdb_is_factory_new()) {
        atomic_store(&status, ZIGBEE_RECOVERING);
        if (++network.restore_failures >= RESTORE_ATTEMPTS) {
            network.restore_failures = 0;
            mode = EZB_BDB_MODE_NETWORK_STEERING;
        }
    } else if (mode == EZB_BDB_MODE_NETWORK_STEERING && !ezb_bdb_is_factory_new()) {
        mode = EZB_BDB_MODE_INITIALIZATION;
    }
    schedule_retry(mode);
}

static void commission(ezb_bdb_comm_mode_mask_t mode)
{
    if (mode == EZB_BDB_MODE_NETWORK_STEERING && ezb_bdb_is_factory_new()) {
        atomic_store(&status, ZIGBEE_SEARCHING);
    }
    ESP_LOGI(TAG, "Starting %s", mode_name(mode));
    ezb_err_t err = ezb_bdb_start_top_level_commissioning(mode);
    if (err != EZB_ERR_NONE) {
        ESP_LOGW(TAG, "%s request rejected: 0x%x", mode_name(mode), (unsigned)err);
        retry_after_failure(mode);
    } else if (network.parent_recovery && !network.pending) {
        // A successful submission is not confirmation of a rejoin.
        network.awaiting_bdb = true;
        arm_timer(mode, RECOVERY_RESULT_CHECK_MS);
    }
}

static void retry_tick(void *arg)
{
    (void)arg;
    if (!esp_zigbee_lock_acquire(0)) {
        return;
    }
    if (network.pending && esp_timer_get_time() >= network.due_us) {
        ezb_bdb_comm_mode_mask_t mode = network.pending;
        cancel_retry();
        if (network.needs_local_leave && ezb_bdb_dev_joined()) {
            // Address the local ZED, not the coordinator. Keep the saved network
            // and wait for LEAVE(REJOIN) before starting BDB initialization.
            const ezb_zdo_nwk_mgmt_leave_req_t leave = {
                .dst_nwk_addr = ezb_get_short_address(), .field.rejoin = true,
            };
            ESP_LOGI(TAG, "Parent recovery: requesting local leave with rejoin");
            ezb_err_t err = ezb_zdo_nwk_mgmt_leave_req(&leave);
            if (err != EZB_ERR_NONE) {
                ESP_LOGW(TAG, "Local leave request rejected: 0x%x", (unsigned)err);
                schedule_retry(mode);
            } else if (network.needs_local_leave) {
                arm_timer(mode, RECOVERY_RESULT_CHECK_MS);
            }
        } else if (network.awaiting_bdb) {
            ezb_bdb_comm_status_t status = ezb_bdb_get_commissioning_status();
            ESP_LOGW(TAG, "Still waiting for %s result: BDB=0x%02x", mode_name(mode), status);
            if (status == EZB_BDB_STATUS_IN_PROGRESS) {
                arm_timer(mode, RECOVERY_RESULT_CHECK_MS);
            } else {
                network.awaiting_bdb = false;
                retry_after_failure(mode);
            }
        } else {
            network.needs_local_leave = false;
            commission(mode);
        }
    }
    esp_zigbee_lock_release();
}

static void log_online(const char *event)
{
    cancel_retry();
    atomic_store(&status, ZIGBEE_ONLINE);
    network.parent_recovery = false;
    network.needs_local_leave = false;
    network.awaiting_bdb = false;
    network.restore_failures = 0;
    ESP_LOGI(TAG, "%s: PAN=0x%04x channel=%u short=0x%04x RxOnWhenIdle=%u",
             event, ezb_nwk_get_panid(), ezb_nwk_get_current_channel(),
             ezb_get_short_address(), ezb_get_rx_on_when_idle());
}

static bool network_signal(const ezb_app_signal_t *signal)
{
    ezb_app_signal_type_t type = ezb_app_signal_get_type(signal);
    switch (type) {
    case EZB_ZDO_SIGNAL_SKIP_STARTUP: {
        ezb_extaddr_t ieee;
        ezb_get_extended_address(&ieee);
        ESP_LOGI(TAG, "ZED IEEE=0x%016" PRIx64, ieee.u64);
        const uint8_t sdk_min_join_lqi = ezb_nwk_get_min_join_lqi();
        ezb_nwk_set_min_join_lqi(MIN_JOIN_LQI);
        ESP_LOGI(TAG, "Join/rejoin min LQI=%u (SDK default=%u)",
                 (unsigned)ezb_nwk_get_min_join_lqi(), (unsigned)sdk_min_join_lqi);
        commission(EZB_BDB_MODE_INITIALIZATION);
        break;
    }
    case EZB_BDB_SIGNAL_DEVICE_FIRST_START:
    case EZB_BDB_SIGNAL_DEVICE_REBOOT:
    case EZB_BDB_SIGNAL_STEERING: {
        const ezb_bdb_signal_simple_params_t *result = ezb_app_signal_get_params(signal);
        if (network.awaiting_bdb) {
            cancel_retry();
            network.awaiting_bdb = false;
        }
        bool steering = type == EZB_BDB_SIGNAL_STEERING;
        if (!steering) {
            ESP_LOGI(TAG, "Startup BDB: event=%s status=0x%02x factory_new=%u joined=%u",
                     ezb_app_signal_to_string(type), result->status,
                     ezb_bdb_is_factory_new(), ezb_bdb_dev_joined());
        }
        if (result->status != EZB_BDB_STATUS_SUCCESS) {
            ESP_LOGW(TAG, "%s failed: BDB status=0x%02x", ezb_app_signal_to_string(type), result->status);
            retry_after_failure(steering ? EZB_BDB_MODE_NETWORK_STEERING : EZB_BDB_MODE_INITIALIZATION);
        } else if (ezb_bdb_dev_joined()) {
            log_online(steering ? "Joined network" : "Restored network");
        } else if (!steering && ezb_bdb_is_factory_new()) {
            cancel_retry();
            commission(EZB_BDB_MODE_NETWORK_STEERING);
        } else {
            retry_after_failure(steering ? EZB_BDB_MODE_NETWORK_STEERING : EZB_BDB_MODE_INITIALIZATION);
        }
        break;
    }
    case EZB_ZDO_SIGNAL_PARENT_LOST:
        atomic_store(&status, ZIGBEE_RECOVERING);
        ESP_LOGW(TAG, "Parent lost; recovering saved network");
        if (!network.parent_recovery) {
            network.parent_recovery = true;
            network.needs_local_leave = true;
            schedule_retry(EZB_BDB_MODE_INITIALIZATION);
        }
        break;
    case EZB_ZDO_SIGNAL_LEAVE: {
        const ezb_zdo_signal_leave_params_t *leave = ezb_app_signal_get_params(signal);
        cancel_retry();
        network.needs_local_leave = false;
        network.awaiting_bdb = false;
        network.parent_recovery = leave->leave_type == EZB_ZDO_LEAVE_TYPE_REJOIN;
        atomic_store(&status, network.parent_recovery ? ZIGBEE_RECOVERING : ZIGBEE_LEFT);
        if (network.parent_recovery) {
            ESP_LOGW(TAG, "Left with rejoin requested");
            schedule_retry(EZB_BDB_MODE_INITIALIZATION);
        } else {
            ESP_LOGW(TAG, "Left without rejoin; restart to commission again");
        }
        break;
    }
    default:
        break;
    }
    return true;
}

static esp_err_t configure_stack(const zigbee_manager_t *map)
{
    ezb_set_rx_on_when_idle(true);
    ezb_aps_secur_enable_distributed_security(false);
    // Primary set spans every 2.4 GHz Zigbee channel (11 through 26).
    esp_err_t err = esp_zigbee_err_to_esp(ezb_bdb_set_primary_channel_set(channel_mask));
    if (err == ESP_OK) {
        err = esp_zigbee_err_to_esp(ezb_app_signal_add_handler(network_signal));
    }
    if (err == ESP_OK) {
        err = endpoints_register(map);
    }
    return err;
}

static void report_tick(void *arg)
{
    if (esp_zigbee_lock_acquire(0)) {
        reporting_update(arg, zigbee_manager_status() == ZIGBEE_ONLINE && ezb_bdb_dev_joined());
        esp_zigbee_lock_release();
    }
}

static void network_task(void *arg)
{
    zigbee_manager_t *map = arg;
    const esp_zigbee_config_t config = {
        .device_config = {
            .device_type = EZB_NWK_DEVICE_TYPE_END_DEVICE,
            // 父节点失联判定超时为 2 分钟，保活周期定义在文件开头。
            .zed_config = {.ed_timeout = EZB_NWK_ED_TIMEOUT_2MIN, .keep_alive = ZED_KEEP_ALIVE_MS},
        },
        .platform_config = {
            .storage_partition_name = "nvs",
            .radio_config.radio_mode = ESP_ZIGBEE_RADIO_MODE_NATIVE,
        },
    };
    const esp_timer_create_args_t timer_args = {
        .callback = retry_tick, .name = "zb_retry", .skip_unhandled_events = true,
    };
    esp_timer_handle_t report_timer = NULL;
    const esp_timer_create_args_t report_args = {
        .callback = report_tick, .arg = map, .name = "zb_report", .skip_unhandled_events = true,
    };
    ESP_LOGI(TAG, "Initializing always-on End Device, native radio");
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS init failed: %s (network data preserved)", esp_err_to_name(err));
        goto done;
    }
    err = esp_zigbee_init(&config);
    if (err != ESP_OK) {
        goto done;
    }
    err = esp_timer_create(&timer_args, &network.timer);
    if (err == ESP_OK) {
        err = configure_stack(map);
    }
    if (err == ESP_OK) {
        err = esp_zigbee_start(false);
    }
    if (err == ESP_OK && map->count) {
        err = esp_timer_create(&report_args, &report_timer);
        if (err == ESP_OK) {
            err = esp_timer_start_periodic(report_timer, ATTRIBUTE_REFRESH_US);
        }
    }
    if (err == ESP_OK) {
        err = esp_zigbee_launch_mainloop();
    }
    if (report_timer) {
        esp_timer_stop_blocking(report_timer, portMAX_DELAY);
        esp_timer_delete(report_timer);
    }
    if (network.timer) {
        esp_timer_stop_blocking(network.timer, portMAX_DELAY);
        esp_timer_delete(network.timer);
        network.timer = NULL;
    }
    atomic_store(&status, ZIGBEE_STOPPED);
    esp_zigbee_deinit();
done:
    atomic_store(&status, ZIGBEE_STOPPED);
    ESP_LOGE(TAG, "Network task stopped: %s", esp_err_to_name(err));
    vTaskDelete(NULL);
}

esp_err_t zigbee_manager_start(const sensor_manager_t *sensors, zigbee_manager_t **out)
{
    *out = NULL;
    zigbee_manager_t *map;
    esp_err_t err = endpoints_snapshot(sensors, &map);
    if (err != ESP_OK) {
        atomic_store(&status, ZIGBEE_STOPPED);
        return err;
    }
    if (xTaskCreate(network_task, "zigbee", 6144, map, 5, NULL) != pdPASS) {
        free(map);
        atomic_store(&status, ZIGBEE_STOPPED);
        return ESP_ERR_NO_MEM;
    }
    *out = map;
    return ESP_OK;
}

zigbee_status_t zigbee_manager_status(void)
{
    return atomic_load(&status);
}

static void reset_on_stack(void *context)
{
    (void)context;
    ESP_LOGW(TAG, "Clearing Zigbee datasets and rebooting");
    esp_zigbee_factory_reset();
}

esp_err_t zigbee_manager_request_reset(void)
{
    const zigbee_status_t current = zigbee_manager_status();
    if (current == ZIGBEE_STARTING || current == ZIGBEE_STOPPED) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_zigbee_task_queue_post(reset_on_stack, NULL);
}
