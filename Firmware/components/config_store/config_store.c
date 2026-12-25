/**
 * @file config_store.c
 * @brief CRC32-verified NVS storage implementation with schema versioning and write deduplication.
 *
 * Every persisted record is wrapped in a *_blob_t struct paired with an
 * esp_rom_crc32_le() checksum so corrupted flash sectors or partial writes are
 * detected on load and fall back gracefully to defaults.
 */

#include "config_store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static const char *TAG = "config_store";

#define NVS_NAMESPACE           "ac_cfg"
#define CONFIG_SCHEMA_VERSION   1U      /* Bump if struct binary layouts change across firmware versions */

#define KEY_SCHEMA_VER          "schema_ver"
#define KEY_WIFI                "wifi"
#define KEY_MQTT                "mqtt"
#define KEY_AC_STATE            "ac_state"

typedef struct {
    wifi_credentials_t data;
    uint32_t crc32;
} wifi_blob_t;

typedef struct {
    mqtt_config_data_t data;
    uint32_t crc32;
} mqtt_blob_t;

typedef struct {
    ac_persisted_config_t data;
    uint32_t crc32;
} ac_blob_t;

typedef struct {
    uint16_t count;
    ir_pulse_t pulses[AC_IR_MAX_PULSES];
    uint32_t crc32;
} ir_slot_blob_t;

/* In-RAM shadow copy prevents unnecessary flash erase/write cycles when AC state is unchanged. */
static bool s_ac_cache_valid = false;
static ac_persisted_config_t s_ac_cache;

/* Compute IEEE 802.3 CRC32 using ESP32-S3 ROM helper (zero extra flash footprint). */
static uint32_t calc_crc32(const void *data, size_t len)
{
    return esp_rom_crc32_le(0, (const uint8_t *)data, (uint32_t)len);
}

static void fill_default_ac_config(ac_persisted_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    ac_state_init_default(&cfg->target_state);
    const ac_protocol_adapter_t *def = ac_protocol_get_default();
    if (def != NULL && def->name != NULL) {
        snprintf(cfg->protocol_name, sizeof(cfg->protocol_name), "%s", def->name);
    } else {
        snprintf(cfg->protocol_name, sizeof(cfg->protocol_name), "gree_yaw1f");
    }
}

static void fill_default_mqtt_config(mqtt_config_data_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->topic_prefix, sizeof(cfg->topic_prefix), "%s", CONFIG_AC_MQTT_TOPIC_PREFIX);
    if (strlen(CONFIG_AC_DEV_MQTT_URI) > 0) {
        snprintf(cfg->broker_uri, sizeof(cfg->broker_uri), "%s", CONFIG_AC_DEV_MQTT_URI);
    }
}

esp_err_t config_store_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS partition needs erase (%s), reinitializing", esp_err_to_name(err));
        ESP_RETURN_ON_ERROR(nvs_flash_erase(), TAG, "nvs_flash_erase failed");
        err = nvs_flash_init();
    }
    ESP_RETURN_ON_ERROR(err, TAG, "nvs_flash_init failed");

    nvs_handle_t handle;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle), TAG, "nvs_open failed");

    uint32_t version = 0;
    err = nvs_get_u32(handle, KEY_SCHEMA_VER, &version);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGI(TAG, "Initializing config schema v%u", (unsigned)CONFIG_SCHEMA_VERSION);
        err = nvs_set_u32(handle, KEY_SCHEMA_VER, CONFIG_SCHEMA_VERSION);
        if (err == ESP_OK) {
            err = nvs_commit(handle);
        }
    } else if (err == ESP_OK && version != CONFIG_SCHEMA_VERSION) {
        ESP_LOGW(TAG, "Config schema mismatch (stored=%u, expected=%u), clearing namespace",
                 (unsigned)version, (unsigned)CONFIG_SCHEMA_VERSION);
        err = nvs_erase_all(handle);
        if (err == ESP_OK) {
            err = nvs_set_u32(handle, KEY_SCHEMA_VER, CONFIG_SCHEMA_VERSION);
        }
        if (err == ESP_OK) {
            err = nvs_commit(handle);
        }
    }

    nvs_close(handle);
    return err;
}

esp_err_t config_store_load_wifi(wifi_credentials_t *out_creds, bool *out_valid)
{
    if (out_creds == NULL || out_valid == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out_creds, 0, sizeof(*out_creds));
    *out_valid = false;

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        wifi_blob_t blob;
        size_t len = sizeof(blob);
        err = nvs_get_blob(handle, KEY_WIFI, &blob, &len);
        nvs_close(handle);

        if (err == ESP_OK && len == sizeof(blob)) {
            uint32_t expected_crc = calc_crc32(&blob.data, sizeof(blob.data));
            if (blob.crc32 == expected_crc && blob.data.ssid[0] != '\0') {
                *out_creds = blob.data;
                out_creds->ssid[CONFIG_WIFI_SSID_MAX] = '\0';
                out_creds->password[CONFIG_WIFI_PASS_MAX] = '\0';
                *out_valid = true;
                return ESP_OK;
            }
            ESP_LOGW(TAG, "Stored Wi-Fi blob CRC mismatch or empty SSID");
        }
    }

    /* Optional local dev fallback from Kconfig when NVS is empty */
    if (strlen(CONFIG_AC_DEV_WIFI_SSID) > 0) {
        snprintf(out_creds->ssid, sizeof(out_creds->ssid), "%s", CONFIG_AC_DEV_WIFI_SSID);
        snprintf(out_creds->password, sizeof(out_creds->password), "%s", CONFIG_AC_DEV_WIFI_PASSWORD);
        *out_valid = true;
        ESP_LOGI(TAG, "Using Kconfig development fallback Wi-Fi SSID");
    }

    return ESP_OK;
}

esp_err_t config_store_save_wifi(const wifi_credentials_t *creds)
{
    if (creds == NULL || creds->ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    wifi_blob_t blob;
    memset(&blob, 0, sizeof(blob));
    snprintf(blob.data.ssid, sizeof(blob.data.ssid), "%s", creds->ssid);
    snprintf(blob.data.password, sizeof(blob.data.password), "%s", creds->password);
    blob.crc32 = calc_crc32(&blob.data, sizeof(blob.data));

    nvs_handle_t handle;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle), TAG, "nvs_open failed");
    esp_err_t err = nvs_set_blob(handle, KEY_WIFI, &blob, sizeof(blob));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

esp_err_t config_store_clear_wifi(void)
{
    nvs_handle_t handle;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle), TAG, "nvs_open failed");
    esp_err_t err = nvs_erase_key(handle, KEY_WIFI);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;
    } else if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

esp_err_t config_store_load_mqtt(mqtt_config_data_t *out_cfg, bool *out_valid)
{
    if (out_cfg == NULL || out_valid == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    fill_default_mqtt_config(out_cfg);
    *out_valid = (out_cfg->broker_uri[0] != '\0');

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return ESP_OK;
    }

    mqtt_blob_t blob;
    size_t len = sizeof(blob);
    err = nvs_get_blob(handle, KEY_MQTT, &blob, &len);
    nvs_close(handle);

    if (err == ESP_OK && len == sizeof(blob)) {
        uint32_t expected_crc = calc_crc32(&blob.data, sizeof(blob.data));
        if (blob.crc32 == expected_crc && blob.data.broker_uri[0] != '\0') {
            *out_cfg = blob.data;
            out_cfg->broker_uri[CONFIG_MQTT_URI_MAX - 1] = '\0';
            out_cfg->username[CONFIG_MQTT_USER_MAX - 1] = '\0';
            out_cfg->password[CONFIG_MQTT_PASS_MAX - 1] = '\0';
            out_cfg->topic_prefix[CONFIG_MQTT_PREFIX_MAX - 1] = '\0';
            if (out_cfg->topic_prefix[0] == '\0') {
                snprintf(out_cfg->topic_prefix, sizeof(out_cfg->topic_prefix),
                         "%s", CONFIG_AC_MQTT_TOPIC_PREFIX);
            }
            *out_valid = true;
        } else {
            ESP_LOGW(TAG, "Stored MQTT blob CRC mismatch or empty broker URI");
        }
    }

    return ESP_OK;
}

esp_err_t config_store_save_mqtt(const mqtt_config_data_t *cfg)
{
    if (cfg == NULL || cfg->broker_uri[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    mqtt_blob_t blob;
    memset(&blob, 0, sizeof(blob));
    snprintf(blob.data.broker_uri, sizeof(blob.data.broker_uri), "%s", cfg->broker_uri);
    snprintf(blob.data.username, sizeof(blob.data.username), "%s", cfg->username);
    snprintf(blob.data.password, sizeof(blob.data.password), "%s", cfg->password);
    if (cfg->topic_prefix[0] != '\0') {
        snprintf(blob.data.topic_prefix, sizeof(blob.data.topic_prefix), "%s", cfg->topic_prefix);
    } else {
        snprintf(blob.data.topic_prefix, sizeof(blob.data.topic_prefix),
                 "%s", CONFIG_AC_MQTT_TOPIC_PREFIX);
    }
    blob.crc32 = calc_crc32(&blob.data, sizeof(blob.data));

    nvs_handle_t handle;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle), TAG, "nvs_open failed");
    esp_err_t err = nvs_set_blob(handle, KEY_MQTT, &blob, sizeof(blob));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

esp_err_t config_store_clear_mqtt(void)
{
    nvs_handle_t handle;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle), TAG, "nvs_open failed");
    esp_err_t err = nvs_erase_key(handle, KEY_MQTT);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;
    } else if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

esp_err_t config_store_load_ac(ac_persisted_config_t *out_cfg)
{
    if (out_cfg == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    fill_default_ac_config(out_cfg);

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        ac_blob_t blob;
        size_t len = sizeof(blob);
        err = nvs_get_blob(handle, KEY_AC_STATE, &blob, &len);
        nvs_close(handle);

        if (err == ESP_OK && len == sizeof(blob)) {
            uint32_t expected_crc = calc_crc32(&blob.data, sizeof(blob.data));
            if (blob.crc32 == expected_crc) {
                *out_cfg = blob.data;
                out_cfg->protocol_name[AC_PROTOCOL_NAME_MAX - 1] = '\0';
                if (ac_protocol_find(out_cfg->protocol_name) == NULL) {
                    ESP_LOGW(TAG, "Unknown persisted protocol '%s', reverting to default",
                             out_cfg->protocol_name);
                    snprintf(out_cfg->protocol_name, sizeof(out_cfg->protocol_name),
                             "%s", ac_protocol_get_default()->name);
                }
            } else {
                ESP_LOGW(TAG, "Stored AC state CRC mismatch, using defaults");
            }
        }
    }

    s_ac_cache = *out_cfg;
    s_ac_cache_valid = true;
    return ESP_OK;
}

esp_err_t config_store_save_ac(const ac_persisted_config_t *cfg)
{
    if (cfg == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* Skip flash write if nothing actually changed. */
    if (s_ac_cache_valid &&
        ac_state_equals(&s_ac_cache.target_state, &cfg->target_state) &&
        strncmp(s_ac_cache.protocol_name, cfg->protocol_name, AC_PROTOCOL_NAME_MAX) == 0) {
        return ESP_OK;
    }

    ac_blob_t blob;
    memset(&blob, 0, sizeof(blob));
    blob.data = *cfg;
    blob.data.protocol_name[AC_PROTOCOL_NAME_MAX - 1] = '\0';
    blob.crc32 = calc_crc32(&blob.data, sizeof(blob.data));

    nvs_handle_t handle;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle), TAG, "nvs_open failed");
    esp_err_t err = nvs_set_blob(handle, KEY_AC_STATE, &blob, sizeof(blob));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);

    if (err == ESP_OK) {
        s_ac_cache = blob.data;
        s_ac_cache_valid = true;
    }
    return err;
}

esp_err_t config_store_save_ir_slot(uint8_t slot, const ir_pulse_t *pulses, size_t count)
{
    if (slot >= CONFIG_IR_RAW_SLOT_COUNT || pulses == NULL || count == 0 || count > AC_IR_MAX_PULSES) {
        return ESP_ERR_INVALID_ARG;
    }

    char key[16];
    snprintf(key, sizeof(key), "ir_slot_%u", (unsigned)slot);

    ir_slot_blob_t *blob = calloc(1, sizeof(ir_slot_blob_t));
    if (blob == NULL) {
        return ESP_ERR_NO_MEM;
    }
    blob->count = (uint16_t)count;
    memcpy(blob->pulses, pulses, count * sizeof(ir_pulse_t));
    blob->crc32 = calc_crc32(blob, offsetof(ir_slot_blob_t, crc32));

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_blob(handle, key, blob, sizeof(*blob));
        if (err == ESP_OK) {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
    }

    free(blob);
    return err;
}

esp_err_t config_store_load_ir_slot(uint8_t slot, ir_pulse_t *out_pulses,
                                    size_t max_pulses, size_t *out_count)
{
    if (slot >= CONFIG_IR_RAW_SLOT_COUNT || out_pulses == NULL || out_count == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_count = 0;

    char key[16];
    snprintf(key, sizeof(key), "ir_slot_%u", (unsigned)slot);

    ir_slot_blob_t *blob = calloc(1, sizeof(ir_slot_blob_t));
    if (blob == NULL) {
        return ESP_ERR_NO_MEM;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_OK) {
        size_t len = sizeof(*blob);
        err = nvs_get_blob(handle, key, blob, &len);
        nvs_close(handle);

        if (err == ESP_OK) {
            uint32_t expected_crc = calc_crc32(blob, offsetof(ir_slot_blob_t, crc32));
            if (len != sizeof(*blob) || blob->crc32 != expected_crc ||
                blob->count == 0 || blob->count > AC_IR_MAX_PULSES) {
                err = ESP_ERR_INVALID_CRC;
            } else if (blob->count > max_pulses) {
                err = ESP_ERR_INVALID_SIZE;
            } else {
                memcpy(out_pulses, blob->pulses, blob->count * sizeof(ir_pulse_t));
                *out_count = blob->count;
            }
        }
    }

    free(blob);
    return err;
}
