#ifndef LCD_DRIVER_H
#define LCD_DRIVER_H

#include <stdint.h>

#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t lcd_driver_init(esp_lcd_panel_io_handle_t *out_io,
                          esp_lcd_panel_handle_t *out_panel);
esp_err_t lcd_driver_set_backlight(uint8_t percent);
uint8_t lcd_driver_get_backlight(void);

#ifdef __cplusplus
}
#endif

#endif /* LCD_DRIVER_H */
