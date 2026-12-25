/**
 * @file mqtt_codec.c
 * @brief cJSON encoder/decoder for MQTT control commands, state snapshots, ACKs, and telemetry.
 *
 * Security & robustness:
 *   All incoming JSON from <prefix>/cmd is treated as untrusted external data.
 *   Every field's JSON type (bool/string/integer) is explicitly validated before
 *   setting its corresponding bit in ac_command_t::field_mask.
 *
 * Extension point:
 *   To expose a new AC setting over MQTT, parse the JSON key inside
 *   mqtt_codec_parse_command() and serialize it inside mqtt_codec_format_state_json().
 */

#include "mqtt_service.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

static void set_err(char *buf, size_t buf_size, const char *msg)
{
    if (buf != NULL && buf_size > 0) {
        snprintf(buf, buf_size, "%s", (msg != NULL) ? msg : "");
    }
}

esp_err_t mqtt_codec_parse_command(const char *json_str, size_t len,
                                   ac_command_t *out_cmd,
                                   char *err_buf, size_t err_buf_size)
{
    if (json_str == NULL || len == 0 || out_cmd == NULL) {
        set_err(err_buf, err_buf_size, "empty_payload");
        return ESP_ERR_INVALID_ARG;
    }

    memset(out_cmd, 0, sizeof(*out_cmd));
    out_cmd->source = AC_CMD_SOURCE_MQTT;

    cJSON *root = cJSON_ParseWithLength(json_str, len);
    if (root == NULL || !cJSON_IsObject(root)) {
        if (root != NULL) {
            cJSON_Delete(root);
        }
        set_err(err_buf, err_buf_size, "invalid_json");
        return ESP_ERR_INVALID_ARG;
    }

    const cJSON *cmd_id = cJSON_GetObjectItemCaseSensitive(root, "command_id");
    if (cmd_id != NULL) {
        if (!cJSON_IsString(cmd_id) || cmd_id->valuestring == NULL) {
            cJSON_Delete(root);
            set_err(err_buf, err_buf_size, "invalid_command_id");
            return ESP_ERR_INVALID_ARG;
        }
        snprintf(out_cmd->command_id, sizeof(out_cmd->command_id), "%s", cmd_id->valuestring);
    }

    const cJSON *expires = cJSON_GetObjectItemCaseSensitive(root, "expires_at");
    if (expires != NULL) {
        if (!cJSON_IsNumber(expires) || expires->valuedouble < 0.0) {
            cJSON_Delete(root);
            set_err(err_buf, err_buf_size, "invalid_expires_at");
            return ESP_ERR_INVALID_ARG;
        }
        out_cmd->expires_at = (int64_t)llround(expires->valuedouble);
    }

    const cJSON *power = cJSON_GetObjectItemCaseSensitive(root, "power");
    if (power != NULL) {
        if (!cJSON_IsBool(power)) {
            cJSON_Delete(root);
            set_err(err_buf, err_buf_size, "invalid_power");
            return ESP_ERR_INVALID_ARG;
        }
        out_cmd->patch.power = cJSON_IsTrue(power);
        out_cmd->field_mask |= AC_FIELD_POWER;
    }

    const cJSON *mode = cJSON_GetObjectItemCaseSensitive(root, "mode");
    if (mode != NULL) {
        ac_mode_t parsed_mode;
        if (!cJSON_IsString(mode) || !ac_mode_from_str(mode->valuestring, &parsed_mode)) {
            cJSON_Delete(root);
            set_err(err_buf, err_buf_size, "invalid_mode");
            return ESP_ERR_INVALID_ARG;
        }
        out_cmd->patch.mode = parsed_mode;
        out_cmd->field_mask |= AC_FIELD_MODE;
    }

    const cJSON *temp = cJSON_GetObjectItemCaseSensitive(root, "temperature");
    if (temp != NULL) {
        if (!cJSON_IsNumber(temp)) {
            cJSON_Delete(root);
            set_err(err_buf, err_buf_size, "invalid_temperature");
            return ESP_ERR_INVALID_ARG;
        }
        double tv = temp->valuedouble;
        if (tv < 0.0 || tv > 100.0 || floor(tv) != tv) {
            cJSON_Delete(root);
            set_err(err_buf, err_buf_size, "temperature_out_of_range");
            return ESP_ERR_INVALID_ARG;
        }
        out_cmd->patch.temperature_c = (uint8_t)tv;
        out_cmd->field_mask |= AC_FIELD_TEMP;
    }

    const cJSON *fan = cJSON_GetObjectItemCaseSensitive(root, "fan_speed");
    if (fan != NULL) {
        ac_fan_speed_t parsed_fan;
        if (!cJSON_IsString(fan) || !ac_fan_from_str(fan->valuestring, &parsed_fan)) {
            cJSON_Delete(root);
            set_err(err_buf, err_buf_size, "invalid_fan_speed");
            return ESP_ERR_INVALID_ARG;
        }
        out_cmd->patch.fan_speed = parsed_fan;
        out_cmd->field_mask |= AC_FIELD_FAN;
    }

    const cJSON *swing_v = cJSON_GetObjectItemCaseSensitive(root, "swing_v");
    if (swing_v != NULL) {
        ac_swing_v_t parsed_sv;
        if (cJSON_IsBool(swing_v)) {
            parsed_sv = cJSON_IsTrue(swing_v) ? AC_SWING_AUTO : AC_SWING_OFF;
        } else if (cJSON_IsString(swing_v) && ac_swing_v_from_str(swing_v->valuestring, &parsed_sv)) {
            /* parsed_sv set */
        } else {
            cJSON_Delete(root);
            set_err(err_buf, err_buf_size, "invalid_swing_v");
            return ESP_ERR_INVALID_ARG;
        }
        out_cmd->patch.swing_v = parsed_sv;
        out_cmd->field_mask |= AC_FIELD_SWING_V;
    }

    const cJSON *swing_h = cJSON_GetObjectItemCaseSensitive(root, "swing_h");
    if (swing_h != NULL) {
        if (!cJSON_IsBool(swing_h)) {
            cJSON_Delete(root);
            set_err(err_buf, err_buf_size, "invalid_swing_h");
            return ESP_ERR_INVALID_ARG;
        }
        out_cmd->patch.swing_h = cJSON_IsTrue(swing_h);
        out_cmd->field_mask |= AC_FIELD_SWING_H;
    }

    const cJSON *turbo = cJSON_GetObjectItemCaseSensitive(root, "turbo");
    if (turbo != NULL) {
        if (!cJSON_IsBool(turbo)) {
            cJSON_Delete(root);
            set_err(err_buf, err_buf_size, "invalid_turbo");
            return ESP_ERR_INVALID_ARG;
        }
        out_cmd->patch.turbo = cJSON_IsTrue(turbo);
        out_cmd->field_mask |= AC_FIELD_TURBO;
    }

    const cJSON *sleep = cJSON_GetObjectItemCaseSensitive(root, "sleep");
    if (sleep != NULL) {
        if (!cJSON_IsBool(sleep)) {
            cJSON_Delete(root);
            set_err(err_buf, err_buf_size, "invalid_sleep");
            return ESP_ERR_INVALID_ARG;
        }
        out_cmd->patch.sleep = cJSON_IsTrue(sleep);
        out_cmd->field_mask |= AC_FIELD_SLEEP;
    }

    const cJSON *light = cJSON_GetObjectItemCaseSensitive(root, "light");
    if (light != NULL) {
        if (!cJSON_IsBool(light)) {
            cJSON_Delete(root);
            set_err(err_buf, err_buf_size, "invalid_light");
            return ESP_ERR_INVALID_ARG;
        }
        out_cmd->patch.light = cJSON_IsTrue(light);
        out_cmd->field_mask |= AC_FIELD_LIGHT;
    }

    const cJSON *econo = cJSON_GetObjectItemCaseSensitive(root, "econo");
    if (econo != NULL) {
        if (!cJSON_IsBool(econo)) {
            cJSON_Delete(root);
            set_err(err_buf, err_buf_size, "invalid_econo");
            return ESP_ERR_INVALID_ARG;
        }
        out_cmd->patch.econo = cJSON_IsTrue(econo);
        out_cmd->field_mask |= AC_FIELD_ECONO;
    }

    cJSON_Delete(root);

    if (out_cmd->field_mask == 0) {
        set_err(err_buf, err_buf_size, "no_control_fields");
        return ESP_ERR_INVALID_ARG;
    }

    set_err(err_buf, err_buf_size, "");
    return ESP_OK;
}

char *mqtt_codec_format_state_json(const system_state_snapshot_t *snap,
                                   int64_t uptime_s, int64_t epoch_s)
{
    if (snap == NULL) {
        return NULL;
    }

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }

    cJSON *target = cJSON_AddObjectToObject(root, "target_state");
    if (target == NULL) {
        cJSON_Delete(root);
        return NULL;
    }

    cJSON_AddBoolToObject(target, "power", snap->target_state.power);
    cJSON_AddStringToObject(target, "mode", ac_mode_to_str(snap->target_state.mode));
    cJSON_AddNumberToObject(target, "temperature", snap->target_state.temperature_c);
    cJSON_AddStringToObject(target, "fan_speed", ac_fan_to_str(snap->target_state.fan_speed));
    cJSON_AddStringToObject(target, "swing_v", ac_swing_v_to_str(snap->target_state.swing_v));
    cJSON_AddBoolToObject(target, "swing_h", snap->target_state.swing_h);
    cJSON_AddBoolToObject(target, "turbo", snap->target_state.turbo);
    cJSON_AddBoolToObject(target, "sleep", snap->target_state.sleep);
    cJSON_AddBoolToObject(target, "light", snap->target_state.light);

    cJSON_AddStringToObject(root, "command_state", state_command_state_to_str(snap->command_state));
    cJSON_AddStringToObject(root, "observed_state", state_observed_state_to_str(snap->observed_state));
    cJSON_AddNumberToObject(root, "confidence", (double)snap->confidence);
    cJSON_AddStringToObject(root, "protocol", snap->protocol_name);
    cJSON_AddStringToObject(root, "last_command_id", snap->last_command_id);
    cJSON_AddStringToObject(root, "reset_reason", snap->reset_reason);
    cJSON_AddNumberToObject(root, "uptime_s", (double)uptime_s);
    cJSON_AddNumberToObject(root, "timestamp", (double)epoch_s);

    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}

char *mqtt_codec_format_ack_json(const char *command_id, ac_ack_status_t status,
                                 const char *error_msg, int64_t epoch_s)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }

    cJSON_AddStringToObject(root, "command_id", (command_id != NULL) ? command_id : "");
    cJSON_AddStringToObject(root, "status", ac_ack_status_to_str(status));
    cJSON_AddStringToObject(root, "error", (error_msg != NULL) ? error_msg : "");
    cJSON_AddNumberToObject(root, "timestamp", (double)epoch_s);

    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}

char *mqtt_codec_format_telemetry_json(int8_t rssi, uint32_t free_heap,
                                       uint32_t min_free_heap,
                                       int64_t uptime_s, int64_t epoch_s)
{
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }

    cJSON_AddNumberToObject(root, "wifi_rssi", (double)rssi);
    cJSON_AddNumberToObject(root, "free_heap", (double)free_heap);
    cJSON_AddNumberToObject(root, "min_free_heap", (double)min_free_heap);
    cJSON_AddNumberToObject(root, "uptime_s", (double)uptime_s);
    cJSON_AddNumberToObject(root, "timestamp", (double)epoch_s);

    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}
