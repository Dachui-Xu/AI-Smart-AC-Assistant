#ifndef UI_MANAGER_H
#define UI_MANAGER_H

#include <stdint.h>

#include "esp_err.h"
#include "state_manager.h"

#ifdef __cplusplus
extern "C" {
#endif

/* UI state machine modes aligned with Phase 3 LCD character animation states. */
typedef enum {
    UI_MODE_DASHBOARD = 0,
    UI_MODE_IDLE,
    UI_MODE_THINKING,
    UI_MODE_EXECUTING,
    UI_MODE_VERIFYING,
    UI_MODE_SUCCESS,
    UI_MODE_SCHEDULED,
    UI_MODE_AWAY,
    UI_MODE_ERROR,
} ui_mode_t;

esp_err_t ui_manager_init(void);

/* Non-blocking state snapshot handoff; safe to call from state_manager listener callbacks. */
void ui_manager_request_refresh(const system_state_snapshot_t *snap);

void ui_manager_set_mode(ui_mode_t mode);
esp_err_t ui_manager_set_brightness(uint8_t percent);

#ifdef __cplusplus
}
#endif

#endif /* UI_MANAGER_H */
