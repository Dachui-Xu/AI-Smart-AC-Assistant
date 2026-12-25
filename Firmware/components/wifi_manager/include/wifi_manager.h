#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "config_store.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file wifi_manager.h
 * @brief Wi-Fi STA connectivity manager with exponential-backoff reconnect and SNTP time sync.
 *
 * Uses event-driven ESP-IDF Wi-Fi APIs and an esp_timer backoff scheduler (2 s -> 30 s)
 * so disconnect handling never blocks the default system event loop.
 */

/** Callback invoked when STA acquires an IPv4 address (connected=true) or loses link (false). */
typedef void (*wifi_got_ip_cb_t)(bool connected, void *ctx);

/** Initialize TCP/IP netif, default event loop, Wi-Fi STA driver, and reconnect timer. */
esp_err_t wifi_manager_init(void);

/** Register a callback (used by main.c to notify mqtt_service of IP connectivity changes). */
esp_err_t wifi_manager_register_ip_callback(wifi_got_ip_cb_t cb, void *ctx);

/** Load stored Wi-Fi credentials from config_store and start connecting if configured. */
esp_err_t wifi_manager_start(void);

/** Persist new Wi-Fi credentials to NVS and immediately reconnect to the new AP. */
esp_err_t wifi_manager_apply_credentials(const wifi_credentials_t *creds);

/** Erase saved Wi-Fi credentials, stop reconnect attempts, and disconnect STA. */
esp_err_t wifi_manager_clear_credentials(void);

/** Return true if Wi-Fi STA currently holds an IPv4 lease (thread-safe). */
bool wifi_manager_is_connected(void);

/** Return true once SNTP has completed at least one successful time sync (thread-safe). */
bool wifi_manager_is_time_synced(void);

/** Query current AP signal strength in dBm (returns 0 when disconnected). */
int8_t wifi_manager_get_rssi(void);

#ifdef __cplusplus
}
#endif

#endif /* WIFI_MANAGER_H */
