#ifndef UI_MANAGER_H
#define UI_MANAGER_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "state_manager.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file ui_manager.h
 * @brief LVGL 9 landscape (320x172) status dashboard and Phase 3 animation state hook.
 *
 * Threading model:
 *   All LVGL widget calls run exclusively inside the esp_lvgl_port task via a
 *   100 ms periodic lv_timer. External callers (e.g., state_manager listeners)
 *   never acquire the LVGL port lock directly; they copy a snapshot via
 *   ui_manager_request_refresh().
 */

/** UI display modes aligned with Phase 3 animated assistant expression states. */
typedef enum {
    UI_MODE_DASHBOARD = 0,  /**< Phase 1 default telemetry & AC control dashboard */
    UI_MODE_IDLE,           /**< Screen sleep (backlight off) */
    UI_MODE_THINKING,       /**< Phase 3: AI reasoning animation */
    UI_MODE_EXECUTING,      /**< Phase 3: transmitting IR command animation */
    UI_MODE_VERIFYING,      /**< Phase 3: waiting for Phase 2 IMU confirmation */
    UI_MODE_SUCCESS,        /**< Phase 3: confirmed success feedback */
    UI_MODE_SCHEDULED,      /**< Phase 3: active scheduled automation indicator */
    UI_MODE_AWAY,           /**< Phase 3: away / energy-saving mode screen */
    UI_MODE_ERROR,          /**< Phase 3: fault / alert visual state */
} ui_mode_t;

/** Initialize lcd_driver, esp_lvgl_port, LVGL 9 display, dashboard widgets, and backlight. */
esp_err_t ui_manager_init(void);

/**
 * @brief Submit a new state snapshot for throttled rendering on the next 100 ms LVGL tick.
 * @note Non-blocking (20 ms mutex try); safe to invoke from state_manager listener callbacks.
 */
void ui_manager_request_refresh(const system_state_snapshot_t *snap);

/** Switch active UI mode (e.g., UI_MODE_IDLE turns off backlight; Phase 3 swaps screens). */
void ui_manager_set_mode(ui_mode_t mode);

/** Set and remember backlight brightness percentage (0..100). */
esp_err_t ui_manager_set_brightness(uint8_t percent);

/** Reset the LCD auto-sleep inactivity timer and wake the screen if currently sleeping. */
void ui_manager_notify_activity(void);

/** Return true if the LCD is currently sleeping (UI_MODE_IDLE). */
bool ui_manager_is_sleeping(void);

#ifdef __cplusplus
}
#endif

#endif /* UI_MANAGER_H */
