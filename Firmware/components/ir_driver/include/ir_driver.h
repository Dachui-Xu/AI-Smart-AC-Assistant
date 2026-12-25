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

/**
 * @file ir_driver.h
 * @brief ESP32-S3 RMT-based infrared transmitter and demodulated receiver driver.
 *
 * Uses ESP-IDF v6 esp_driver_rmt (driver/rmt_tx.h and driver/rmt_rx.h) at 1 MHz
 * resolution (1 tick = 1 us). Hardware GPIO numbers and active polarity are
 * configured via Kconfig (board_config.h).
 */

/**
 * @brief Callback invoked from the internal ir_rx_task context when a complete IR frame is captured.
 * @note Runs in task context (not ISR), so logging and decoding are safe.
 */
typedef void (*ir_rx_frame_cb_t)(const ir_pulse_t *pulses, size_t count, void *ctx);

/**
 * @brief Initialize the RMT TX channel on BOARD_IR_TX_GPIO with default 38 kHz / 33% carrier.
 * @return ESP_OK on success or an ESP-IDF error code if RMT allocation fails.
 */
esp_err_t ir_tx_init(void);

/**
 * @brief Transmit a sequence of mark/space pulse pairs modulated onto @p carrier_hz.
 *
 * Thread-safe (serialized by an internal mutex) and blocks until hardware transmission
 * finishes (up to 500 ms timeout). Dynamically reconfigures the hardware carrier if a
 * protocol requires a different frequency or duty cycle.
 */
esp_err_t ir_tx_send_pulses(const ir_pulse_t *pulses, size_t count,
                            uint32_t carrier_hz, float duty_cycle);

/**
 * @brief Initialize the DMA-backed RMT RX channel and background capture task on BOARD_IR_RX_GPIO.
 * @note Capture stays disabled until ir_rx_start() is called to avoid idle noise interrupts.
 */
esp_err_t ir_rx_init(void);

/**
 * @brief Start continuous IR frame capture and register @p cb for decoded/raw frame notification.
 */
esp_err_t ir_rx_start(ir_rx_frame_cb_t cb, void *ctx);

/** Stop IR frame capture and disable the RMT RX hardware channel. */
esp_err_t ir_rx_stop(void);

/** Return true if IR RX capture is currently active. */
bool ir_rx_is_running(void);

/**
 * @brief Copy the most recently captured IR frame into @p out_pulses (thread-safe).
 * @return true if a captured frame was available and fit inside @p max_pulses.
 */
bool ir_rx_get_last_capture(ir_pulse_t *out_pulses, size_t max_pulses, size_t *out_count);

#ifdef __cplusplus
}
#endif

#endif /* IR_DRIVER_H */
