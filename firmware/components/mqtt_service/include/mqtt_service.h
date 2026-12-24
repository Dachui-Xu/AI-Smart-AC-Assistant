#ifndef MQTT_SERVICE_H
#define MQTT_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "ac_command.h"
#include "state_manager.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef esp_err_t (*mqtt_cmd_cb_t)(const ac_command_t *cmd, void *ctx);

esp_err_t mqtt_service_init(void);
esp_err_t mqtt_service_register_cmd_callback(mqtt_cmd_cb_t cb, void *ctx);

/* Invoked when Wi-Fi IP connectivity changes. */
void mqtt_service_on_network_state(bool network_up);
esp_err_t mqtt_service_reload_config(void);

esp_err_t mqtt_service_publish_state(const system_state_snapshot_t *snap);
esp_err_t mqtt_service_publish_ack(const char *command_id,
                                   ac_ack_status_t status,
                                   const char *error_msg);
esp_err_t mqtt_service_publish_telemetry(int8_t rssi);

/* Pure JSON codec helpers (exposed for diagnostics and testing). */
esp_err_t mqtt_codec_parse_command(const char *json_str, size_t len,
                                   ac_command_t *out_cmd,
                                   char *err_buf, size_t err_buf_size);
char *mqtt_codec_format_state_json(const system_state_snapshot_t *snap,
                                   int64_t uptime_s, int64_t epoch_s);
char *mqtt_codec_format_ack_json(const char *command_id, ac_ack_status_t status,
                                 const char *error_msg, int64_t epoch_s);
char *mqtt_codec_format_telemetry_json(int8_t rssi, uint32_t free_heap,
                                       uint32_t min_free_heap,
                                       int64_t uptime_s, int64_t epoch_s);

#ifdef __cplusplus
}
#endif

#endif /* MQTT_SERVICE_H */
