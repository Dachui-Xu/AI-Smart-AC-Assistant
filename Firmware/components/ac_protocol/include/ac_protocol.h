#ifndef AC_PROTOCOL_H
#define AC_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "ac_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file ac_protocol.h
 * @brief Pluggable IR protocol adapter interface and Gree low-level helpers.
 *
 * To add a new AC brand (e.g., Midea, Daikin):
 *   1. Implement a new file ac_protocol_<brand>.c exporting an ac_protocol_adapter_t.
 *   2. Register its pointer in s_adapters[] inside ac_protocol.c.
 *   3. Add the source file to components/ac_protocol/CMakeLists.txt.
 */

#define AC_IR_MAX_PULSES        256     /**< Max mark/space pairs per captured or transmitted IR frame */
#define AC_PROTOCOL_NAME_MAX    16      /**< Max protocol adapter name length including NUL */
#define AC_GREE_STATE_BYTES     8       /**< Gree standard AC payload size in bytes */
#define AC_GREE_FRAME_PULSES    70      /**< Gree full frame length: 1 hdr + 32b + 3b + 1 gap + 32b + 1 stop */

/**
 * @brief Single IR pulse pair expressed in microseconds (carrier-independent).
 *
 * - mark_us: duration where the 38 kHz IR LED burst is ON (active).
 * - space_us: silent gap duration after the mark; 0 on the final stop mark.
 * Both values must fit in the ESP32-S3 RMT 15-bit counter (<= 32767 us at 1 MHz).
 */
typedef struct {
    uint16_t mark_us;
    uint16_t space_us;
} ir_pulse_t;

/**
 * @brief Brand-specific IR protocol descriptor and codec callbacks.
 */
typedef struct {
    const char *name;           /**< Unique adapter name persisted in NVS (e.g., "gree_yaw1f") */
    uint8_t min_temp_c;         /**< Minimum supported temperature setpoint (C) */
    uint8_t max_temp_c;         /**< Maximum supported temperature setpoint (C) */
    uint32_t carrier_hz;        /**< IR modulation carrier frequency in Hz (typically 38000) */
    float duty_cycle;           /**< Carrier PWM duty cycle (0.33 = 1/3 to save LED power/heat) */
    /** Encode logical ac_state_t into mark/space pulse pairs. */
    esp_err_t (*encode)(const ac_state_t *state, ir_pulse_t *out_pulses,
                        size_t max_pulses, size_t *out_count);
    /** Decode captured mark/space pulse pairs back into ac_state_t (optional, may be NULL). */
    esp_err_t (*decode)(const ir_pulse_t *in_pulses, size_t count,
                        ac_state_t *out_state);
} ac_protocol_adapter_t;

/** Look up a registered adapter by case-insensitive name; returns NULL if not found. */
const ac_protocol_adapter_t *ac_protocol_find(const char *name);

/** Return the compile-time default adapter selected via Kconfig (AC_GREE_DEFAULT_MODEL). */
const ac_protocol_adapter_t *ac_protocol_get_default(void);

/** Copy up to @p max_count registered adapter pointers into @p out_list; returns count copied (or total if out_list is NULL). */
size_t ac_protocol_list(const ac_protocol_adapter_t **out_list, size_t max_count);

/* Gree protocol low-level helpers (exposed for IR RX diagnostics and host unit tests) */

/** Compute the 4-bit Gree checksum nibble for an 8-byte frame (stored in raw[7] bits [7:4]). */
uint8_t ac_gree_calc_checksum(const uint8_t raw[AC_GREE_STATE_BYTES]);

/** Return true if raw[7] high nibble matches ac_gree_calc_checksum(raw). */
bool ac_gree_valid_checksum(const uint8_t raw[AC_GREE_STATE_BYTES]);

/** Pack @p state into 8-byte Gree payload (@p model_a: true = YAW1F/YAN1F, false = YBOFB). */
esp_err_t ac_gree_encode_bytes(const ac_state_t *state, bool model_a,
                               uint8_t out_raw[AC_GREE_STATE_BYTES]);

/** Unpack and checksum-verify an 8-byte Gree payload into @p out_state and optional @p out_model_a. */
esp_err_t ac_gree_decode_bytes(const uint8_t raw[AC_GREE_STATE_BYTES],
                               ac_state_t *out_state, bool *out_model_a);

/** Convert an 8-byte Gree payload into 70 LSB-first mark/space pulse pairs. */
esp_err_t ac_gree_encode_pulses_from_bytes(const uint8_t raw[AC_GREE_STATE_BYTES],
                                           ir_pulse_t *out_pulses,
                                           size_t max_pulses,
                                           size_t *out_count);

/** Demodulate captured pulse pairs into 8 Gree bytes with timing tolerance and checksum verification. */
esp_err_t ac_gree_decode_pulses_to_bytes(const ir_pulse_t *in_pulses,
                                         size_t count,
                                         uint8_t out_raw[AC_GREE_STATE_BYTES]);

/** Validate that a raw pulse sequence fits RMT 15-bit timing limits (1..32767 us marks, 0..32767 us spaces). */
esp_err_t ac_protocol_raw_validate(const ir_pulse_t *pulses, size_t count);

#ifdef __cplusplus
}
#endif

#endif /* AC_PROTOCOL_H */
