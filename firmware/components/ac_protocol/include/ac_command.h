#ifndef AC_COMMAND_H
#define AC_COMMAND_H

#include <stdbool.h>
#include <stdint.h>

#include "ac_state.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AC_COMMAND_ID_MAX   40

typedef enum {
    AC_CMD_SOURCE_MQTT = 0,
    AC_CMD_SOURCE_CLI,
    AC_CMD_SOURCE_BUTTON,
} ac_command_source_t;

typedef enum {
    AC_ACK_OK = 0,
    AC_ACK_ERROR,
    AC_ACK_EXPIRED,
    AC_ACK_INVALID,
    AC_ACK_DUPLICATE,
} ac_ack_status_t;

/* Bitmask indicating which fields in ac_command_t are explicitly provided. */
#define AC_FIELD_POWER      (1U << 0)
#define AC_FIELD_MODE       (1U << 1)
#define AC_FIELD_TEMP       (1U << 2)
#define AC_FIELD_FAN        (1U << 3)
#define AC_FIELD_SWING_V    (1U << 4)
#define AC_FIELD_SWING_H    (1U << 5)
#define AC_FIELD_TURBO      (1U << 6)
#define AC_FIELD_SLEEP      (1U << 7)
#define AC_FIELD_LIGHT      (1U << 8)
#define AC_FIELD_ECONO      (1U << 9)
#define AC_FIELD_TOGGLE_PWR (1U << 15)

typedef struct {
    ac_command_source_t source;
    char command_id[AC_COMMAND_ID_MAX];
    int64_t expires_at;         /* Unix epoch seconds; 0 means no expiration check */
    uint32_t field_mask;
    ac_state_t patch;
} ac_command_t;

const char *ac_ack_status_to_str(ac_ack_status_t status);

#ifdef __cplusplus
}
#endif

#endif /* AC_COMMAND_H */
