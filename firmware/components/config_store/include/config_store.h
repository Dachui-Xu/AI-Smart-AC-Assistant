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

#define CONFIG_WIFI_SSID_MAX        32
#define CONFIG_WIFI_PASS_MAX        64
#define CONFIG_MQTT_URI_MAX         128
#define CONFIG_MQTT_USER_MAX        64
#define CONFIG_MQTT_PASS_MAX        64
#define CONFIG_MQTT_PREFIX_MAX      32
#define CONFIG_IR_RAW_SLOT_COUNT    4

typedef struct {
    char ssid[CONFIG_WIFI_SSID_MAX + 1];
    char password[CONFIG_WIFI_PASS_MAX + 1];
} wifi_credentials_t;

typedef struct {
    char broker_uri[CONFIG_MQTT_URI_MAX];
    char username[CONFIG_MQTT_USER_MAX];
    char password[CONFIG_MQTT_PASS_MAX];
    char topic_prefix[CONFIG_MQTT_PREFIX_MAX];
} mqtt_config_data_t;

typedef struct {
    ac_state_t target_state;
    char protocol_name[AC_PROTOCOL_NAME_MAX];
} ac_persisted_config_t;

esp_err_t config_store_init(void);

esp_err_t config_store_load_wifi(wifi_credentials_t *out_creds, bool *out_valid);
esp_err_t config_store_save_wifi(const wifi_credentials_t *creds);
esp_err_t config_store_clear_wifi(void);

esp_err_t config_store_load_mqtt(mqtt_config_data_t *out_cfg, bool *out_valid);
esp_err_t config_store_save_mqtt(const mqtt_config_data_t *cfg);
esp_err_t config_store_clear_mqtt(void);

esp_err_t config_store_load_ac(ac_persisted_config_t *out_cfg);
esp_err_t config_store_save_ac(const ac_persisted_config_t *cfg);

esp_err_t config_store_save_ir_slot(uint8_t slot, const ir_pulse_t *pulses, size_t count);
esp_err_t config_store_load_ir_slot(uint8_t slot, ir_pulse_t *out_pulses,
                                    size_t max_pulses, size_t *out_count);

#ifdef __cplusplus
}
#endif

#endif /* CONFIG_STORE_H */
