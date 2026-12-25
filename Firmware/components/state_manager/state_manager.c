/**
 * @file state_manager.c
 * @brief Thread-safe system state store and deadlock-free observer notification bus.
 *
 * Locking discipline:
 *   - All reads/writes of s_state hold s_mutex for a few microseconds only.
 *   - Mutators take a local stack copy of s_state and release s_mutex BEFORE
 *     invoking registered listeners (e.g., ui_manager_request_refresh), so
 *     listeners may safely acquire their own locks or call state_manager_get_snapshot().
 */

#include "state_manager.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "esp_log.h"
#include "esp_system.h"

static const char *TAG = "state_manager";

#define MAX_LISTENERS 4

typedef struct {
    state_change_cb_t cb;
    void *ctx;
} listener_entry_t;

static StaticSemaphore_t s_mutex_buf;
static SemaphoreHandle_t s_mutex = NULL;
static system_state_snapshot_t s_state;
static listener_entry_t s_listeners[MAX_LISTENERS];
static size_t s_listener_count = 0;

static const char *reset_reason_to_str(esp_reset_reason_t reason)
{
    switch (reason) {
        case ESP_RST_POWERON:   return "poweron";
        case ESP_RST_SW:        return "software";
        case ESP_RST_PANIC:     return "panic";
        case ESP_RST_INT_WDT:   return "int_wdt";
        case ESP_RST_TASK_WDT:  return "task_wdt";
        case ESP_RST_WDT:       return "wdt";
        case ESP_RST_DEEPSLEEP: return "deepsleep";
        case ESP_RST_BROWNOUT:  return "brownout";
        case ESP_RST_USB:       return "usb";
        default:                return "unknown";
    }
}

static void notify_listeners(const system_state_snapshot_t *snapshot)
{
    /* Copy listener table under lock, then invoke callbacks outside mutex to prevent deadlock. */
    listener_entry_t local_listeners[MAX_LISTENERS];
    size_t count = 0;

    if (s_mutex == NULL) {
        return;
    }

    if (xSemaphoreTake(s_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        count = s_listener_count;
        memcpy(local_listeners, s_listeners, count * sizeof(listener_entry_t));
        xSemaphoreGive(s_mutex);
    }

    for (size_t i = 0; i < count; i++) {
        if (local_listeners[i].cb != NULL) {
            local_listeners[i].cb(snapshot, local_listeners[i].ctx);
        }
    }
}

esp_err_t state_manager_init(const ac_state_t *initial_target, const char *protocol_name)
{
    if (s_mutex == NULL) {
        s_mutex = xSemaphoreCreateMutexStatic(&s_mutex_buf);
        if (s_mutex == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    memset(&s_state, 0, sizeof(s_state));
    if (initial_target != NULL) {
        s_state.target_state = *initial_target;
    } else {
        ac_state_init_default(&s_state.target_state);
    }
    s_state.command_state = AC_CMD_STATE_IDLE;
    s_state.observed_state = AC_OBSERVED_UNKNOWN;
    s_state.confidence = 0.0f;
    snprintf(s_state.protocol_name, sizeof(s_state.protocol_name), "%s",
             (protocol_name != NULL && protocol_name[0] != '\0') ? protocol_name : "gree_yaw1f");
    snprintf(s_state.reset_reason, sizeof(s_state.reset_reason), "%s",
             reset_reason_to_str(esp_reset_reason()));
    xSemaphoreGive(s_mutex);

    ESP_LOGI(TAG, "Initialized (reset_reason=%s, protocol=%s)",
             s_state.reset_reason, s_state.protocol_name);
    return ESP_OK;
}

esp_err_t state_manager_register_listener(state_change_cb_t cb, void *ctx)
{
    if (cb == NULL || s_mutex == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t err = ESP_ERR_NO_MEM;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_listener_count < MAX_LISTENERS) {
        s_listeners[s_listener_count].cb = cb;
        s_listeners[s_listener_count].ctx = ctx;
        s_listener_count++;
        err = ESP_OK;
    }
    xSemaphoreGive(s_mutex);
    return err;
}

void state_manager_get_snapshot(system_state_snapshot_t *out_snapshot)
{
    if (out_snapshot == NULL || s_mutex == NULL) {
        return;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    *out_snapshot = s_state;
    xSemaphoreGive(s_mutex);
}

void state_manager_set_target(const ac_state_t *target_state)
{
    if (target_state == NULL || s_mutex == NULL) {
        return;
    }
    system_state_snapshot_t snap;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_state.target_state = *target_state;
    snap = s_state;
    xSemaphoreGive(s_mutex);
    notify_listeners(&snap);
}

void state_manager_set_protocol(const char *protocol_name)
{
    if (protocol_name == NULL || s_mutex == NULL) {
        return;
    }
    system_state_snapshot_t snap;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    snprintf(s_state.protocol_name, sizeof(s_state.protocol_name), "%s", protocol_name);
    snap = s_state;
    xSemaphoreGive(s_mutex);
    notify_listeners(&snap);
}

void state_manager_set_command_status(ac_command_state_t cmd_state,
                                      const char *command_id,
                                      const char *error_msg)
{
    if (s_mutex == NULL) {
        return;
    }
    system_state_snapshot_t snap;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_state.command_state = cmd_state;
    if (command_id != NULL && command_id[0] != '\0') {
        snprintf(s_state.last_command_id, sizeof(s_state.last_command_id), "%s", command_id);
    }
    snprintf(s_state.last_error, sizeof(s_state.last_error), "%s",
             (error_msg != NULL) ? error_msg : "");
    snap = s_state;
    xSemaphoreGive(s_mutex);
    notify_listeners(&snap);
}

void state_manager_set_observed(ac_observed_state_t observed, float confidence)
{
    if (s_mutex == NULL) {
        return;
    }
    system_state_snapshot_t snap;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_state.observed_state = observed;
    s_state.confidence = confidence;
    snap = s_state;
    xSemaphoreGive(s_mutex);
    notify_listeners(&snap);
}

void state_manager_set_wifi_status(bool configured, bool connected, int8_t rssi, const char *ip_addr)
{
    if (s_mutex == NULL) {
        return;
    }
    system_state_snapshot_t snap;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_state.wifi_configured = configured;
    s_state.wifi_connected = connected;
    s_state.wifi_rssi = rssi;
    snprintf(s_state.ip_addr, sizeof(s_state.ip_addr), "%s",
             (ip_addr != NULL) ? ip_addr : "");
    snap = s_state;
    xSemaphoreGive(s_mutex);
    notify_listeners(&snap);
}

void state_manager_set_mqtt_status(bool configured, bool connected)
{
    if (s_mutex == NULL) {
        return;
    }
    system_state_snapshot_t snap;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_state.mqtt_configured = configured;
    s_state.mqtt_connected = connected;
    snap = s_state;
    xSemaphoreGive(s_mutex);
    notify_listeners(&snap);
}

void state_manager_set_time_synced(bool synced)
{
    if (s_mutex == NULL) {
        return;
    }
    system_state_snapshot_t snap;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_state.time_synced = synced;
    snap = s_state;
    xSemaphoreGive(s_mutex);
    notify_listeners(&snap);
}

void state_manager_set_focus(ac_focus_item_t focus)
{
    if (s_mutex == NULL || focus >= AC_FOCUS_COUNT) {
        return;
    }
    system_state_snapshot_t snap;
    bool changed = false;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_state.focus_item != focus) {
        s_state.focus_item = focus;
        snap = s_state;
        changed = true;
    }
    xSemaphoreGive(s_mutex);
    if (changed) {
        notify_listeners(&snap);
    }
}

void state_manager_set_battery(uint32_t voltage_mv, bool low_battery)
{
    if (s_mutex == NULL) {
        return;
    }
    system_state_snapshot_t snap;
    bool changed = false;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_state.battery_mv != voltage_mv || s_state.battery_low != low_battery) {
        s_state.battery_mv = voltage_mv;
        s_state.battery_low = low_battery;
        snap = s_state;
        changed = true;
    }
    xSemaphoreGive(s_mutex);
    if (changed) {
        notify_listeners(&snap);
    }
}

const char *state_command_state_to_str(ac_command_state_t state)
{
    switch (state) {
        case AC_CMD_STATE_IDLE:     return "idle";
        case AC_CMD_STATE_SENDING:  return "sending";
        case AC_CMD_STATE_SENT:     return "sent";
        case AC_CMD_STATE_FAILED:   return "failed";
        default:                    return "unknown";
    }
}

const char *state_observed_state_to_str(ac_observed_state_t state)
{
    switch (state) {
        case AC_OBSERVED_OFF:       return "off";
        case AC_OBSERVED_RUNNING:   return "running";
        case AC_OBSERVED_UNKNOWN:
        default:                    return "unknown";
    }
}

const char *state_focus_item_to_str(ac_focus_item_t focus)
{
    switch (focus) {
        case AC_FOCUS_POWER:    return "PWR";
        case AC_FOCUS_TEMP:     return "TEMP";
        case AC_FOCUS_MODE:     return "MODE";
        case AC_FOCUS_FAN:      return "FAN";
        case AC_FOCUS_SWING:    return "SWING";
        case AC_FOCUS_PROTO:    return "PROTO";
        case AC_FOCUS_NONE:
        default:                return "";
    }
}
