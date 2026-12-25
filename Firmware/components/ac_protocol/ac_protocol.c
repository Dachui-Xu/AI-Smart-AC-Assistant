/**
 * @file ac_protocol.c
 * @brief Protocol adapter registry, ac_state_t defaults, and canonical enum string parsers.
 *
 * Compiled for both ESP32-S3 firmware and host unit tests (-DAC_HOST_TEST=1).
 * To register a new AC brand protocol, declare its adapter extern below and
 * append its pointer to s_adapters[].
 */

#include "ac_protocol.h"
#include "ac_command.h"

#include <ctype.h>
#include <string.h>

#ifndef AC_HOST_TEST
#include "sdkconfig.h"
#endif

extern const ac_protocol_adapter_t g_ac_adapter_gree_yaw1f;
extern const ac_protocol_adapter_t g_ac_adapter_gree_ybofb;

/* Master table of all compiled-in AC IR protocol adapters. */
static const ac_protocol_adapter_t *const s_adapters[] = {
    &g_ac_adapter_gree_yaw1f,
    &g_ac_adapter_gree_ybofb,
};

/* Case-insensitive ASCII string equality helper (avoids POSIX strcasecmp portability issues). */
static bool str_ieq(const char *a, const char *b)
{
    if (a == NULL || b == NULL) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return (*a == '\0' && *b == '\0');
}

void ac_state_init_default(ac_state_t *state)
{
    if (state == NULL) {
        return;
    }
    memset(state, 0, sizeof(*state));
    state->power = false;
    state->mode = AC_MODE_COOL;
    state->temperature_c = 26;
    state->fan_speed = AC_FAN_AUTO;
    state->swing_v = AC_SWING_OFF;
    state->swing_h = false;
    state->turbo = false;
    state->sleep = false;
    state->light = true;
    state->econo = false;
}

bool ac_state_equals(const ac_state_t *a, const ac_state_t *b)
{
    if (a == NULL || b == NULL) {
        return false;
    }
    return a->power == b->power &&
           a->mode == b->mode &&
           a->temperature_c == b->temperature_c &&
           a->fan_speed == b->fan_speed &&
           a->swing_v == b->swing_v &&
           a->swing_h == b->swing_h &&
           a->turbo == b->turbo &&
           a->sleep == b->sleep &&
           a->light == b->light &&
           a->econo == b->econo;
}

const char *ac_mode_to_str(ac_mode_t mode)
{
    switch (mode) {
        case AC_MODE_AUTO:  return "auto";
        case AC_MODE_COOL:  return "cool";
        case AC_MODE_DRY:   return "dry";
        case AC_MODE_FAN:   return "fan";
        case AC_MODE_HEAT:  return "heat";
        default:            return "unknown";
    }
}

bool ac_mode_from_str(const char *str, ac_mode_t *out_mode)
{
    if (str == NULL || out_mode == NULL) {
        return false;
    }
    if (str_ieq(str, "auto")) {
        *out_mode = AC_MODE_AUTO;
        return true;
    }
    if (str_ieq(str, "cool")) {
        *out_mode = AC_MODE_COOL;
        return true;
    }
    if (str_ieq(str, "dry")) {
        *out_mode = AC_MODE_DRY;
        return true;
    }
    if (str_ieq(str, "fan")) {
        *out_mode = AC_MODE_FAN;
        return true;
    }
    if (str_ieq(str, "heat")) {
        *out_mode = AC_MODE_HEAT;
        return true;
    }
    return false;
}

const char *ac_fan_to_str(ac_fan_speed_t fan)
{
    switch (fan) {
        case AC_FAN_AUTO:   return "auto";
        case AC_FAN_LOW:    return "low";
        case AC_FAN_MEDIUM: return "medium";
        case AC_FAN_HIGH:   return "high";
        default:            return "unknown";
    }
}

bool ac_fan_from_str(const char *str, ac_fan_speed_t *out_fan)
{
    if (str == NULL || out_fan == NULL) {
        return false;
    }
    if (str_ieq(str, "auto")) {
        *out_fan = AC_FAN_AUTO;
        return true;
    }
    if (str_ieq(str, "low") || str_ieq(str, "min") || str_ieq(str, "1")) {
        *out_fan = AC_FAN_LOW;
        return true;
    }
    if (str_ieq(str, "medium") || str_ieq(str, "med") || str_ieq(str, "mid") || str_ieq(str, "2")) {
        *out_fan = AC_FAN_MEDIUM;
        return true;
    }
    if (str_ieq(str, "high") || str_ieq(str, "max") || str_ieq(str, "3")) {
        *out_fan = AC_FAN_HIGH;
        return true;
    }
    return false;
}

const char *ac_swing_v_to_str(ac_swing_v_t swing_v)
{
    switch (swing_v) {
        case AC_SWING_OFF:      return "off";
        case AC_SWING_AUTO:     return "auto";
        case AC_SWING_UP:       return "up";
        case AC_SWING_MID_UP:   return "mid_up";
        case AC_SWING_MIDDLE:   return "middle";
        case AC_SWING_MID_DOWN: return "mid_down";
        case AC_SWING_DOWN:     return "down";
        default:                return "off";
    }
}

bool ac_swing_v_from_str(const char *str, ac_swing_v_t *out_swing_v)
{
    if (str == NULL || out_swing_v == NULL) {
        return false;
    }
    if (str_ieq(str, "off") || str_ieq(str, "stop")) {
        *out_swing_v = AC_SWING_OFF;
        return true;
    }
    if (str_ieq(str, "auto") || str_ieq(str, "on") || str_ieq(str, "swing")) {
        *out_swing_v = AC_SWING_AUTO;
        return true;
    }
    if (str_ieq(str, "up") || str_ieq(str, "highest")) {
        *out_swing_v = AC_SWING_UP;
        return true;
    }
    if (str_ieq(str, "mid_up") || str_ieq(str, "upper_middle")) {
        *out_swing_v = AC_SWING_MID_UP;
        return true;
    }
    if (str_ieq(str, "middle") || str_ieq(str, "mid")) {
        *out_swing_v = AC_SWING_MIDDLE;
        return true;
    }
    if (str_ieq(str, "mid_down") || str_ieq(str, "lower_middle")) {
        *out_swing_v = AC_SWING_MID_DOWN;
        return true;
    }
    if (str_ieq(str, "down") || str_ieq(str, "lowest")) {
        *out_swing_v = AC_SWING_DOWN;
        return true;
    }
    return false;
}

const ac_protocol_adapter_t *ac_protocol_find(const char *name)
{
    if (name == NULL || name[0] == '\0') {
        return NULL;
    }
    size_t count = sizeof(s_adapters) / sizeof(s_adapters[0]);
    for (size_t i = 0; i < count; i++) {
        if (str_ieq(s_adapters[i]->name, name)) {
            return s_adapters[i];
        }
    }
    return NULL;
}

const ac_protocol_adapter_t *ac_protocol_get_default(void)
{
#if defined(CONFIG_AC_GREE_MODEL_YBOFB)
    return &g_ac_adapter_gree_ybofb;
#else
    return &g_ac_adapter_gree_yaw1f;
#endif
}

size_t ac_protocol_list(const ac_protocol_adapter_t **out_list, size_t max_count)
{
    size_t total = sizeof(s_adapters) / sizeof(s_adapters[0]);
    if (out_list == NULL || max_count == 0) {
        return total;
    }
    size_t n = (total < max_count) ? total : max_count;
    for (size_t i = 0; i < n; i++) {
        out_list[i] = s_adapters[i];
    }
    return n;
}

esp_err_t ac_protocol_raw_validate(const ir_pulse_t *pulses, size_t count)
{
    if (pulses == NULL || count == 0 || count > AC_IR_MAX_PULSES) {
        return ESP_ERR_INVALID_ARG;
    }
    for (size_t i = 0; i < count; i++) {
        if (pulses[i].mark_us == 0 || pulses[i].mark_us > 32767 || pulses[i].space_us > 32767) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    return ESP_OK;
}

const char *ac_ack_status_to_str(ac_ack_status_t status)
{
    switch (status) {
        case AC_ACK_OK:         return "ok";
        case AC_ACK_ERROR:      return "error";
        case AC_ACK_EXPIRED:    return "expired";
        case AC_ACK_INVALID:    return "invalid";
        case AC_ACK_DUPLICATE:  return "duplicate";
        default:                return "error";
    }
}
