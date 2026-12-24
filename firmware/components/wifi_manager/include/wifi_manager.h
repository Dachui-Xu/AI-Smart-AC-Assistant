#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "config_store.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*wifi_got_ip_cb_t)(bool connected, void *ctx);

esp_err_t wifi_manager_init(void);
esp_err_t wifi_manager_register_ip_callback(wifi_got_ip_cb_t cb, void *ctx);
esp_err_t wifi_manager_start(void);
esp_err_t wifi_manager_apply_credentials(const wifi_credentials_t *creds);
esp_err_t wifi_manager_clear_credentials(void);

bool wifi_manager_is_connected(void);
bool wifi_manager_is_time_synced(void);
int8_t wifi_manager_get_rssi(void);

#ifdef __cplusplus
}
#endif

#endif /* WIFI_MANAGER_H */
