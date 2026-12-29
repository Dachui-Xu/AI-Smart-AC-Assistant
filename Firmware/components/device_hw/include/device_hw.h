#ifndef DEVICE_HW_H
#define DEVICE_HW_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file device_hw.h
 * @brief Onboard battery voltage monitor (GPIO1 ADC) and WS2812B status LED (GPIO38).
 *
 * Hardware (Waveshare ESP32-S3-LCD-1.47B Schematic V1.2):
 *   - Battery voltage divider: 200 k / 100 k -> Vbat = 3 * V_adc on GPIO1 (ADC1_CH0).
 *   - Status LED: single WS2812B-0807 addressable RGB LED on GPIO38.
 *
 * LED behavior:
 *   - Blue double-blink on IR transmission (higher priority).
 *   - Slow red blink when a connected Li-ion battery drops below CONFIG_AC_LOW_BATTERY_MV.
 *   - Off otherwise to conserve battery power.
 */

/** Callback invoked when the sampled battery voltage or low-battery state changes. */
typedef void (*device_hw_bat_cb_t)(uint32_t voltage_mv, bool low_battery, void *ctx);

/**
 * @brief Initialize ADC1 battery sampling and WS2812B RMT TX status LED driver.
 * @return ESP_OK on success (logs warnings and degrades gracefully if one peripheral fails).
 */
esp_err_t device_hw_init(void);

/**
 * @brief Register a callback for periodic battery voltage updates.
 */
esp_err_t device_hw_register_battery_cb(device_hw_bat_cb_t cb, void *ctx);

/**
 * @brief Perform an immediate battery reading and invoke the registered callback if changed.
 * @return Sampled battery voltage in millivolts (0 if ADC is unavailable).
 */
uint32_t device_hw_read_battery_mv(void);

/**
 * @brief Trigger a non-blocking blue double-blink on the onboard WS2812B LED for IR TX feedback.
 */
void device_hw_blink_ir_tx(void);

/**
 * @brief Update the USB Serial/JTAG Light-sleep holdoff lock based on host connection state.
 *
 * Holds ESP_PM_NO_LIGHT_SLEEP while a USB host is connected so the console and
 * desktop host app never drop out; releases it on battery-only operation so
 * Automatic Light Sleep can engage.
 */
void device_hw_update_usb_pm_lock(void);

#ifdef __cplusplus
}
#endif

#endif /* DEVICE_HW_H */
