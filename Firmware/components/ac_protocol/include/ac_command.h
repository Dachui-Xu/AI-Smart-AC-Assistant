#ifndef AC_COMMAND_H
#define AC_COMMAND_H

#include <stdbool.h>
#include <stdint.h>

#include "ac_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file ac_command.h
 * @brief Partial-patch control command contract shared by MQTT, CLI, and button inputs.
 *
 * Commands use a field_mask + patch design so callers can change a single
 * attribute (e.g., temperature only) while preserving all other fields in the
 * controller's current target ac_state_t.
 */

#define AC_COMMAND_ID_MAX   40  /**< Maximum command_id string buffer size including NUL */

/** Origin of a control command for audit logging and MQTT ACK routing. */
typedef enum {
    AC_CMD_SOURCE_MQTT = 0,     /**< Remote JSON command received on <prefix>/cmd */
    AC_CMD_SOURCE_CLI,          /**< Local USB Serial/JTAG console command */
    AC_CMD_SOURCE_BUTTON,       /**< Onboard BOOT physical button press */
} ac_command_source_t;

/** Execution outcome published back on <prefix>/ack. */
typedef enum {
    AC_ACK_OK = 0,              /**< Validated, IR frame transmitted, state updated */
    AC_ACK_ERROR,               /**< Protocol encode or IR hardware transmission failure */
    AC_ACK_EXPIRED,             /**< Rejected because expires_at < current SNTP epoch */
    AC_ACK_INVALID,             /**< Rejected due to invalid/out-of-range fields */
    AC_ACK_DUPLICATE,           /**< Ignored because command_id was already executed recently */
} ac_ack_status_t;

/** Bitmask indicating which fields in ac_command_t::patch are explicitly specified. */
#define AC_FIELD_POWER      (1U << 0)   /**< Apply patch.power */
#define AC_FIELD_MODE       (1U << 1)   /**< Apply patch.mode */
#define AC_FIELD_TEMP       (1U << 2)   /**< Apply patch.temperature_c */
#define AC_FIELD_FAN        (1U << 3)   /**< Apply patch.fan_speed */
#define AC_FIELD_SWING_V    (1U << 4)   /**< Apply patch.swing_v */
#define AC_FIELD_SWING_H    (1U << 5)   /**< Apply patch.swing_h */
#define AC_FIELD_TURBO      (1U << 6)   /**< Apply patch.turbo */
#define AC_FIELD_SLEEP      (1U << 7)   /**< Apply patch.sleep */
#define AC_FIELD_LIGHT      (1U << 8)   /**< Apply patch.light */
#define AC_FIELD_ECONO      (1U << 9)   /**< Apply patch.econo */
#define AC_FIELD_TOGGLE_PWR (1U << 15)  /**< Invert current power state (used by BOOT button) */

/** Command envelope enqueued to ac_manager's single worker task. */
typedef struct {
    ac_command_source_t source;         /**< Command producer */
    char command_id[AC_COMMAND_ID_MAX]; /**< Unique ID for idempotent deduplication and ACK */
    int64_t expires_at;                 /**< Unix epoch seconds; 0 disables expiration check */
    uint32_t field_mask;                /**< Bitwise OR of AC_FIELD_* flags */
    ac_state_t patch;                   /**< Values for bits selected in field_mask */
} ac_command_t;

/** Convert ACK status enum to lowercase JSON string ("ok", "duplicate", etc.). */
const char *ac_ack_status_to_str(ac_ack_status_t status);

#ifdef __cplusplus
}
#endif

#endif /* AC_COMMAND_H */
