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

/**
 * @file mqtt_service.h
 * @brief MQTT transport service and cJSON payload codec for remote AC control.
 *
 * Topic layout (default prefix "home/ac", configurable in NVS/Kconfig):
 *   - Subscribe: <prefix>/cmd           (QoS 1 JSON control commands)
 *   - Publish:   <prefix>/state         (QoS 1 retained full controller state)
 *   - Publish:   <prefix>/ack           (QoS 1 per-command execution receipt)
 *   - Publish:   <prefix>/availability  (QoS 1 retained "online" / LWT "offline")
 *   - Publish:   <prefix>/telemetry     (QoS 0 periodic heap/RSSI/uptime heartbeat)
 */

/** Callback invoked when a syntactically valid command JSON arrives on <prefix>/cmd. */
typedef esp_err_t (*mqtt_cmd_cb_t)(const ac_command_t *cmd, void *ctx);

/** Load MQTT config from config_store, derive MAC-based client_id, and create telemetry timer. */
esp_err_t mqtt_service_init(void);

/** Register the downstream command handler (ac_manager_submit_command). */
esp_err_t mqtt_service_register_cmd_callback(mqtt_cmd_cb_t cb, void *ctx);

/** Notify MQTT service of Wi-Fi IP up/down transitions; starts or stops the client cleanly. */
void mqtt_service_on_network_state(bool network_up);

/** Reload broker URI/credentials/topic prefix from NVS and reconnect if Wi-Fi is up. */
esp_err_t mqtt_service_reload_config(void);

/** Enqueue retained JSON state snapshot onto <prefix>/state (non-blocking). */
esp_err_t mqtt_service_publish_state(const system_state_snapshot_t *snap);

/** Enqueue command execution receipt onto <prefix>/ack (non-blocking). */
esp_err_t mqtt_service_publish_ack(const char *command_id,
                                   ac_ack_status_t status,
                                   const char *error_msg);

/** Enqueue periodic health metrics (RSSI, heap, uptime) onto <prefix>/telemetry. */
esp_err_t mqtt_service_publish_telemetry(int8_t rssi);

/* Pure JSON codec helpers (malloc-backed return strings must be freed by caller with free()). */

/** Parse incoming <prefix>/cmd JSON payload into a partial-patch ac_command_t. */
esp_err_t mqtt_codec_parse_command(const char *json_str, size_t len,
                                   ac_command_t *out_cmd,
                                   char *err_buf, size_t err_buf_size);

/** Serialize system_state_snapshot_t to compact JSON for <prefix>/state. */
char *mqtt_codec_format_state_json(const system_state_snapshot_t *snap,
                                   int64_t uptime_s, int64_t epoch_s);

/** Serialize command ACK status and optional error message to JSON for <prefix>/ack. */
char *mqtt_codec_format_ack_json(const char *command_id, ac_ack_status_t status,
                                 const char *error_msg, int64_t epoch_s);

/** Serialize runtime health telemetry to JSON for <prefix>/telemetry. */
char *mqtt_codec_format_telemetry_json(int8_t rssi, uint32_t free_heap,
                                       uint32_t min_free_heap,
                                       int64_t uptime_s, int64_t epoch_s);

#ifdef __cplusplus
}
#endif

#endif /* MQTT_SERVICE_H */
