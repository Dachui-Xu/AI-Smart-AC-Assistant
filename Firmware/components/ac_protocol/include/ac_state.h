#ifndef AC_STATE_H
#define AC_STATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file ac_state.h
 * @brief Protocol-agnostic air-conditioner target state model and string helpers.
 *
 * All upper layers (MQTT, CLI, NVS persistence, LVGL UI) operate exclusively on
 * ac_state_t so swapping or adding IR brand protocols requires zero changes
 * outside components/ac_protocol.
 */

/** Operating mode of the air conditioner. */
typedef enum {
    AC_MODE_AUTO = 0,   /**< Automatic temperature/mode control */
    AC_MODE_COOL,       /**< Cooling mode */
    AC_MODE_DRY,        /**< Dehumidify mode (Gree protocol forces fan to LOW) */
    AC_MODE_FAN,        /**< Ventilation fan-only mode */
    AC_MODE_HEAT,       /**< Heating mode */
} ac_mode_t;

/** Indoor fan speed level. */
typedef enum {
    AC_FAN_AUTO = 0,    /**< Automatic fan speed */
    AC_FAN_LOW,         /**< Low fan speed */
    AC_FAN_MEDIUM,      /**< Medium fan speed */
    AC_FAN_HIGH,        /**< High fan speed */
} ac_fan_speed_t;

/** Vertical louver swing position or sweep mode. */
typedef enum {
    AC_SWING_OFF = 0,   /**< Stop / keep last louver angle */
    AC_SWING_AUTO,      /**< Continuous full-range vertical sweep */
    AC_SWING_UP,        /**< Fixed highest angle */
    AC_SWING_MID_UP,    /**< Fixed upper-middle angle */
    AC_SWING_MIDDLE,    /**< Fixed horizontal/middle angle */
    AC_SWING_MID_DOWN,  /**< Fixed lower-middle angle */
    AC_SWING_DOWN,      /**< Fixed lowest angle */
} ac_swing_v_t;

/**
 * @brief Complete logical air-conditioner setting sent in a single IR frame.
 *
 * Extension point: when adding a new AC feature (e.g., Ionizer / XFan), add a
 * field here, a matching AC_FIELD_* bit in ac_command.h, JSON parsing in
 * mqtt_codec.c, and bit-packing in the brand adapter (e.g., ac_protocol_gree.c).
 */
typedef struct {
    bool power;             /**< true = power ON, false = standby OFF */
    ac_mode_t mode;         /**< Operating mode (cool/heat/dry/fan/auto) */
    uint8_t temperature_c;  /**< Setpoint in degrees Celsius (Gree: 16..30 C) */
    ac_fan_speed_t fan_speed; /**< Fan speed setting */
    ac_swing_v_t swing_v;   /**< Vertical louver swing/angle */
    bool swing_h;           /**< Horizontal louver auto-swing enable */
    bool turbo;             /**< Fast cool/heat turbo boost */
    bool sleep;             /**< Night sleep temperature curve */
    bool light;             /**< Indoor unit LED temperature display on/off */
    bool econo;             /**< Energy-saving mode */
} ac_state_t;

/** Initialize @p state with safe factory defaults (OFF, COOL, 26 C, AUTO fan). */
void ac_state_init_default(ac_state_t *state);

/** Return true if all fields of @p a and @p b are identical. */
bool ac_state_equals(const ac_state_t *a, const ac_state_t *b);

/** Convert mode enum to canonical lowercase string ("auto", "cool", etc.). */
const char *ac_mode_to_str(ac_mode_t mode);

/** Case-insensitively parse a mode string into @p out_mode; returns false on unknown value. */
bool ac_mode_from_str(const char *str, ac_mode_t *out_mode);

/** Convert fan speed enum to canonical lowercase string. */
const char *ac_fan_to_str(ac_fan_speed_t fan);

/** Case-insensitively parse fan speed string (accepts aliases like "med", "1".."3"). */
bool ac_fan_from_str(const char *str, ac_fan_speed_t *out_fan);

/** Convert vertical swing enum to canonical lowercase string. */
const char *ac_swing_v_to_str(ac_swing_v_t swing_v);

/** Case-insensitively parse vertical swing string (accepts "on", "stop", "mid", etc.). */
bool ac_swing_v_from_str(const char *str, ac_swing_v_t *out_swing_v);

#ifdef __cplusplus
}
#endif

#endif /* AC_STATE_H */
