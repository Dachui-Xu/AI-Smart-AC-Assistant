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

#define AC_CMD_DEDUP_SLOTS  4

typedef struct {
    char ids[AC_CMD_DEDUP_SLOTS][AC_COMMAND_ID_MAX];
    size_t next_idx;
} ac_cmd_dedup_cache_t;

/* Pure validation and merge engine (unit-tested on host and used by ac_ctrl_task). */
void ac_cmd_dedup_init(ac_cmd_dedup_cache_t *cache);
bool ac_cmd_dedup_contains(const ac_cmd_dedup_cache_t *cache, const char *command_id);
void ac_cmd_dedup_record(ac_cmd_dedup_cache_t *cache, const char *command_id);

ac_ack_status_t ac_cmd_validate_and_merge(const ac_command_t *cmd,
                                          const ac_state_t *current_state,
                                          const ac_protocol_adapter_t *adapter,
                                          const ac_cmd_dedup_cache_t *dedup,
                                          bool time_synced,
                                          int64_t now_epoch,
                                          ac_state_t *out_merged,
                                          char *err_buf,
                                          size_t err_buf_size);

esp_err_t ac_manager_init(const char *initial_protocol);
esp_err_t ac_manager_submit_command(const ac_command_t *cmd);
esp_err_t ac_manager_set_protocol(const char *protocol_name);
esp_err_t ac_manager_send_raw_slot(uint8_t slot);

#ifdef __cplusplus
}
#endif

#endif /* AC_MANAGER_H */
