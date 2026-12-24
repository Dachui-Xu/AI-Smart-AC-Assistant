#ifndef AC_STATE_H
#define AC_STATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    AC_MODE_AUTO = 0,
    AC_MODE_COOL,
    AC_MODE_DRY,
    AC_MODE_FAN,
    AC_MODE_HEAT,
} ac_mode_t;

typedef enum {
    AC_FAN_AUTO = 0,
    AC_FAN_LOW,
    AC_FAN_MEDIUM,
    AC_FAN_HIGH,
} ac_fan_speed_t;

typedef enum {
    AC_SWING_OFF = 0,
    AC_SWING_AUTO,
    AC_SWING_UP,
    AC_SWING_MID_UP,
    AC_SWING_MIDDLE,
    AC_SWING_MID_DOWN,
    AC_SWING_DOWN,
} ac_swing_v_t;

typedef struct {
    bool power;
    ac_mode_t mode;
    uint8_t temperature_c;
    ac_fan_speed_t fan_speed;
    ac_swing_v_t swing_v;
    bool swing_h;
    bool turbo;
    bool sleep;
    bool light;
    bool econo;
} ac_state_t;

void ac_state_init_default(ac_state_t *state);
bool ac_state_equals(const ac_state_t *a, const ac_state_t *b);

const char *ac_mode_to_str(ac_mode_t mode);
bool ac_mode_from_str(const char *str, ac_mode_t *out_mode);

const char *ac_fan_to_str(ac_fan_speed_t fan);
bool ac_fan_from_str(const char *str, ac_fan_speed_t *out_fan);

const char *ac_swing_v_to_str(ac_swing_v_t swing_v);
bool ac_swing_v_from_str(const char *str, ac_swing_v_t *out_swing_v);

#ifdef __cplusplus
}
#endif

#endif /* AC_STATE_H */
