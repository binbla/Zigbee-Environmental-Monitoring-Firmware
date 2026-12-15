#include "board_ui.h"
#include <stdatomic.h>
#include "board_config.h"
#include "zigbee_manager.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "led_strip.h"
#include "sdkconfig.h"

enum {
    POLL_MS = 20,  // 按键轮询间隔和灯号刷新步长
    DEBOUNCE_US = 40000,  // 输入稳定 40 ms 后确认按下或松开
    RESET_HOLD_US = 5000000,  // 长按 5 秒达到阈值，松手后执行配网重置
    TEST_STEP_US = 500000,  // 开机 RGB 自检每种颜色亮 500 ms
};
static const char *TAG = "board_ui";
static atomic_int sensor_status = BOARD_SENSORS_CHECKING;
static const uint32_t startup_colors[] = {0x400000, 0x004000, 0x000040};

void board_ui_set_sensor_status(board_sensor_status_t status)
{
    atomic_store(&sensor_status, status);
}

static uint32_t status_color(int64_t now, int64_t since_start, bool reset_armed)
{
    if (reset_armed) {
        return now % 240000 < 120000 ? 0x400000 : 0;
    }
    const size_t step = since_start / TEST_STEP_US;
    if (step < sizeof(startup_colors) / sizeof(startup_colors[0])) {
        return startup_colors[step];
    }

    const zigbee_status_t network = zigbee_manager_status();
    const board_sensor_status_t sensors = atomic_load(&sensor_status);
    const int64_t phase = now % 2000000;
    const bool double_pulse = phase < 160000 || (phase >= 320000 && phase < 480000);
    if (network == ZIGBEE_STOPPED || sensors == BOARD_SENSORS_INIT_FAILED) {
        return 0x300000;
    }
    switch (network) {
    case ZIGBEE_STARTING: return 0x101010;
    case ZIGBEE_SEARCHING: return now % 1000000 < 500000 ? 0x000028 : 0;
    case ZIGBEE_RECOVERING: return now % 1000000 < 500000 ? 0x281800 : 0;
    case ZIGBEE_LEFT: return double_pulse ? 0x000028 : 0;
    case ZIGBEE_ONLINE:
        switch (sensors) {
        case BOARD_SENSORS_CHECKING: return 0x101010;
        case BOARD_SENSORS_OK: return 0x002000;
        case BOARD_SENSORS_MISSING: return phase < 200000 ? 0x200028 : 0;
        case BOARD_SENSORS_DEGRADED: return double_pulse ? 0x280800 : 0;
        case BOARD_SENSORS_INIT_FAILED: break;
        }
        break;
    case ZIGBEE_STOPPED: break;
    }
    return 0;
}

static void ui_task(void *arg)
{
    (void)arg;
    const led_strip_config_t pixels = {
        .strip_gpio_num = BOARD_RGB_GPIO,
        .max_leds = 1,
        .led_model = LED_MODEL_WS2812,
#ifdef CONFIG_ZEMS_LED_ORDER_RGB
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_RGB,
#else
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
#endif
    };
    // 使用 32 MHz 晶振作为 RMT 时钟源，分辨率设为 32 MHz，可精确分频。
    const led_strip_rmt_config_t rmt = {
        .clk_src = RMT_CLK_SRC_XTAL,
        .resolution_hz = 32000000,
    };
    led_strip_handle_t led = NULL;
    esp_err_t err = led_strip_new_rmt_device(&pixels, &rmt, &led);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "RGB initialization failed: %s", esp_err_to_name(err));
        led = NULL;
    } else {
        ESP_LOGI(TAG, "GPIO%d RGB self-test: red, green, blue", BOARD_RGB_GPIO);
    }
    const int64_t started = esp_timer_get_time();
    uint32_t last_color = UINT32_MAX;
    bool saw_release = false;
    bool raw_pressed = gpio_get_level(BOARD_BOOT_GPIO) == 0;
    bool pressed = raw_pressed;
    int64_t raw_since = esp_timer_get_time();
    int64_t pressed_since = raw_since;
    bool reset_armed = false;
    bool reset_queued = false;

    while (true) {
        const int64_t now = esp_timer_get_time();
        const bool pin_pressed = gpio_get_level(BOARD_BOOT_GPIO) == 0;
        if (pin_pressed != raw_pressed) {
            raw_pressed = pin_pressed;
            raw_since = now;
        }
        if (now - raw_since >= DEBOUNCE_US) {
            if (pressed != raw_pressed) {
                if (!raw_pressed && saw_release && !reset_queued &&
                    raw_since - pressed_since >= RESET_HOLD_US) {
                    reset_armed = true;
                }
                pressed = raw_pressed;
                pressed_since = raw_since;
            }
            if (!pressed) {
                saw_release = true;
                if (reset_armed) {
                    // Let GPIO9 return high before the SDK restarts the chip.
                    err = zigbee_manager_request_reset();
                    reset_queued = err == ESP_OK;
                    if (!reset_queued) {
                        ESP_LOGW(TAG, "Zigbee reset request failed: %s", esp_err_to_name(err));
                    }
                    reset_armed = false;
                }
            } else if (saw_release && !reset_queued && !reset_armed &&
                       now - pressed_since >= RESET_HOLD_US) {
                reset_armed = true;
                ESP_LOGW(TAG, "Release BOOT to reset Zigbee");
            }
        }

        const uint32_t color = status_color(now, now - started, reset_armed || reset_queued);
        if (led && color != last_color) {
            err = led_strip_set_pixel(led, 0, (color >> 16) & 0xff, (color >> 8) & 0xff, color & 0xff);
            if (err == ESP_OK) {
                err = led_strip_refresh(led);
            }
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "RGB update failed: %s", esp_err_to_name(err));
                led_strip_del(led);
                led = NULL;
            }
            last_color = color;
        }
        vTaskDelay(pdMS_TO_TICKS(POLL_MS) > 0 ? pdMS_TO_TICKS(POLL_MS) : 1);
    }
}

esp_err_t board_ui_start(void)
{
    const gpio_config_t boot = {
        .pin_bit_mask = 1ULL << BOARD_BOOT_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    esp_err_t err = gpio_config(&boot);
    if (err != ESP_OK) {
        return err;
    }
    return xTaskCreate(ui_task, "board_ui", 3072, NULL, 3, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
