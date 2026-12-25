/**
 * @file ac_cmd_validator.c
 * @brief Platform-independent command validation, expiration check, partial merge, and deduplication.
 *
 * Intentionally free of FreeRTOS/ESP-IDF runtime calls so it compiles and runs
 * directly under host gcc unit tests (Firmware/host_tests/test_phase1.c).
 */

#include "ac_manager.h"

#include <stdio.h>
#include <string.h>

/* Sanity floor (~Nov 2023) ensuring system clock is past epoch 1970 before enforcing expires_at. */
#define MIN_VALID_UNIX_EPOCH    1700000000LL

static void set_err(char *buf, size_t size, const char *msg)
{
    if (buf != NULL && size > 0) {
        snprintf(buf, size, "%s", (msg != NULL) ? msg : "");
    }
}

void ac_cmd_dedup_init(ac_cmd_dedup_cache_t *cache)
{
    if (cache == NULL) {
        return;
    }
    memset(cache, 0, sizeof(*cache));
}

bool ac_cmd_dedup_contains(const ac_cmd_dedup_cache_t *cache, const char *command_id)
{
    if (cache == NULL || command_id == NULL || command_id[0] == '\0') {
        return false;
    }
    for (size_t i = 0; i < AC_CMD_DEDUP_SLOTS; i++) {
        if (cache->ids[i][0] != '\0' &&
            strncmp(cache->ids[i], command_id, AC_COMMAND_ID_MAX) == 0) {
            return true;
        }
    }
    return false;
}

void ac_cmd_dedup_record(ac_cmd_dedup_cache_t *cache, const char *command_id)
{
    if (cache == NULL || command_id == NULL || command_id[0] == '\0') {
        return;
    }
    snprintf(cache->ids[cache->next_idx], AC_COMMAND_ID_MAX, "%s", command_id);
    cache->next_idx = (cache->next_idx + 1U) % AC_CMD_DEDUP_SLOTS;
}

ac_ack_status_t ac_cmd_validate_and_merge(const ac_command_t *cmd,
                                          const ac_state_t *current_state,
                                          const ac_protocol_adapter_t *adapter,
                                          const ac_cmd_dedup_cache_t *dedup,
                                          bool time_synced,
                                          int64_t now_epoch,
                                          ac_state_t *out_merged,
                                          char *err_buf,
                                          size_t err_buf_size)
{
    if (cmd == NULL || current_state == NULL || adapter == NULL || out_merged == NULL) {
        set_err(err_buf, err_buf_size, "internal_null_arg");
        return AC_ACK_ERROR;
    }

    if (cmd->command_id[0] != '\0' && ac_cmd_dedup_contains(dedup, cmd->command_id)) {
        set_err(err_buf, err_buf_size, "duplicate_command_id");
        return AC_ACK_DUPLICATE;
    }

    if (cmd->expires_at > 0) {
        if (!time_synced || now_epoch < MIN_VALID_UNIX_EPOCH) {
            set_err(err_buf, err_buf_size, "clock_not_synced");
            return AC_ACK_EXPIRED;
        }
        if (now_epoch > cmd->expires_at) {
            set_err(err_buf, err_buf_size, "command_expired");
            return AC_ACK_EXPIRED;
        }
    }

    if (cmd->field_mask == 0) {
        set_err(err_buf, err_buf_size, "no_control_fields");
        return AC_ACK_INVALID;
    }

    ac_state_t merged = *current_state;

    if ((cmd->field_mask & AC_FIELD_TOGGLE_PWR) != 0U) {
        merged.power = !merged.power;
    }
    if ((cmd->field_mask & AC_FIELD_POWER) != 0U) {
        merged.power = cmd->patch.power;
    }
    if ((cmd->field_mask & AC_FIELD_MODE) != 0U) {
        if (cmd->patch.mode > AC_MODE_HEAT) {
            set_err(err_buf, err_buf_size, "invalid_mode");
            return AC_ACK_INVALID;
        }
        merged.mode = cmd->patch.mode;
    }
    if ((cmd->field_mask & AC_FIELD_TEMP) != 0U) {
        if (cmd->patch.temperature_c < adapter->min_temp_c ||
            cmd->patch.temperature_c > adapter->max_temp_c) {
            snprintf(err_buf, err_buf_size, "temp_out_of_range_%u_%u",
                     (unsigned)adapter->min_temp_c, (unsigned)adapter->max_temp_c);
            return AC_ACK_INVALID;
        }
        merged.temperature_c = cmd->patch.temperature_c;
    }
    if ((cmd->field_mask & AC_FIELD_FAN) != 0U) {
        if (cmd->patch.fan_speed > AC_FAN_HIGH) {
            set_err(err_buf, err_buf_size, "invalid_fan_speed");
            return AC_ACK_INVALID;
        }
        merged.fan_speed = cmd->patch.fan_speed;
    }
    if ((cmd->field_mask & AC_FIELD_SWING_V) != 0U) {
        if (cmd->patch.swing_v > AC_SWING_DOWN) {
            set_err(err_buf, err_buf_size, "invalid_swing_v");
            return AC_ACK_INVALID;
        }
        merged.swing_v = cmd->patch.swing_v;
    }
    if ((cmd->field_mask & AC_FIELD_SWING_H) != 0U) {
        merged.swing_h = cmd->patch.swing_h;
    }
    if ((cmd->field_mask & AC_FIELD_TURBO) != 0U) {
        merged.turbo = cmd->patch.turbo;
    }
    if ((cmd->field_mask & AC_FIELD_SLEEP) != 0U) {
        merged.sleep = cmd->patch.sleep;
    }
    if ((cmd->field_mask & AC_FIELD_LIGHT) != 0U) {
        merged.light = cmd->patch.light;
    }
    if ((cmd->field_mask & AC_FIELD_ECONO) != 0U) {
        merged.econo = cmd->patch.econo;
    }

    /* Final safety clamp check on merged temperature */
    if (merged.temperature_c < adapter->min_temp_c ||
        merged.temperature_c > adapter->max_temp_c) {
        snprintf(err_buf, err_buf_size, "temp_out_of_range_%u_%u",
                 (unsigned)adapter->min_temp_c, (unsigned)adapter->max_temp_c);
        return AC_ACK_INVALID;
    }

    *out_merged = merged;
    set_err(err_buf, err_buf_size, "");
    return AC_ACK_OK;
}
