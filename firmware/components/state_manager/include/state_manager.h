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

#define STATE_CMD_ID_MAX        40
#define STATE_ERROR_MSG_MAX     64
#define STATE_IP_ADDR_MAX       16
#define STATE_RESET_REASON_MAX  16

typedef enum {
    AC_CMD_STATE_IDLE = 0,
    AC_CMD_STATE_SENDING,
    AC_CMD_STATE_SENT,
    AC_CMD_STATE_FAILED,
} ac_command_state_t;

typedef enum {
    AC_OBSERVED_UNKNOWN = 0,    /* Phase 1 fixed unknown; Phase 2 IMU classifier populates */
    AC_OBSERVED_OFF,
    AC_OBSERVED_RUNNING,
} ac_observed_state_t;

typedef struct {
    ac_state_t target_state;
    ac_command_state_t command_state;
    ac_observed_state_t observed_state;
    float confidence;
    char last_command_id[STATE_CMD_ID_MAX];
    char last_error[STATE_ERROR_MSG_MAX];
    char protocol_name[AC_PROTOCOL_NAME_MAX];
    bool wifi_configured;
    bool wifi_connected;
    int8_t wifi_rssi;
    char ip_addr[STATE_IP_ADDR_MAX];
    bool mqtt_configured;
    bool mqtt_connected;
    bool time_synced;
    char reset_reason[STATE_RESET_REASON_MAX];
} system_state_snapshot_t;

typedef void (*state_change_cb_t)(const system_state_snapshot_t *snapshot, void *ctx);

esp_err_t state_manager_init(const ac_state_t *initial_target, const char *protocol_name);
esp_err_t state_manager_register_listener(state_change_cb_t cb, void *ctx);

void state_manager_get_snapshot(system_state_snapshot_t *out_snapshot);

void state_manager_set_target(const ac_state_t *target_state);
void state_manager_set_protocol(const char *protocol_name);
void state_manager_set_command_status(ac_command_state_t cmd_state,
                                      const char *command_id,
                                      const char *error_msg);
void state_manager_set_observed(ac_observed_state_t observed, float confidence);
void state_manager_set_wifi_status(bool configured, bool connected, int8_t rssi, const char *ip_addr);
void state_manager_set_mqtt_status(bool configured, bool connected);
void state_manager_set_time_synced(bool synced);

const char *state_command_state_to_str(ac_command_state_t state);
const char *state_observed_state_to_str(ac_observed_state_t state);

#ifdef __cplusplus
}
#endif

#endif /* STATE_MANAGER_H */
