#ifndef CONFIG_STORE_H
#define CONFIG_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "ac_protocol.h"
#include "ac_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file config_store.h
 * @brief CRC32-protected NVS persistent storage for credentials, AC state, and learned IR frames.
 *
 * Security note: Wi-Fi and MQTT credentials are never hardcoded in source files;
 * they are provisioned at runtime over the USB console and stored in NVS
 * namespace "ac_cfg" (with optional empty-by-default Kconfig local dev fallback).
 */

#define CONFIG_WIFI_SSID_MAX        32  /**< IEEE 802.11 max SSID byte length */
#define CONFIG_WIFI_PASS_MAX        64  /**< WPA2-PSK max passphrase length */
#define CONFIG_MQTT_URI_MAX         128 /**< Broker URI buffer (e.g., mqtt://192.168.1.10:1883) */
#define CONFIG_MQTT_USER_MAX        64  /**< Optional MQTT username buffer */
#define CONFIG_MQTT_PASS_MAX        64  /**< Optional MQTT password buffer */
#define CONFIG_MQTT_PREFIX_MAX      32  /**< Topic namespace prefix (default "home/ac") */
#define CONFIG_IR_RAW_SLOT_COUNT    4   /**< Number of NVS slots for raw learned IR waveforms */

/** Persisted Wi-Fi station credentials (NUL-terminated strings). */
typedef struct {
    char ssid[CONFIG_WIFI_SSID_MAX + 1];
    char password[CONFIG_WIFI_PASS_MAX + 1];
} wifi_credentials_t;

/** Persisted MQTT broker connection and topic configuration. */
typedef struct {
    char broker_uri[CONFIG_MQTT_URI_MAX];
    char username[CONFIG_MQTT_USER_MAX];
    char password[CONFIG_MQTT_PASS_MAX];
    char topic_prefix[CONFIG_MQTT_PREFIX_MAX];
} mqtt_config_data_t;

/** Persisted AC target state and active IR protocol adapter name. */
typedef struct {
    ac_state_t target_state;
    char protocol_name[AC_PROTOCOL_NAME_MAX];
} ac_persisted_config_t;

/** Initialize NVS flash (erasing/reinitializing if truncated) and verify config schema version. */
esp_err_t config_store_init(void);

/** Load Wi-Fi credentials from NVS (or Kconfig dev fallback); sets *out_valid=false if unset. */
esp_err_t config_store_load_wifi(wifi_credentials_t *out_creds, bool *out_valid);

/** Save Wi-Fi credentials with CRC32 integrity check into NVS. */
esp_err_t config_store_save_wifi(const wifi_credentials_t *creds);

/** Erase saved Wi-Fi credentials from NVS. */
esp_err_t config_store_clear_wifi(void);

/** Load MQTT broker config from NVS (or Kconfig dev fallback); sets *out_valid=false if URI empty. */
esp_err_t config_store_load_mqtt(mqtt_config_data_t *out_cfg, bool *out_valid);

/** Save MQTT broker URI, optional auth credentials, and topic prefix with CRC32 into NVS. */
esp_err_t config_store_save_mqtt(const mqtt_config_data_t *cfg);

/** Erase saved MQTT configuration from NVS. */
esp_err_t config_store_clear_mqtt(void);

/** Load last saved AC state and protocol name; falls back to safe factory defaults if absent/corrupt. */
esp_err_t config_store_load_ac(ac_persisted_config_t *out_cfg);

/** Persist AC state and protocol name (skips flash write when unchanged to reduce flash wear). */
esp_err_t config_store_save_ac(const ac_persisted_config_t *cfg);

/** Persist a captured raw IR waveform into slot 0..(CONFIG_IR_RAW_SLOT_COUNT - 1). */
esp_err_t config_store_save_ir_slot(uint8_t slot, const ir_pulse_t *pulses, size_t count);

/** Load a previously learned raw IR waveform from slot 0..(CONFIG_IR_RAW_SLOT_COUNT - 1). */
esp_err_t config_store_load_ir_slot(uint8_t slot, ir_pulse_t *out_pulses,
                                    size_t max_pulses, size_t *out_count);

#ifdef __cplusplus
}
#endif

#endif /* CONFIG_STORE_H */
