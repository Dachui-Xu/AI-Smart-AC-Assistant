/**
 * @file ac_manager.c
 * @brief Central AC control worker task coordinating validation, IR encoding, RMT TX, NVS, and MQTT ACKs.
 *
 * Architecture:
 *   - All control mutations (MQTT commands, CLI commands, BOOT button presses,
 *     protocol switches, and raw IR slot replays) enter s_work_queue and execute
 *     strictly one-at-a-time inside ac_ctrl_task (priority 6).
 *   - Subscribes to the ESP Task Watchdog (TWDT) and wakes every 5 s to feed it.
 *   - Onboard BOOT button (GPIO0) uses a GPIO_INTR_LOW_LEVEL interrupt + Light
 *     Sleep GPIO wakeup (0 Hz polling while idle). A 50 ms gesture FSM timer
 *     starts only on button press and stops as soon as the button and 5 s menu
 *     focus return to idle.
 */

#include "ac_manager.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"

#include "board_config.h"
#include "config_store.h"
#include "device_hw.h"
#include "ir_driver.h"
#include "mqtt_service.h"
#include "state_manager.h"
#include "ui_manager.h"

static const char *TAG = "ac_manager";

#define AC_CMD_QUEUE_DEPTH      12      /* Pending command + button event queue depth */
#define AC_CTRL_TASK_STACK      4096
#define AC_CTRL_TASK_PRIO       6       /* Higher than UI (4) and CLI (3) for responsive IR TX */
#define AC_CTRL_WDT_POLL_MS     5000    /* Queue receive timeout to reset Task Watchdog (< 10 s WDT) */
#define BTN_POLL_PERIOD_MS      50      /* Gesture FSM cadence while button/menu is active */
#define BTN_LONG_PRESS_TICKS    12      /* 600 ms hold triggers item adjustment */
#define BTN_LONG_REPEAT_TICKS   8       /* Repeat every 400 ms while holding TEMP */
#define BTN_DOUBLE_CLICK_TICKS  7       /* 350 ms window after release to detect double-click */
#define BTN_FOCUS_TIMEOUT_TICKS 100     /* 5 s inactivity auto-exits menu focus */

typedef enum {
    WORK_TYPE_AC_CMD = 0,
    WORK_TYPE_SET_PROTOCOL,
    WORK_TYPE_SEND_RAW_SLOT,
    WORK_TYPE_BTN_WAKE,
    WORK_TYPE_BTN_TICK,
} ac_work_type_t;

typedef struct {
    ac_work_type_t type;
    union {
        ac_command_t cmd;
        char protocol_name[AC_PROTOCOL_NAME_MAX];
        uint8_t raw_slot;
    } data;
} ac_work_item_t;

static QueueHandle_t s_work_queue = NULL;
static TaskHandle_t s_ctrl_task = NULL;
static esp_timer_handle_t s_btn_timer = NULL;

/* Owned exclusively by ac_ctrl_task after init -> no mutex required during execution. */
static const ac_protocol_adapter_t *s_adapter = NULL;
static ac_cmd_dedup_cache_t s_dedup;
static ir_pulse_t s_tx_pulse_buf[AC_IR_MAX_PULSES];

/* Single-button FSM state for BOOT key (GPIO0, active LOW; accessed only in ac_ctrl_task). */
static bool s_btn_timer_active = false;
static bool s_btn_pressed = false;
static bool s_btn_wake_swallow = false;
static bool s_btn_long_handled = false;
static uint8_t s_btn_hold_ticks = 0;
static uint8_t s_btn_repeat_ticks = 0;
static bool s_btn_wait_double = false;
static uint8_t s_btn_double_ticks = 0;
static ac_focus_item_t s_btn_focus = AC_FOCUS_NONE;
static uint16_t s_btn_idle_ticks = 0;

/* Fallback flag set by ISR only if s_work_queue was momentarily full. */
static volatile bool s_btn_wake_missed = false;

static void handle_ac_command(const ac_command_t *cmd);
static void handle_set_protocol(const char *protocol_name);

static void boot_btn_isr_handler(void *arg)
{
    (void)arg;
    /* Disable level-triggered IRQ immediately to prevent an interrupt storm while held LOW. */
    gpio_intr_disable(BOARD_BOOT_BTN_GPIO);

    ac_work_item_t item = {
        .type = WORK_TYPE_BTN_WAKE,
    };
    BaseType_t high_prio_woken = pdFALSE;
    if (s_work_queue != NULL) {
        if (xQueueSendFromISR(s_work_queue, &item, &high_prio_woken) != pdTRUE) {
            s_btn_wake_missed = true;
        }
    } else {
        s_btn_wake_missed = true;
    }

    if (high_prio_woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

static void boot_btn_timer_cb(void *arg)
{
    (void)arg;
    if (s_work_queue == NULL) {
        return;
    }
    ac_work_item_t item = {
        .type = WORK_TYPE_BTN_TICK,
    };
    (void)xQueueSend(s_work_queue, &item, 0);
}

static void btn_step_focus(int direction)
{
    int total = (int)AC_FOCUS_COUNT - 1; /* Cycle POWER..PROTO (indices 1..AC_FOCUS_COUNT-1) */
    if (s_btn_focus == AC_FOCUS_NONE) {
        s_btn_focus = (direction > 0) ? AC_FOCUS_POWER : (ac_focus_item_t)(AC_FOCUS_COUNT - 1);
    } else {
        int idx = (int)s_btn_focus - 1;
        idx = (idx + direction + total) % total;
        s_btn_focus = (ac_focus_item_t)(idx + 1);
    }
    s_btn_idle_ticks = 0;
    ui_manager_notify_activity();
    state_manager_set_focus(s_btn_focus);
}

static void btn_apply_focus_action(void)
{
    if (s_btn_focus == AC_FOCUS_NONE) {
        s_btn_focus = AC_FOCUS_POWER;
        state_manager_set_focus(s_btn_focus);
    }
    s_btn_idle_ticks = 0;
    ui_manager_notify_activity();

    system_state_snapshot_t snap;
    state_manager_get_snapshot(&snap);

    if (s_btn_focus == AC_FOCUS_PROTO) {
        const ac_protocol_adapter_t *list[8];
        size_t count = ac_protocol_list(list, 8);
        if (count == 0) {
            return;
        }
        size_t next_idx = 0;
        for (size_t i = 0; i < count; i++) {
            if (strcmp(list[i]->name, snap.protocol_name) == 0) {
                next_idx = (i + 1U) % count;
                break;
            }
        }
        handle_set_protocol(list[next_idx]->name);
        return;
    }

    ac_command_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    cmd.source = AC_CMD_SOURCE_BUTTON;
    snprintf(cmd.command_id, sizeof(cmd.command_id), "btn_%lld",
             (long long)(esp_timer_get_time() / 1000LL));

    switch (s_btn_focus) {
        case AC_FOCUS_POWER:
            cmd.field_mask = AC_FIELD_TOGGLE_PWR;
            break;

        case AC_FOCUS_TEMP: {
            const ac_protocol_adapter_t *ad = ac_protocol_find(snap.protocol_name);
            uint8_t min_t = (ad != NULL) ? ad->min_temp_c : 16U;
            uint8_t max_t = (ad != NULL) ? ad->max_temp_c : 30U;
            uint8_t next_t = (uint8_t)(snap.target_state.temperature_c + 1U);
            if (next_t < min_t || next_t > max_t) {
                next_t = min_t;
            }
            cmd.patch.temperature_c = next_t;
            cmd.field_mask = AC_FIELD_TEMP;
            break;
        }

        case AC_FOCUS_MODE:
            cmd.patch.mode = (ac_mode_t)(((int)snap.target_state.mode + 1) % ((int)AC_MODE_HEAT + 1));
            cmd.field_mask = AC_FIELD_MODE;
            break;

        case AC_FOCUS_FAN:
            cmd.patch.fan_speed = (ac_fan_speed_t)(((int)snap.target_state.fan_speed + 1) % ((int)AC_FAN_HIGH + 1));
            cmd.field_mask = AC_FIELD_FAN;
            break;

        case AC_FOCUS_SWING:
            cmd.patch.swing_v = (ac_swing_v_t)(((int)snap.target_state.swing_v + 1) % ((int)AC_SWING_DOWN + 1));
            cmd.field_mask = AC_FIELD_SWING_V;
            break;

        default:
            return;
    }

    handle_ac_command(&cmd);
}

/*
 * On-demand 50 ms gesture FSM tick executed in ac_ctrl_task while active:
 *   - If LCD is sleeping, first press only wakes the screen.
 *   - Single-click: highlight next dashboard option
 *   - Double-click: highlight previous dashboard option
 *   - Long-press (>= 600 ms): adjust/apply current option immediately (repeats on TEMP)
 *   - 5 s inactivity: clear highlight, stop 50 ms timer, and re-arm GPIO0 interrupt
 */
static void btn_fsm_tick(void)
{
    bool level_low = (gpio_get_level(BOARD_BOOT_BTN_GPIO) == 0);

    if (level_low) {
        s_btn_idle_ticks = 0;
        if (!s_btn_pressed) {
            s_btn_pressed = true;
            if (ui_manager_is_sleeping()) {
                /* First press wakes the screen without triggering menu/IR action. */
                s_btn_wake_swallow = true;
                s_btn_wait_double = false;
                s_btn_double_ticks = 0;
                ui_manager_notify_activity();
                return;
            }
            s_btn_wake_swallow = false;
            s_btn_long_handled = false;
            s_btn_hold_ticks = 1;
            s_btn_repeat_ticks = 0;
            ui_manager_notify_activity();
        } else if (!s_btn_wake_swallow) {
            if (s_btn_hold_ticks < 255) {
                s_btn_hold_ticks++;
            }
            if (!s_btn_long_handled && s_btn_hold_ticks >= BTN_LONG_PRESS_TICKS) {
                s_btn_long_handled = true;
                s_btn_wait_double = false;
                s_btn_double_ticks = 0;
                btn_apply_focus_action();
            } else if (s_btn_long_handled && s_btn_focus == AC_FOCUS_TEMP) {
                s_btn_repeat_ticks++;
                if (s_btn_repeat_ticks >= BTN_LONG_REPEAT_TICKS) {
                    s_btn_repeat_ticks = 0;
                    btn_apply_focus_action();
                }
            }
        }
        return;
    }

    /* Button released */
    if (s_btn_pressed) {
        if (!s_btn_wake_swallow && !s_btn_long_handled && s_btn_hold_ticks >= 1) {
            if (s_btn_wait_double) {
                s_btn_wait_double = false;
                s_btn_double_ticks = 0;
                btn_step_focus(-1);
            } else {
                s_btn_wait_double = true;
                s_btn_double_ticks = 0;
            }
        }
        s_btn_pressed = false;
        s_btn_wake_swallow = false;
        s_btn_hold_ticks = 0;
        s_btn_long_handled = false;
        s_btn_repeat_ticks = 0;
    } else if (s_btn_wait_double) {
        s_btn_double_ticks++;
        if (s_btn_double_ticks >= BTN_DOUBLE_CLICK_TICKS) {
            s_btn_wait_double = false;
            s_btn_double_ticks = 0;
            btn_step_focus(1);
        }
    } else if (s_btn_focus != AC_FOCUS_NONE) {
        s_btn_idle_ticks++;
        if (s_btn_idle_ticks >= BTN_FOCUS_TIMEOUT_TICKS) {
            s_btn_focus = AC_FOCUS_NONE;
            s_btn_idle_ticks = 0;
            state_manager_set_focus(AC_FOCUS_NONE);
        }
    }

    /* Return to 0 Hz idle polling once button is released and menu highlight is gone. */
    if (!s_btn_pressed && !s_btn_wait_double && s_btn_focus == AC_FOCUS_NONE) {
        if (s_btn_timer_active) {
            (void)esp_timer_stop(s_btn_timer);
            s_btn_timer_active = false;
        }
        gpio_intr_enable(BOARD_BOOT_BTN_GPIO);
    }
}

static void handle_btn_wake(void)
{
    device_hw_update_usb_pm_lock();

    if (!s_btn_timer_active && s_btn_timer != NULL) {
        if (esp_timer_start_periodic(s_btn_timer, (uint64_t)BTN_POLL_PERIOD_MS * 1000ULL) == ESP_OK) {
            s_btn_timer_active = true;
        }
    }

    /* Handle an ultra-short tap that released before ac_ctrl_task ran. */
    if (gpio_get_level(BOARD_BOOT_BTN_GPIO) != 0 && !s_btn_pressed && ui_manager_is_sleeping()) {
        ui_manager_notify_activity();
    }

    btn_fsm_tick();
}

static void handle_ac_command(const ac_command_t *cmd)
{
    ui_manager_notify_activity();

    system_state_snapshot_t snap;
    state_manager_get_snapshot(&snap);

    ac_state_t merged;
    char err_msg[STATE_ERROR_MSG_MAX] = {0};
    int64_t now_epoch = (int64_t)time(NULL);

    ac_ack_status_t val_status = ac_cmd_validate_and_merge(
        cmd, &snap.target_state, s_adapter, &s_dedup,
        snap.time_synced, now_epoch, &merged, err_msg, sizeof(err_msg));

    if (val_status != AC_ACK_OK) {
        ESP_LOGW(TAG, "Command '%s' rejected (%s: %s)",
                 cmd->command_id, ac_ack_status_to_str(val_status), err_msg);
        if (val_status != AC_ACK_DUPLICATE) {
            state_manager_set_command_status(AC_CMD_STATE_FAILED, cmd->command_id, err_msg);
        }
        if (cmd->source == AC_CMD_SOURCE_MQTT) {
            mqtt_service_publish_ack(cmd->command_id, val_status, err_msg);
        }
        return;
    }

    state_manager_set_command_status(AC_CMD_STATE_SENDING, cmd->command_id, "");

    size_t pulse_count = 0;
    esp_err_t err = s_adapter->encode(&merged, s_tx_pulse_buf, AC_IR_MAX_PULSES, &pulse_count);
    if (err != ESP_OK) {
        snprintf(err_msg, sizeof(err_msg), "encode_failed_%s", esp_err_to_name(err));
        ESP_LOGE(TAG, "Protocol '%s' encode failed: %s", s_adapter->name, esp_err_to_name(err));
        state_manager_set_command_status(AC_CMD_STATE_FAILED, cmd->command_id, err_msg);
        if (cmd->source == AC_CMD_SOURCE_MQTT) {
            mqtt_service_publish_ack(cmd->command_id, AC_ACK_ERROR, err_msg);
        }
        return;
    }

    device_hw_blink_ir_tx();
    err = ir_tx_send_pulses(s_tx_pulse_buf, pulse_count,
                            s_adapter->carrier_hz, s_adapter->duty_cycle);
    if (err != ESP_OK) {
        snprintf(err_msg, sizeof(err_msg), "ir_tx_failed_%s", esp_err_to_name(err));
        ESP_LOGE(TAG, "IR transmit failed: %s", esp_err_to_name(err));
        state_manager_set_command_status(AC_CMD_STATE_FAILED, cmd->command_id, err_msg);
        if (cmd->source == AC_CMD_SOURCE_MQTT) {
            mqtt_service_publish_ack(cmd->command_id, AC_ACK_ERROR, err_msg);
        }
        return;
    }

    ac_cmd_dedup_record(&s_dedup, cmd->command_id);
    state_manager_set_target(&merged);
    state_manager_set_command_status(AC_CMD_STATE_SENT, cmd->command_id, "");

    ac_persisted_config_t persisted;
    memset(&persisted, 0, sizeof(persisted));
    persisted.target_state = merged;
    snprintf(persisted.protocol_name, sizeof(persisted.protocol_name), "%s", s_adapter->name);
    esp_err_t save_err = config_store_save_ac(&persisted);
    if (save_err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to persist AC state to NVS: %s", esp_err_to_name(save_err));
    }

    ESP_LOGI(TAG, "Applied cmd '%s' -> power=%s mode=%s temp=%uC fan=%s swing_v=%s",
             cmd->command_id,
             merged.power ? "ON" : "OFF",
             ac_mode_to_str(merged.mode),
             (unsigned)merged.temperature_c,
             ac_fan_to_str(merged.fan_speed),
             ac_swing_v_to_str(merged.swing_v));

    if (cmd->source == AC_CMD_SOURCE_MQTT) {
        mqtt_service_publish_ack(cmd->command_id, AC_ACK_OK, "");
    }

    state_manager_get_snapshot(&snap);
    mqtt_service_publish_state(&snap);
}

static void handle_set_protocol(const char *protocol_name)
{
    const ac_protocol_adapter_t *next = ac_protocol_find(protocol_name);
    if (next == NULL) {
        ESP_LOGW(TAG, "Unknown protocol '%s'", protocol_name);
        return;
    }

    s_adapter = next;
    state_manager_set_protocol(s_adapter->name);

    system_state_snapshot_t snap;
    state_manager_get_snapshot(&snap);

    ac_persisted_config_t persisted;
    memset(&persisted, 0, sizeof(persisted));
    persisted.target_state = snap.target_state;
    snprintf(persisted.protocol_name, sizeof(persisted.protocol_name), "%s", s_adapter->name);
    config_store_save_ac(&persisted);

    mqtt_service_publish_state(&snap);
    ESP_LOGI(TAG, "Active AC protocol switched to '%s'", s_adapter->name);
}

static void handle_send_raw_slot(uint8_t slot)
{
    size_t count = 0;
    esp_err_t err = config_store_load_ir_slot(slot, s_tx_pulse_buf, AC_IR_MAX_PULSES, &count);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Failed to load IR raw slot %u: %s",
                 (unsigned)slot, esp_err_to_name(err));
        return;
    }

    ui_manager_notify_activity();
    device_hw_blink_ir_tx();
    err = ir_tx_send_pulses(s_tx_pulse_buf, count, 38000U, 0.33f);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Replayed IR raw slot %u (%u pulses)", (unsigned)slot, (unsigned)count);
    } else {
        ESP_LOGE(TAG, "Failed to replay IR raw slot %u: %s",
                 (unsigned)slot, esp_err_to_name(err));
    }
}

static void ac_ctrl_task(void *arg)
{
    (void)arg;
    esp_task_wdt_add(NULL);

    ac_work_item_t item;
    while (true) {
        if (xQueueReceive(s_work_queue, &item, pdMS_TO_TICKS(AC_CTRL_WDT_POLL_MS)) == pdTRUE) {
            switch (item.type) {
                case WORK_TYPE_AC_CMD:
                    handle_ac_command(&item.data.cmd);
                    break;
                case WORK_TYPE_SET_PROTOCOL:
                    handle_set_protocol(item.data.protocol_name);
                    break;
                case WORK_TYPE_SEND_RAW_SLOT:
                    handle_send_raw_slot(item.data.raw_slot);
                    break;
                case WORK_TYPE_BTN_WAKE:
                    handle_btn_wake();
                    break;
                case WORK_TYPE_BTN_TICK:
                    if (s_btn_timer_active) {
                        btn_fsm_tick();
                    }
                    break;
                default:
                    break;
            }
        }
        if (s_btn_wake_missed) {
            s_btn_wake_missed = false;
            handle_btn_wake();
        }
        esp_task_wdt_reset();
    }
}

esp_err_t ac_manager_init(const char *initial_protocol)
{
    if (s_ctrl_task != NULL) {
        return ESP_OK;
    }

    s_adapter = ac_protocol_find(initial_protocol);
    if (s_adapter == NULL) {
        s_adapter = ac_protocol_get_default();
    }
    ac_cmd_dedup_init(&s_dedup);

    s_work_queue = xQueueCreate(AC_CMD_QUEUE_DEPTH, sizeof(ac_work_item_t));
    if (s_work_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }

    esp_timer_create_args_t btn_timer_args = {
        .callback = boot_btn_timer_cb,
        .name = "boot_btn_fsm",
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&btn_timer_args, &s_btn_timer),
                        TAG, "BOOT button timer create failed");

    BaseType_t ok = xTaskCreate(ac_ctrl_task, "ac_ctrl_task",
                                AC_CTRL_TASK_STACK, NULL,
                                AC_CTRL_TASK_PRIO, &s_ctrl_task);
    if (ok != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    gpio_config_t btn_cfg = {
        .pin_bit_mask = (1ULL << BOARD_BOOT_BTN_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&btn_cfg), TAG, "BOOT button GPIO config failed");

    esp_err_t isr_err = gpio_install_isr_service(0);
    if (isr_err != ESP_OK && isr_err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "gpio_install_isr_service failed: %s", esp_err_to_name(isr_err));
        return isr_err;
    }
    ESP_RETURN_ON_ERROR(gpio_isr_handler_add(BOARD_BOOT_BTN_GPIO, boot_btn_isr_handler, NULL),
                        TAG, "BOOT button ISR add failed");
    ESP_RETURN_ON_ERROR(gpio_set_intr_type(BOARD_BOOT_BTN_GPIO, GPIO_INTR_LOW_LEVEL),
                        TAG, "BOOT button intr type failed");

    esp_err_t wake_err = gpio_wakeup_enable(BOARD_BOOT_BTN_GPIO, GPIO_INTR_LOW_LEVEL);
    if (wake_err == ESP_OK) {
        wake_err = esp_sleep_enable_gpio_wakeup();
    }
    if (wake_err != ESP_OK) {
        ESP_LOGW(TAG, "BOOT button Light-sleep wakeup unavailable: %s", esp_err_to_name(wake_err));
    }

    ESP_LOGI(TAG, "AC manager initialized (protocol=%s, GPIO%d interrupt wakeup)",
             s_adapter->name, (int)BOARD_BOOT_BTN_GPIO);
    return ESP_OK;
}

esp_err_t ac_manager_submit_command(const ac_command_t *cmd)
{
    if (s_work_queue == NULL || cmd == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    ac_work_item_t item;
    memset(&item, 0, sizeof(item));
    item.type = WORK_TYPE_AC_CMD;
    item.data.cmd = *cmd;
    return (xQueueSend(s_work_queue, &item, pdMS_TO_TICKS(50)) == pdTRUE)
           ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t ac_manager_set_protocol(const char *protocol_name)
{
    if (s_work_queue == NULL || protocol_name == NULL || ac_protocol_find(protocol_name) == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    ac_work_item_t item;
    memset(&item, 0, sizeof(item));
    item.type = WORK_TYPE_SET_PROTOCOL;
    snprintf(item.data.protocol_name, sizeof(item.data.protocol_name), "%s", protocol_name);
    return (xQueueSend(s_work_queue, &item, pdMS_TO_TICKS(50)) == pdTRUE)
           ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t ac_manager_send_raw_slot(uint8_t slot)
{
    if (s_work_queue == NULL || slot >= CONFIG_IR_RAW_SLOT_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    ac_work_item_t item;
    memset(&item, 0, sizeof(item));
    item.type = WORK_TYPE_SEND_RAW_SLOT;
    item.data.raw_slot = slot;
    return (xQueueSend(s_work_queue, &item, pdMS_TO_TICKS(50)) == pdTRUE)
           ? ESP_OK : ESP_ERR_TIMEOUT;
}
