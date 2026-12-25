#ifndef AC_MANAGER_H
#define AC_MANAGER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "ac_command.h"
#include "ac_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @file ac_manager.h
 * @brief Serialized AC control coordinator, command validator, and deduplication cache.
 *
 * All control sources (MQTT, USB CLI, onboard BOOT button) enqueue commands into
 * ac_manager's single FreeRTOS worker task (ac_ctrl_task). Serialization eliminates
 * concurrent IR TX races, state merge races, and NVS write conflicts.
 */

#define AC_CMD_DEDUP_SLOTS  4   /**< Ring-buffer depth for recent command_id deduplication */

/** Fixed-size ring buffer storing recently executed command IDs to enforce idempotency. */
typedef struct {
    char ids[AC_CMD_DEDUP_SLOTS][AC_COMMAND_ID_MAX];
    size_t next_idx;
} ac_cmd_dedup_cache_t;

/* Pure validation and merge engine (compiled for both firmware and host unit tests). */

/** Reset all entries in the command_id deduplication ring buffer. */
void ac_cmd_dedup_init(ac_cmd_dedup_cache_t *cache);

/** Return true if @p command_id is already present in the deduplication ring buffer. */
bool ac_cmd_dedup_contains(const ac_cmd_dedup_cache_t *cache, const char *command_id);

/** Record @p command_id into the ring buffer, overwriting the oldest entry when full. */
void ac_cmd_dedup_record(ac_cmd_dedup_cache_t *cache, const char *command_id);

/**
 * @brief Validate a command and merge its masked patch onto @p current_state.
 *
 * Validation order:
 *   1. Duplicate command_id check (AC_ACK_DUPLICATE)
 *   2. Expiration check against SNTP epoch when expires_at > 0 (AC_ACK_EXPIRED)
 *   3. Non-empty field_mask and per-field range checks against adapter limits (AC_ACK_INVALID)
 *   4. Merge onto copy of @p current_state and emit @p out_merged (AC_ACK_OK)
 */
ac_ack_status_t ac_cmd_validate_and_merge(const ac_command_t *cmd,
                                          const ac_state_t *current_state,
                                          const ac_protocol_adapter_t *adapter,
                                          const ac_cmd_dedup_cache_t *dedup,
                                          bool time_synced,
                                          int64_t now_epoch,
                                          ac_state_t *out_merged,
                                          char *err_buf,
                                          size_t err_buf_size);

/** Initialize ac_ctrl_task, command queue, BOOT button monitor, and active protocol adapter. */
esp_err_t ac_manager_init(const char *initial_protocol);

/** Thread-safely enqueue a control command for asynchronous execution by ac_ctrl_task. */
esp_err_t ac_manager_submit_command(const ac_command_t *cmd);

/** Switch the active IR protocol adapter at runtime (e.g., "gree_ybofb") and persist to NVS. */
esp_err_t ac_manager_set_protocol(const char *protocol_name);

/** Replay a learned raw IR waveform stored in NVS slot 0..(CONFIG_IR_RAW_SLOT_COUNT - 1). */
esp_err_t ac_manager_send_raw_slot(uint8_t slot);

#ifdef __cplusplus
}
#endif

#endif /* AC_MANAGER_H */
