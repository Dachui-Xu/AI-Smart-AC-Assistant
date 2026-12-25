#ifndef CLI_CONSOLE_H
#define CLI_CONSOLE_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file cli_console.h
 * @brief Interactive USB Serial/JTAG esp_console REPL for provisioning and bench diagnostics.
 *
 * Registered commands: wifi, mqtt, ac, ir_rx, ir_raw, lcd, status, reboot, help.
 */

/** Start the background esp_console REPL task on native USB Serial/JTAG (or UART fallback). */
esp_err_t cli_console_start(void);

#ifdef __cplusplus
}
#endif

#endif /* CLI_CONSOLE_H */
