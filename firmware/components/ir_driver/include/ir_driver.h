#ifndef IR_DRIVER_H
#define IR_DRIVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "ac_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*ir_rx_frame_cb_t)(const ir_pulse_t *pulses, size_t count, void *ctx);

esp_err_t ir_tx_init(void);
esp_err_t ir_tx_send_pulses(const ir_pulse_t *pulses, size_t count,
                            uint32_t carrier_hz, float duty_cycle);

esp_err_t ir_rx_init(void);
esp_err_t ir_rx_start(ir_rx_frame_cb_t cb, void *ctx);
esp_err_t ir_rx_stop(void);
bool ir_rx_is_running(void);
bool ir_rx_get_last_capture(ir_pulse_t *out_pulses, size_t max_pulses, size_t *out_count);

#ifdef __cplusplus
}
#endif

#endif /* IR_DRIVER_H */
