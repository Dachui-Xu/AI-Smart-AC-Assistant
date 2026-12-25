#ifndef STATE_MANAGER_H
#define STATE_MANAGER_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "ac_protocol.h"
#include "ac_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file state_manager.h
 * @brief Thread-safe central state repository shared by AC, Wi-Fi, MQTT, CLI, and LVGL UI.
 *
 * Design principle:
 *   Strictly separates desired target_state (last command sent) from physical
 *   observed_state + confidence. Phase 1 keeps observed_state = AC_OBSERVED_UNKNOWN;
 *   Phase 2 (QMI8658A IMU airflow/vibration detector) simply calls
 *   state_manager_set_observed() without modifying MQTT or UI plumbing.
 */

#define STATE_CMD_ID_MAX        40
#define STATE_ERROR_MSG_MAX     64
#define STATE_IP_ADDR_MAX       16
#define STATE_RESET_REASON_MAX  16

/** Execution lifecycle state of the latest control command. */
typedef enum {
    AC_CMD_STATE_IDLE = 0,      /**< No command currently executing */
    AC_CMD_STATE_SENDING,       /**< IR frame is being transmitted */
    AC_CMD_STATE_SENT,          /**< Last IR frame transmitted successfully */
    AC_CMD_STATE_FAILED,        /**< Last command failed validation or IR transmission */
} ac_command_state_t;

/** Independently sensed physical AC status (populated in Phase 2 via onboard IMU). */
typedef enum {
    AC_OBSERVED_UNKNOWN = 0,    /**< Phase 1 default; no physical feedback sensor active */
    AC_OBSERVED_OFF,            /**< Sensor confirms AC unit is idle/off */
    AC_OBSERVED_RUNNING,        /**< Sensor confirms AC unit is physically running */
} ac_observed_state_t;

/** Currently highlighted local menu item navigated by the onboard BOOT button. */
typedef enum {
    AC_FOCUS_NONE = 0,          /**< Normal dashboard view (no active button selection) */
    AC_FOCUS_POWER,             /**< Power ON/OFF toggle */
    AC_FOCUS_TEMP,              /**< Target temperature (16..30 C) */
    AC_FOCUS_MODE,              /**< Operating mode (auto/cool/dry/fan/heat) */
    AC_FOCUS_FAN,               /**< Fan speed (auto/low/medium/high) */
    AC_FOCUS_SWING,             /**< Vertical louver swing */
    AC_FOCUS_PROTO,             /**< Active IR protocol adapter */
    AC_FOCUS_COUNT,
} ac_focus_item_t;

/** Immutable value-copied snapshot of full controller state for lock-free UI/MQTT reads. */
typedef struct {
    ac_state_t target_state;                /**< Logical target AC settings */
    ac_command_state_t command_state;       /**< Latest IR command execution status */
    ac_observed_state_t observed_state;     /**< Physically observed running state (Phase 2) */
    float confidence;                       /**< Observation confidence score [0.0, 1.0] */
    char last_command_id[STATE_CMD_ID_MAX]; /**< Most recent command_id processed */
    char last_error[STATE_ERROR_MSG_MAX];   /**< Empty string when healthy; short error code otherwise */
    char protocol_name[AC_PROTOCOL_NAME_MAX]; /**< Active IR protocol adapter name */
    bool wifi_configured;                   /**< True if Wi-Fi SSID is provisioned */
    bool wifi_connected;                    /**< True if STA has acquired an IPv4 address */
    int8_t wifi_rssi;                       /**< Last sampled Wi-Fi RSSI in dBm */
    char ip_addr[STATE_IP_ADDR_MAX];        /**< Dotted-quad IPv4 string when connected */
    bool mqtt_configured;                   /**< True if MQTT broker URI is provisioned */
    bool mqtt_connected;                    /**< True if MQTT session is currently online */
    bool time_synced;                       /**< True once SNTP has synchronized wall-clock time */
    char reset_reason[STATE_RESET_REASON_MAX]; /**< Boot reset reason string for diagnostics */
    ac_focus_item_t focus_item;             /**< Active BOOT button menu focus (RAM-only) */
    uint32_t battery_mv;                    /**< Sampled Li-ion battery voltage in mV (0 = unknown) */
    bool battery_low;                       /**< True when connected battery is below warning threshold */
} system_state_snapshot_t;

/** Listener callback invoked outside the state mutex whenever any field changes. */
typedef void (*state_change_cb_t)(const system_state_snapshot_t *snapshot, void *ctx);

/** Initialize the state repository with persisted boot state and capture esp_reset_reason(). */
esp_err_t state_manager_init(const ac_state_t *initial_target, const char *protocol_name);

/** Register a state-change observer (e.g., ui_manager_request_refresh); up to 4 listeners. */
esp_err_t state_manager_register_listener(state_change_cb_t cb, void *ctx);

/** Atomically copy the current system state into @p out_snapshot (thread-safe). */
void state_manager_get_snapshot(system_state_snapshot_t *out_snapshot);

/** Update desired target AC state and notify registered listeners. */
void state_manager_set_target(const ac_state_t *target_state);

/** Update active IR protocol adapter name and notify listeners. */
void state_manager_set_protocol(const char *protocol_name);

/** Update latest command execution status, command_id, and optional error description. */
void state_manager_set_command_status(ac_command_state_t cmd_state,
                                      const char *command_id,
                                      const char *error_msg);

/** Phase 2 extension hook: publish physically sensed AC running state and confidence [0, 1]. */
void state_manager_set_observed(ac_observed_state_t observed, float confidence);

/** Update Wi-Fi provisioning/connection state, RSSI, and IPv4 address string. */
void state_manager_set_wifi_status(bool configured, bool connected, int8_t rssi, const char *ip_addr);

/** Update MQTT configuration and broker connection status. */
void state_manager_set_mqtt_status(bool configured, bool connected);

/** Mark whether wall-clock time has been synchronized via SNTP. */
void state_manager_set_time_synced(bool synced);

/** Update the active local BOOT-button menu highlight (RAM-only) and notify UI listeners. */
void state_manager_set_focus(ac_focus_item_t focus);

/** Update sampled Li-ion battery voltage (mV) and low-battery warning flag. */
void state_manager_set_battery(uint32_t voltage_mv, bool low_battery);

/** Convert command execution state enum to lowercase status string. */
const char *state_command_state_to_str(ac_command_state_t state);

/** Convert observed physical state enum to lowercase string ("unknown", "off", "running"). */
const char *state_observed_state_to_str(ac_observed_state_t state);

/** Convert BOOT-button focus enum to short uppercase label for LCD footer hints. */
const char *state_focus_item_to_str(ac_focus_item_t focus);

#ifdef __cplusplus
}
#endif

#endif /* STATE_MANAGER_H */
