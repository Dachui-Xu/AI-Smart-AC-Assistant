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

#define AC_IR_MAX_PULSES        256
#define AC_PROTOCOL_NAME_MAX    16
#define AC_GREE_STATE_BYTES     8
#define AC_GREE_FRAME_PULSES    70

typedef struct {
    uint16_t mark_us;
    uint16_t space_us;
} ir_pulse_t;

typedef struct {
    const char *name;
    uint8_t min_temp_c;
    uint8_t max_temp_c;
    uint32_t carrier_hz;
    float duty_cycle;
    esp_err_t (*encode)(const ac_state_t *state, ir_pulse_t *out_pulses,
                        size_t max_pulses, size_t *out_count);
    esp_err_t (*decode)(const ir_pulse_t *in_pulses, size_t count,
                        ac_state_t *out_state);
} ac_protocol_adapter_t;

const ac_protocol_adapter_t *ac_protocol_find(const char *name);
const ac_protocol_adapter_t *ac_protocol_get_default(void);
size_t ac_protocol_list(const ac_protocol_adapter_t **out_list, size_t max_count);

/* Gree protocol low-level helpers (exposed for IR RX diagnostics and unit tests) */
uint8_t ac_gree_calc_checksum(const uint8_t raw[AC_GREE_STATE_BYTES]);
bool ac_gree_valid_checksum(const uint8_t raw[AC_GREE_STATE_BYTES]);
esp_err_t ac_gree_encode_bytes(const ac_state_t *state, bool model_a,
                               uint8_t out_raw[AC_GREE_STATE_BYTES]);
esp_err_t ac_gree_decode_bytes(const uint8_t raw[AC_GREE_STATE_BYTES],
                               ac_state_t *out_state, bool *out_model_a);
esp_err_t ac_gree_encode_pulses_from_bytes(const uint8_t raw[AC_GREE_STATE_BYTES],
                                           ir_pulse_t *out_pulses,
                                           size_t max_pulses,
                                           size_t *out_count);
esp_err_t ac_gree_decode_pulses_to_bytes(const ir_pulse_t *in_pulses,
                                         size_t count,
                                         uint8_t out_raw[AC_GREE_STATE_BYTES]);

/* Raw learned waveform replay helper */
esp_err_t ac_protocol_raw_validate(const ir_pulse_t *pulses, size_t count);

#ifdef __cplusplus
}
#endif

#endif /* AC_PROTOCOL_H */
