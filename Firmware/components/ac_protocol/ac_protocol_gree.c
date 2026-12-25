#include "ac_protocol.h"

#include <string.h>

/*
 * Gree 8-byte (67-bit on-air) IR protocol implementation.
 * Verified against IRremoteESP8266 (ir_Gree.h / ir_Gree.cpp / ir_Kelvinator.cpp):
 * - Carrier: 38 kHz, 33% duty cycle
 * - Bit order: LSB-first per byte
 * - Frame structure (70 mark/space pulse pairs):
 *     [Header: 9000/4500 us]
 *     [Bytes 0..3: 32 bits LSB-first]
 *     [3-bit block footer: 0b010 LSB-first -> 0, 1, 0]
 *     [Block separator: 620/19980 us]
 *     [Bytes 4..7: 32 bits LSB-first]
 *     [Stop mark: 620/0 us]
 */

#define GREE_MIN_TEMP_C         16U
#define GREE_MAX_TEMP_C         30U
#define GREE_CARRIER_HZ         38000U
#define GREE_DUTY_CYCLE         0.33f

#define GREE_HDR_MARK_US        9000U
#define GREE_HDR_SPACE_US       4500U
#define GREE_BIT_MARK_US        620U
#define GREE_ZERO_SPACE_US      540U
#define GREE_ONE_SPACE_US       1600U
#define GREE_MSG_SPACE_US       19980U

#define GREE_MODE_AUTO          0U
#define GREE_MODE_COOL          1U
#define GREE_MODE_DRY           2U
#define GREE_MODE_FAN           3U
#define GREE_MODE_HEAT          4U

#define GREE_FAN_AUTO           0U
#define GREE_FAN_LOW            1U
#define GREE_FAN_MED            2U
#define GREE_FAN_HIGH           3U

#define GREE_SWINGV_LAST_POS    0x0U
#define GREE_SWINGV_AUTO        0x1U
#define GREE_SWINGV_UP          0x2U
#define GREE_SWINGV_MID_UP      0x3U
#define GREE_SWINGV_MIDDLE      0x4U
#define GREE_SWINGV_MID_DOWN    0x5U
#define GREE_SWINGV_DOWN        0x6U

#define GREE_SWINGH_OFF         0x0U
#define GREE_SWINGH_AUTO        0x1U

#define GREE_CHECKSUM_START     10U

/*
 * Check measured pulse duration against expected timing with percentage tolerance.
 * A 150 us minimum floor absorbs demodulator turn-on/turn-off distortion on short
 * 540-620 us pulses (typical VS1838B/TSOP4838 stretching is +-80..120 us).
 */
static bool timing_match(uint16_t measured, uint16_t expected, uint32_t tol_pct)
{
    uint32_t delta = ((uint32_t)expected * tol_pct) / 100U;
    if (delta < 150U) {
        delta = 150U;
    }
    uint32_t low = (expected > delta) ? (expected - delta) : 0U;
    uint32_t high = (uint32_t)expected + delta;
    return ((uint32_t)measured >= low && (uint32_t)measured <= high);
}

static uint8_t mode_to_gree(ac_mode_t mode)
{
    switch (mode) {
        case AC_MODE_AUTO:  return GREE_MODE_AUTO;
        case AC_MODE_COOL:  return GREE_MODE_COOL;
        case AC_MODE_DRY:   return GREE_MODE_DRY;
        case AC_MODE_FAN:   return GREE_MODE_FAN;
        case AC_MODE_HEAT:  return GREE_MODE_HEAT;
        default:            return GREE_MODE_COOL;
    }
}

static ac_mode_t gree_to_mode(uint8_t raw_mode)
{
    switch (raw_mode & 0x07U) {
        case GREE_MODE_AUTO: return AC_MODE_AUTO;
        case GREE_MODE_COOL: return AC_MODE_COOL;
        case GREE_MODE_DRY:  return AC_MODE_DRY;
        case GREE_MODE_FAN:  return AC_MODE_FAN;
        case GREE_MODE_HEAT: return AC_MODE_HEAT;
        default:             return AC_MODE_AUTO;
    }
}

static uint8_t fan_to_gree(ac_fan_speed_t fan)
{
    switch (fan) {
        case AC_FAN_AUTO:   return GREE_FAN_AUTO;
        case AC_FAN_LOW:    return GREE_FAN_LOW;
        case AC_FAN_MEDIUM: return GREE_FAN_MED;
        case AC_FAN_HIGH:   return GREE_FAN_HIGH;
        default:            return GREE_FAN_AUTO;
    }
}

static ac_fan_speed_t gree_to_fan(uint8_t raw_fan)
{
    switch (raw_fan & 0x03U) {
        case GREE_FAN_AUTO: return AC_FAN_AUTO;
        case GREE_FAN_LOW:  return AC_FAN_LOW;
        case GREE_FAN_MED:  return AC_FAN_MEDIUM;
        case GREE_FAN_HIGH: return AC_FAN_HIGH;
        default:            return AC_FAN_AUTO;
    }
}

static uint8_t swing_v_to_gree(ac_swing_v_t swing_v)
{
    switch (swing_v) {
        case AC_SWING_AUTO:     return GREE_SWINGV_AUTO;
        case AC_SWING_UP:       return GREE_SWINGV_UP;
        case AC_SWING_MID_UP:   return GREE_SWINGV_MID_UP;
        case AC_SWING_MIDDLE:   return GREE_SWINGV_MIDDLE;
        case AC_SWING_MID_DOWN: return GREE_SWINGV_MID_DOWN;
        case AC_SWING_DOWN:     return GREE_SWINGV_DOWN;
        case AC_SWING_OFF:
        default:                return GREE_SWINGV_LAST_POS;
    }
}

static ac_swing_v_t gree_to_swing_v(uint8_t raw_swing_v)
{
    switch (raw_swing_v & 0x0FU) {
        case GREE_SWINGV_AUTO:      return AC_SWING_AUTO;
        case GREE_SWINGV_UP:        return AC_SWING_UP;
        case GREE_SWINGV_MID_UP:    return AC_SWING_MID_UP;
        case GREE_SWINGV_MIDDLE:    return AC_SWING_MIDDLE;
        case GREE_SWINGV_MID_DOWN:  return AC_SWING_MID_DOWN;
        case GREE_SWINGV_DOWN:      return AC_SWING_DOWN;
        case GREE_SWINGV_LAST_POS:
        default:                    return AC_SWING_OFF;
    }
}

/*
 * Gree checksum formula (stored in raw[7] high nibble [7:4]):
 *   checksum = (10 + sum(raw[0..3] & 0x0F) + sum(raw[4..6] >> 4)) & 0x0F
 * Note: raw[7] low nibble (e.g., Econo bit) is intentionally excluded by Gree hardware.
 */
uint8_t ac_gree_calc_checksum(const uint8_t raw[AC_GREE_STATE_BYTES])
{
    uint8_t sum = GREE_CHECKSUM_START;
    for (size_t i = 0; i < 4U; i++) {
        sum = (uint8_t)(sum + (raw[i] & 0x0FU));
    }
    for (size_t i = 4U; i < 7U; i++) {
        sum = (uint8_t)(sum + ((raw[i] >> 4) & 0x0FU));
    }
    return (uint8_t)(sum & 0x0FU);
}

bool ac_gree_valid_checksum(const uint8_t raw[AC_GREE_STATE_BYTES])
{
    if (raw == NULL) {
        return false;
    }
    uint8_t stored = (uint8_t)((raw[7] >> 4) & 0x0FU);
    return stored == ac_gree_calc_checksum(raw);
}

esp_err_t ac_gree_encode_bytes(const ac_state_t *state, bool model_a,
                               uint8_t out_raw[AC_GREE_STATE_BYTES])
{
    if (state == NULL || out_raw == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (state->temperature_c < GREE_MIN_TEMP_C || state->temperature_c > GREE_MAX_TEMP_C) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(out_raw, 0, AC_GREE_STATE_BYTES);

    uint8_t gree_mode = mode_to_gree(state->mode);
    uint8_t gree_fan = fan_to_gree(state->fan_speed);
    uint8_t gree_swing_v = swing_v_to_gree(state->swing_v);
    uint8_t gree_swing_h = state->swing_h ? GREE_SWINGH_AUTO : GREE_SWINGH_OFF;

    /* Gree protocol forces fan speed to LOW in DRY mode. */
    if (state->mode == AC_MODE_DRY) {
        gree_fan = GREE_FAN_LOW;
    }

    bool swing_auto = (state->swing_v == AC_SWING_AUTO) || state->swing_h;

    /* Byte 0: [2:0] Mode, [3] Power, [5:4] Fan, [6] SwingAuto, [7] Sleep */
    out_raw[0] = (uint8_t)((gree_mode & 0x07U) |
                           ((state->power ? 1U : 0U) << 3) |
                           ((gree_fan & 0x03U) << 4) |
                           ((swing_auto ? 1U : 0U) << 6) |
                           ((state->sleep ? 1U : 0U) << 7));

    /* Byte 1: [3:0] Temp offset from 16 C */
    out_raw[1] = (uint8_t)((state->temperature_c - GREE_MIN_TEMP_C) & 0x0FU);

    /* Byte 2: [4] Turbo, [5] Light, [6] ModelA (YAW1F=1, YBOFB=0), [7] Xfan */
    out_raw[2] = (uint8_t)(((state->turbo ? 1U : 0U) << 4) |
                           ((state->light ? 1U : 0U) << 5) |
                           ((model_a ? 1U : 0U) << 6));

    /* Byte 3: [7:4] fixed 0b0101 (0x50) */
    out_raw[3] = 0x50U;

    /* Byte 4: [3:0] SwingV, [6:4] SwingH */
    out_raw[4] = (uint8_t)((gree_swing_v & 0x0FU) | ((gree_swing_h & 0x07U) << 4));

    /* Byte 5: [5:3] fixed 0b100 (0x20) */
    out_raw[5] = 0x20U;

    /* Byte 6: reserved 0x00 */
    out_raw[6] = 0x00U;

    /* Byte 7: [2] Econo, [7:4] Checksum */
    out_raw[7] = (uint8_t)((state->econo ? 1U : 0U) << 2);
    uint8_t checksum = ac_gree_calc_checksum(out_raw);
    out_raw[7] = (uint8_t)((out_raw[7] & 0x0FU) | ((checksum & 0x0FU) << 4));

    return ESP_OK;
}

esp_err_t ac_gree_decode_bytes(const uint8_t raw[AC_GREE_STATE_BYTES],
                               ac_state_t *out_state, bool *out_model_a)
{
    if (raw == NULL || out_state == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!ac_gree_valid_checksum(raw)) {
        return ESP_ERR_INVALID_CRC;
    }

    uint8_t temp_offset = (uint8_t)(raw[1] & 0x0FU);
    if (temp_offset > (GREE_MAX_TEMP_C - GREE_MIN_TEMP_C)) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    memset(out_state, 0, sizeof(*out_state));
    out_state->mode = gree_to_mode(raw[0] & 0x07U);
    out_state->power = ((raw[0] >> 3) & 0x01U) != 0U;
    out_state->fan_speed = gree_to_fan((raw[0] >> 4) & 0x03U);
    out_state->sleep = ((raw[0] >> 7) & 0x01U) != 0U;
    out_state->temperature_c = (uint8_t)(GREE_MIN_TEMP_C + temp_offset);
    out_state->turbo = ((raw[2] >> 4) & 0x01U) != 0U;
    out_state->light = ((raw[2] >> 5) & 0x01U) != 0U;
    out_state->swing_v = gree_to_swing_v(raw[4] & 0x0FU);
    out_state->swing_h = (((raw[4] >> 4) & 0x07U) != GREE_SWINGH_OFF);
    out_state->econo = ((raw[7] >> 2) & 0x01U) != 0U;

    /* Some older Gree remotes set SwingAuto in byte 0 without setting SwingV in byte 4. */
    if (out_state->swing_v == AC_SWING_OFF && !out_state->swing_h &&
        (((raw[0] >> 6) & 0x01U) != 0U)) {
        out_state->swing_v = AC_SWING_AUTO;
    }

    if (out_model_a != NULL) {
        *out_model_a = ((raw[2] >> 6) & 0x01U) != 0U;
    }

    return ESP_OK;
}

static void append_byte_lsb(uint8_t byte_val, ir_pulse_t *pulses, size_t *idx)
{
    for (uint8_t bit = 0; bit < 8U; bit++) {
        bool is_one = ((byte_val >> bit) & 0x01U) != 0U;
        pulses[*idx].mark_us = GREE_BIT_MARK_US;
        pulses[*idx].space_us = is_one ? GREE_ONE_SPACE_US : GREE_ZERO_SPACE_US;
        (*idx)++;
    }
}

esp_err_t ac_gree_encode_pulses_from_bytes(const uint8_t raw[AC_GREE_STATE_BYTES],
                                           ir_pulse_t *out_pulses,
                                           size_t max_pulses,
                                           size_t *out_count)
{
    if (raw == NULL || out_pulses == NULL || out_count == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (max_pulses < AC_GREE_FRAME_PULSES) {
        return ESP_ERR_INVALID_SIZE;
    }

    size_t idx = 0;

    /* Header */
    out_pulses[idx].mark_us = GREE_HDR_MARK_US;
    out_pulses[idx].space_us = GREE_HDR_SPACE_US;
    idx++;

    /* Block 1: Bytes 0..3 (32 bits LSB-first) */
    for (size_t i = 0; i < 4U; i++) {
        append_byte_lsb(raw[i], out_pulses, &idx);
    }

    /* Block 1 footer: 3 bits 0b010 sent LSB-first (0, 1, 0) */
    out_pulses[idx++] = (ir_pulse_t){ .mark_us = GREE_BIT_MARK_US, .space_us = GREE_ZERO_SPACE_US };
    out_pulses[idx++] = (ir_pulse_t){ .mark_us = GREE_BIT_MARK_US, .space_us = GREE_ONE_SPACE_US };
    out_pulses[idx++] = (ir_pulse_t){ .mark_us = GREE_BIT_MARK_US, .space_us = GREE_ZERO_SPACE_US };

    /* Inter-block separator (mark + 19.98 ms gap) */
    out_pulses[idx++] = (ir_pulse_t){ .mark_us = GREE_BIT_MARK_US, .space_us = GREE_MSG_SPACE_US };

    /* Block 2: Bytes 4..7 (32 bits LSB-first) */
    for (size_t i = 4U; i < 8U; i++) {
        append_byte_lsb(raw[i], out_pulses, &idx);
    }

    /* Final stop pulse */
    out_pulses[idx++] = (ir_pulse_t){ .mark_us = GREE_BIT_MARK_US, .space_us = 0U };

    *out_count = idx;
    return ESP_OK;
}

static bool decode_bit(const ir_pulse_t *p, uint8_t *out_bit)
{
    if (!timing_match(p->mark_us, GREE_BIT_MARK_US, 35U)) {
        return false;
    }
    if (timing_match(p->space_us, GREE_ONE_SPACE_US, 28U)) {
        *out_bit = 1U;
        return true;
    }
    if (timing_match(p->space_us, GREE_ZERO_SPACE_US, 35U)) {
        *out_bit = 0U;
        return true;
    }
    return false;
}

esp_err_t ac_gree_decode_pulses_to_bytes(const ir_pulse_t *in_pulses,
                                         size_t count,
                                         uint8_t out_raw[AC_GREE_STATE_BYTES])
{
    if (in_pulses == NULL || out_raw == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (count < AC_GREE_FRAME_PULSES - 1U) {
        return ESP_ERR_INVALID_SIZE;
    }

    /* Verify header */
    if (!timing_match(in_pulses[0].mark_us, GREE_HDR_MARK_US, 25U) ||
        !timing_match(in_pulses[0].space_us, GREE_HDR_SPACE_US, 25U)) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    uint8_t raw[AC_GREE_STATE_BYTES] = {0};
    size_t idx = 1U;

    /* Decode Bytes 0..3 */
    for (size_t byte_i = 0; byte_i < 4U; byte_i++) {
        uint8_t val = 0;
        for (uint8_t bit = 0; bit < 8U; bit++) {
            uint8_t b = 0;
            if (!decode_bit(&in_pulses[idx++], &b)) {
                return ESP_ERR_INVALID_RESPONSE;
            }
            val |= (uint8_t)(b << bit);
        }
        raw[byte_i] = val;
    }

    /* Decode and verify 3-bit footer 0b010 (LSB-first: 0, 1, 0) */
    uint8_t footer = 0;
    for (uint8_t bit = 0; bit < 3U; bit++) {
        uint8_t b = 0;
        if (!decode_bit(&in_pulses[idx++], &b)) {
            return ESP_ERR_INVALID_RESPONSE;
        }
        footer |= (uint8_t)(b << bit);
    }
    if (footer != 0x02U) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    /* Verify inter-block separator (~19.98 ms) */
    if (!timing_match(in_pulses[idx].mark_us, GREE_BIT_MARK_US, 35U) ||
        !timing_match(in_pulses[idx].space_us, GREE_MSG_SPACE_US, 25U)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    idx++;

    /* Decode Bytes 4..7 */
    for (size_t byte_i = 4U; byte_i < 8U; byte_i++) {
        uint8_t val = 0;
        for (uint8_t bit = 0; bit < 8U; bit++) {
            uint8_t b = 0;
            if (!decode_bit(&in_pulses[idx++], &b)) {
                return ESP_ERR_INVALID_RESPONSE;
            }
            val |= (uint8_t)(b << bit);
        }
        raw[byte_i] = val;
    }

    if (!ac_gree_valid_checksum(raw)) {
        return ESP_ERR_INVALID_CRC;
    }

    memcpy(out_raw, raw, AC_GREE_STATE_BYTES);
    return ESP_OK;
}

static esp_err_t gree_encode_common(const ac_state_t *state, bool model_a,
                                    ir_pulse_t *out_pulses, size_t max_pulses,
                                    size_t *out_count)
{
    uint8_t raw[AC_GREE_STATE_BYTES];
    esp_err_t err = ac_gree_encode_bytes(state, model_a, raw);
    if (err != ESP_OK) {
        return err;
    }
    return ac_gree_encode_pulses_from_bytes(raw, out_pulses, max_pulses, out_count);
}

static esp_err_t gree_encode_yaw1f(const ac_state_t *state, ir_pulse_t *out_pulses,
                                   size_t max_pulses, size_t *out_count)
{
    return gree_encode_common(state, true, out_pulses, max_pulses, out_count);
}

static esp_err_t gree_encode_ybofb(const ac_state_t *state, ir_pulse_t *out_pulses,
                                   size_t max_pulses, size_t *out_count)
{
    return gree_encode_common(state, false, out_pulses, max_pulses, out_count);
}

static esp_err_t gree_decode_adapter(const ir_pulse_t *in_pulses, size_t count,
                                     ac_state_t *out_state)
{
    uint8_t raw[AC_GREE_STATE_BYTES];
    esp_err_t err = ac_gree_decode_pulses_to_bytes(in_pulses, count, raw);
    if (err != ESP_OK) {
        return err;
    }
    return ac_gree_decode_bytes(raw, out_state, NULL);
}

const ac_protocol_adapter_t g_ac_adapter_gree_yaw1f = {
    .name = "gree_yaw1f",
    .min_temp_c = GREE_MIN_TEMP_C,
    .max_temp_c = GREE_MAX_TEMP_C,
    .carrier_hz = GREE_CARRIER_HZ,
    .duty_cycle = GREE_DUTY_CYCLE,
    .encode = gree_encode_yaw1f,
    .decode = gree_decode_adapter,
};

const ac_protocol_adapter_t g_ac_adapter_gree_ybofb = {
    .name = "gree_ybofb",
    .min_temp_c = GREE_MIN_TEMP_C,
    .max_temp_c = GREE_MAX_TEMP_C,
    .carrier_hz = GREE_CARRIER_HZ,
    .duty_cycle = GREE_DUTY_CYCLE,
    .encode = gree_encode_ybofb,
    .decode = gree_decode_adapter,
};
