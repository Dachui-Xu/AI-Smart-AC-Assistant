/**
 * @file main.c
 * @brief Application entry point wiring Phase 1 subsystems together in dependency order.
 *
 * Wiring map (decoupled via callbacks so components stay independent):
 *   - state_manager --(on_state_changed)--> ui_manager (throttled LVGL refresh)
 *   - mqtt_service  --(on_mqtt_command)---> ac_manager (serialized worker queue)
 *   - wifi_manager  --(on_wifi_ip_changed)-> mqtt_service (start/stop broker client)
 *
 * Fault tolerance:
 *   Only NVS and state_manager failures abort via ESP_ERROR_CHECK; display, IR RX,
 *   Wi-Fi, and MQTT degrade gracefully so USB CLI recovery remains accessible.
 */

#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_err.h"
#include "esp_log.h"
#include "sdkconfig.h"
#if CONFIG_PM_ENABLE
#include "esp_pm.h"
#endif

#include "ac_manager.h"
#include "cli_console.h"
#include "config_store.h"
#include "device_hw.h"
#include "ir_driver.h"
#include "mqtt_service.h"
#include "state_manager.h"
#include "ui_manager.h"
#include "wifi_manager.h"

static const char *TAG = "app_main";

/* Bridge: state repository updates -> non-blocking LVGL UI refresh request. */
static void on_state_changed(const system_state_snapshot_t *snapshot, void *ctx)
{
    (void)ctx;
    ui_manager_request_refresh(snapshot);
}

/* Bridge: validated MQTT JSON commands -> ac_manager serialized worker queue. */
static esp_err_t on_mqtt_command(const ac_command_t *cmd, void *ctx)
{
    (void)ctx;
    return ac_manager_submit_command(cmd);
}

/* Bridge: Wi-Fi IPv4 up/down events -> MQTT client lifecycle start/stop. */
static void on_wifi_ip_changed(bool connected, void *ctx)
{
    (void)ctx;
    mqtt_service_on_network_state(connected);
}

/* Bridge: battery ADC monitor updates -> state repository (and LVGL dashboard). */
static void on_battery_updated(uint32_t voltage_mv, bool low_battery, void *ctx)
{
    (void)ctx;
    state_manager_set_battery(voltage_mv, low_battery);
}

void app_main(void)
{
    ESP_LOGI(TAG, "=== AI Smart AC Assistant (Phase 1) Booting ===");

#if CONFIG_PM_ENABLE
    esp_pm_config_t pm_cfg = {
        .max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .min_freq_mhz = 40,
#if CONFIG_AC_ENABLE_AUTO_LIGHT_SLEEP && CONFIG_FREERTOS_USE_TICKLESS_IDLE
        .light_sleep_enable = true,
#else
        .light_sleep_enable = false,
#endif
    };
    esp_err_t pm_err = esp_pm_configure(&pm_cfg);
    if (pm_err == ESP_OK) {
        ESP_LOGI(TAG, "Power management configured (CPU %d..%d MHz, auto_light_sleep=%s)",
                 pm_cfg.min_freq_mhz, pm_cfg.max_freq_mhz,
                 pm_cfg.light_sleep_enable ? "on" : "off");
    } else {
        ESP_LOGW(TAG, "esp_pm_configure failed: %s", esp_err_to_name(pm_err));
    }
#endif

    /* 1. Persistent configuration storage (unrecoverable if NVS fails). */
    ESP_ERROR_CHECK(config_store_init());

    ac_persisted_config_t persisted_ac;
    ESP_ERROR_CHECK(config_store_load_ac(&persisted_ac));

    /* 2. Thread-safe global state repository. */
    ESP_ERROR_CHECK(state_manager_init(&persisted_ac.target_state, persisted_ac.protocol_name));

    /* 3. LCD + LVGL 9 dashboard (degrade gracefully if display fails). */
    esp_err_t err = ui_manager_init();
    if (err == ESP_OK) {
        state_manager_register_listener(on_state_changed, NULL);
    } else {
        ESP_LOGE(TAG, "UI init failed (%s); continuing headless", esp_err_to_name(err));
    }

    /* 3b. Onboard battery ADC (GPIO1) and WS2812B status LED (GPIO38). */
    err = device_hw_init();
    if (err == ESP_OK) {
        device_hw_register_battery_cb(on_battery_updated, NULL);
    } else {
        ESP_LOGW(TAG, "Device HW (battery/LED) init failed: %s", esp_err_to_name(err));
    }

    /* 4. Infrared TX/RX hardware drivers (RMT). */
    err = ir_tx_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "IR TX init failed: %s", esp_err_to_name(err));
    }

    err = ir_rx_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "IR RX init failed (%s); learning mode unavailable", esp_err_to_name(err));
    }

    /* 5. MQTT client & AC controller worker task. */
    err = mqtt_service_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "MQTT service init failed: %s", esp_err_to_name(err));
    }

    err = ac_manager_init(persisted_ac.protocol_name);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "AC manager init failed: %s", esp_err_to_name(err));
    } else {
        mqtt_service_register_cmd_callback(on_mqtt_command, NULL);
    }

    /* 6. Wi-Fi station manager & SNTP. */
    err = wifi_manager_init();
    if (err == ESP_OK) {
        wifi_manager_register_ip_callback(on_wifi_ip_changed, NULL);
        err = wifi_manager_start();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Wi-Fi start returned %s", esp_err_to_name(err));
        }
    } else {
        ESP_LOGE(TAG, "Wi-Fi manager init failed: %s", esp_err_to_name(err));
    }

    /* 7. Interactive USB Serial/JTAG console for provisioning and bench diagnostics. */
    err = cli_console_start();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "CLI console start failed: %s", esp_err_to_name(err));
    }

    ESP_LOGI(TAG, "System initialization complete");
}
