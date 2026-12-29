#ifndef LCD_DRIVER_H
#define LCD_DRIVER_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file lcd_driver.h
 * @brief Low-level ST7789V3 SPI DMA panel and LEDC PWM backlight driver.
 *
 * Drives the onboard 1.47-inch 172x320 IPS display (LBS147TC-IF15) on Waveshare
 * ESP32-S3-LCD-1.47B and hands panel handles to ui_manager (esp_lvgl_port).
 */

/**
 * @brief Initialize SPI2 DMA bus, ST7789V3 panel, and LEDC backlight (starts at 0%).
 *
 * Applies hardware color inversion (required for normally-black IPS panels) and
 * the 34-pixel Y-gap offset before turning the display panel on.
 */
esp_err_t lcd_driver_init(esp_lcd_panel_io_handle_t *out_io,
                          esp_lcd_panel_handle_t *out_panel);

/** Set PWM backlight brightness in percent (0 = off & LEDC paused, 100 = full brightness). */
esp_err_t lcd_driver_set_backlight(uint8_t percent);

/** Return the last configured backlight brightness percentage (0..100). */
uint8_t lcd_driver_get_backlight(void);

/**
 * @brief Put the ST7789V3 controller into sleep mode (DISPOFF + SLPIN) or wake it (SLPOUT + DISPON).
 *
 * Internal GRAM contents are retained during SLPIN; caller must serialize SPI
 * access against LVGL flushes (e.g., by holding lvgl_port_lock).
 */
esp_err_t lcd_driver_set_sleep(bool sleep);

#ifdef __cplusplus
}
#endif

#endif /* LCD_DRIVER_H */
