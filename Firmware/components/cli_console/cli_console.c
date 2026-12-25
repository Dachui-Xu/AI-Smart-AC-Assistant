/**
 * @file cli_console.c
 * @brief Interactive esp_console REPL commands for credential provisioning, IR learning, and diagnostics.
 *
 * Extension point:
 *   To add a new diagnostic command (e.g., Phase 2 IMU calibration), write a
 *   `static int cmd_<name>(int argc, char **argv)` handler and append an entry
 *   to cmds[] inside register_commands().
 */

#include "cli_console.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_check.h"
#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#include "ac_command.h"
#include "ac_manager.h"
#include "ac_protocol.h"
#include "config_store.h"
#include "ir_driver.h"
#include "mqtt_service.h"
#include "state_manager.h"
#include "ui_manager.h"
#include "wifi_manager.h"

static const char *TAG = "cli_console";

static esp_console_repl_t *s_repl = NULL;

/*
 * Callback invoked by ir_rx_task when a remote button press finishes capturing.
 * Prints raw (mark, space) timings and attempts standard 8-byte Gree decoding.
 */
static void on_ir_rx_captured(const ir_pulse_t *pulses, size_t count, void *ctx)
{
    (void)ctx;
    printf("\n[IR RX] Captured %u pulse pairs:\n", (unsigned)count);
    for (size_t i = 0; i < count; i++) {
        printf(" (%u,%u)", (unsigned)pulses[i].mark_us, (unsigned)pulses[i].space_us);
        if ((i + 1U) % 8U == 0U || (i + 1U) == count) {
            printf("\n");
        }
    }

    uint8_t raw[AC_GREE_STATE_BYTES] = {0};
    esp_err_t err = ac_gree_decode_pulses_to_bytes(pulses, count, raw);
    if (err == ESP_OK) {
        ac_state_t decoded;
        bool model_a = false;
        if (ac_gree_decode_bytes(raw, &decoded, &model_a) == ESP_OK) {
            printf("[IR RX] Decoded GREE (%s): "
                   "%02X %02X %02X %02X %02X %02X %02X %02X (checksum OK)\n",
                   model_a ? "YAW1F/ModelA=1" : "YBOFB/ModelA=0",
                   raw[0], raw[1], raw[2], raw[3], raw[4], raw[5], raw[6], raw[7]);
            printf("        power=%s mode=%s temp=%uC fan=%s swing_v=%s swing_h=%s light=%s\n",
                   decoded.power ? "ON" : "OFF",
                   ac_mode_to_str(decoded.mode),
                   (unsigned)decoded.temperature_c,
                   ac_fan_to_str(decoded.fan_speed),
                   ac_swing_v_to_str(decoded.swing_v),
                   decoded.swing_h ? "ON" : "OFF",
                   decoded.light ? "ON" : "OFF");
        }
    } else {
        printf("[IR RX] Not a standard 8-byte Gree frame (%s); use 'ir_raw save <0..3>' to store\n",
               esp_err_to_name(err));
    }
}

static int cmd_wifi(int argc, char **argv)
{
    if (argc < 2) {
        printf("Usage:\n  wifi set <ssid> [password]\n  wifi clear\n");
        return 1;
    }

    if (strcmp(argv[1], "set") == 0) {
        if (argc < 3 || argv[2][0] == '\0') {
            printf("Error: SSID is required\n");
            return 1;
        }
        wifi_credentials_t creds;
        memset(&creds, 0, sizeof(creds));
        snprintf(creds.ssid, sizeof(creds.ssid), "%s", argv[2]);
        if (argc >= 4) {
            snprintf(creds.password, sizeof(creds.password), "%s", argv[3]);
        }
        esp_err_t err = wifi_manager_apply_credentials(&creds);
        printf("wifi set: %s\n", esp_err_to_name(err));
        return (err == ESP_OK) ? 0 : 1;
    }

    if (strcmp(argv[1], "clear") == 0) {
        esp_err_t err = wifi_manager_clear_credentials();
        printf("wifi clear: %s\n", esp_err_to_name(err));
        return (err == ESP_OK) ? 0 : 1;
    }

    printf("Unknown subcommand '%s'\n", argv[1]);
    return 1;
}

static int cmd_mqtt(int argc, char **argv)
{
    if (argc < 2) {
        printf("Usage:\n  mqtt set <uri> [username] [password] [topic_prefix]\n  mqtt clear\n");
        return 1;
    }

    if (strcmp(argv[1], "set") == 0) {
        if (argc < 3 || argv[2][0] == '\0') {
            printf("Error: broker URI is required (e.g. mqtt://192.168.1.10:1883)\n");
            return 1;
        }
        mqtt_config_data_t cfg;
        memset(&cfg, 0, sizeof(cfg));
        snprintf(cfg.broker_uri, sizeof(cfg.broker_uri), "%s", argv[2]);
        if (argc >= 4 && strcmp(argv[3], "-") != 0) {
            snprintf(cfg.username, sizeof(cfg.username), "%s", argv[3]);
        }
        if (argc >= 5 && strcmp(argv[4], "-") != 0) {
            snprintf(cfg.password, sizeof(cfg.password), "%s", argv[4]);
        }
        if (argc >= 6 && argv[5][0] != '\0') {
            snprintf(cfg.topic_prefix, sizeof(cfg.topic_prefix), "%s", argv[5]);
        }

        esp_err_t err = config_store_save_mqtt(&cfg);
        if (err == ESP_OK) {
            err = mqtt_service_reload_config();
        }
        printf("mqtt set: %s\n", esp_err_to_name(err));
        return (err == ESP_OK) ? 0 : 1;
    }

    if (strcmp(argv[1], "clear") == 0) {
        esp_err_t err = config_store_clear_mqtt();
        if (err == ESP_OK) {
            err = mqtt_service_reload_config();
        }
        printf("mqtt clear: %s\n", esp_err_to_name(err));
        return (err == ESP_OK) ? 0 : 1;
    }

    printf("Unknown subcommand '%s'\n", argv[1]);
    return 1;
}

static int cmd_ac(int argc, char **argv)
{
    if (argc < 2) {
        printf("Usage:\n"
               "  ac set <on|off> [mode] [temp] [fan] [swing_v]\n"
               "  ac protocol <gree_yaw1f|gree_ybofb>\n");
        return 1;
    }

    if (strcmp(argv[1], "protocol") == 0) {
        if (argc < 3) {
            printf("Available protocols: gree_yaw1f, gree_ybofb\n");
            return 1;
        }
        esp_err_t err = ac_manager_set_protocol(argv[2]);
        printf("ac protocol '%s': %s\n", argv[2], esp_err_to_name(err));
        return (err == ESP_OK) ? 0 : 1;
    }

    if (strcmp(argv[1], "set") == 0) {
        if (argc < 3) {
            printf("Usage: ac set <on|off> [mode] [temp] [fan] [swing_v]\n");
            return 1;
        }

        ac_command_t cmd;
        memset(&cmd, 0, sizeof(cmd));
        cmd.source = AC_CMD_SOURCE_CLI;
        snprintf(cmd.command_id, sizeof(cmd.command_id), "cli_%lld",
                 (long long)(esp_timer_get_time() / 1000LL));

        if (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "1") == 0) {
            cmd.patch.power = true;
            cmd.field_mask |= AC_FIELD_POWER;
        } else if (strcmp(argv[2], "off") == 0 || strcmp(argv[2], "0") == 0) {
            cmd.patch.power = false;
            cmd.field_mask |= AC_FIELD_POWER;
        } else {
            printf("Invalid power '%s' (expected on|off)\n", argv[2]);
            return 1;
        }

        if (argc >= 4) {
            if (!ac_mode_from_str(argv[3], &cmd.patch.mode)) {
                printf("Invalid mode '%s' (auto|cool|dry|fan|heat)\n", argv[3]);
                return 1;
            }
            cmd.field_mask |= AC_FIELD_MODE;
        }

        if (argc >= 5) {
            char *end = NULL;
            long temp = strtol(argv[4], &end, 10);
            if (end == argv[4] || *end != '\0' || temp < 0 || temp > 100) {
                printf("Invalid temperature '%s'\n", argv[4]);
                return 1;
            }
            cmd.patch.temperature_c = (uint8_t)temp;
            cmd.field_mask |= AC_FIELD_TEMP;
        }

        if (argc >= 6) {
            if (!ac_fan_from_str(argv[5], &cmd.patch.fan_speed)) {
                printf("Invalid fan '%s' (auto|low|medium|high)\n", argv[5]);
                return 1;
            }
            cmd.field_mask |= AC_FIELD_FAN;
        }

        if (argc >= 7) {
            if (!ac_swing_v_from_str(argv[6], &cmd.patch.swing_v)) {
                printf("Invalid swing_v '%s' (off|auto|up|mid_up|middle|mid_down|down)\n", argv[6]);
                return 1;
            }
            cmd.field_mask |= AC_FIELD_SWING_V;
        }

        esp_err_t err = ac_manager_submit_command(&cmd);
        printf("ac set submitted (%s): %s\n", cmd.command_id, esp_err_to_name(err));
        return (err == ESP_OK) ? 0 : 1;
    }

    printf("Unknown subcommand '%s'\n", argv[1]);
    return 1;
}

static int cmd_ir_rx(int argc, char **argv)
{
    if (argc < 2) {
        printf("Usage: ir_rx <start|stop>\n  currently: %s\n",
               ir_rx_is_running() ? "running" : "stopped");
        return 1;
    }

    if (strcmp(argv[1], "start") == 0) {
        esp_err_t err = ir_rx_start(on_ir_rx_captured, NULL);
        printf("ir_rx start: %s\n", esp_err_to_name(err));
        return (err == ESP_OK) ? 0 : 1;
    }
    if (strcmp(argv[1], "stop") == 0) {
        esp_err_t err = ir_rx_stop();
        printf("ir_rx stop: %s\n", esp_err_to_name(err));
        return (err == ESP_OK) ? 0 : 1;
    }

    printf("Unknown subcommand '%s'\n", argv[1]);
    return 1;
}

static int cmd_ir_raw(int argc, char **argv)
{
    if (argc < 3) {
        printf("Usage:\n  ir_raw save <0..%d>\n  ir_raw send <0..%d>\n",
               CONFIG_IR_RAW_SLOT_COUNT - 1, CONFIG_IR_RAW_SLOT_COUNT - 1);
        return 1;
    }

    char *end = NULL;
    long slot = strtol(argv[2], &end, 10);
    if (end == argv[2] || *end != '\0' || slot < 0 || slot >= CONFIG_IR_RAW_SLOT_COUNT) {
        printf("Invalid slot '%s' (expected 0..%d)\n", argv[2], CONFIG_IR_RAW_SLOT_COUNT - 1);
        return 1;
    }

    if (strcmp(argv[1], "save") == 0) {
        static ir_pulse_t buf[AC_IR_MAX_PULSES];
        size_t count = 0;
        if (!ir_rx_get_last_capture(buf, AC_IR_MAX_PULSES, &count)) {
            printf("No captured IR frame available; run 'ir_rx start' first\n");
            return 1;
        }
        esp_err_t err = config_store_save_ir_slot((uint8_t)slot, buf, count);
        printf("ir_raw save slot %ld (%u pulses): %s\n",
               slot, (unsigned)count, esp_err_to_name(err));
        return (err == ESP_OK) ? 0 : 1;
    }

    if (strcmp(argv[1], "send") == 0) {
        esp_err_t err = ac_manager_send_raw_slot((uint8_t)slot);
        printf("ir_raw send slot %ld: %s\n", slot, esp_err_to_name(err));
        return (err == ESP_OK) ? 0 : 1;
    }

    printf("Unknown subcommand '%s'\n", argv[1]);
    return 1;
}

static int cmd_lcd(int argc, char **argv)
{
    if (argc < 3 || strcmp(argv[1], "brightness") != 0) {
        printf("Usage: lcd brightness <0..100>\n");
        return 1;
    }
    char *end = NULL;
    long pct = strtol(argv[2], &end, 10);
    if (end == argv[2] || *end != '\0' || pct < 0 || pct > 100) {
        printf("Invalid brightness '%s' (0..100)\n", argv[2]);
        return 1;
    }
    esp_err_t err = ui_manager_set_brightness((uint8_t)pct);
    printf("lcd brightness %ld%%: %s\n", pct, esp_err_to_name(err));
    return (err == ESP_OK) ? 0 : 1;
}

static int cmd_status(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    system_state_snapshot_t snap;
    state_manager_get_snapshot(&snap);

    int64_t uptime_s = esp_timer_get_time() / 1000000LL;
    int64_t epoch_s = (int64_t)time(NULL);

    printf("--- AI Smart AC Assistant Status ---\n");
    printf("Reset reason : %s | Uptime: %lld s\n", snap.reset_reason, (long long)uptime_s);
    printf("Heap (int)   : free=%u B, min=%u B | PSRAM free=%u B\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)esp_get_minimum_free_heap_size(),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    printf("Wi-Fi        : cfg=%s conn=%s ip=%s rssi=%d dBm\n",
           snap.wifi_configured ? "yes" : "no",
           snap.wifi_connected ? "yes" : "no",
           snap.ip_addr[0] ? snap.ip_addr : "-",
           (int)wifi_manager_get_rssi());
    printf("MQTT         : cfg=%s conn=%s\n",
           snap.mqtt_configured ? "yes" : "no",
           snap.mqtt_connected ? "yes" : "no");
    printf("Time (SNTP)  : synced=%s epoch=%lld\n",
           snap.time_synced ? "yes" : "no", (long long)epoch_s);
    printf("AC Protocol  : %s\n", snap.protocol_name);
    printf("Target State : power=%s mode=%s temp=%uC fan=%s swing_v=%s swing_h=%s\n",
           snap.target_state.power ? "ON" : "OFF",
           ac_mode_to_str(snap.target_state.mode),
           (unsigned)snap.target_state.temperature_c,
           ac_fan_to_str(snap.target_state.fan_speed),
           ac_swing_v_to_str(snap.target_state.swing_v),
           snap.target_state.swing_h ? "ON" : "OFF");
    printf("Command      : state=%s last_id=%s err=%s\n",
           state_command_state_to_str(snap.command_state),
           snap.last_command_id[0] ? snap.last_command_id : "-",
           snap.last_error[0] ? snap.last_error : "-");
    printf("Observed     : %s (confidence=%.2f)\n",
           state_observed_state_to_str(snap.observed_state),
           (double)snap.confidence);
    return 0;
}

static int cmd_reboot(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    printf("Rebooting...\n");
    vTaskDelay(pdMS_TO_TICKS(100));
    esp_restart();
    return 0;
}

static esp_err_t register_commands(void)
{
    const esp_console_cmd_t cmds[] = {
        {
            .command = "wifi",
            .help = "Configure Wi-Fi credentials (wifi set <ssid> [pass] | wifi clear)",
            .func = cmd_wifi,
        },
        {
            .command = "mqtt",
            .help = "Configure MQTT broker (mqtt set <uri> [user] [pass] [prefix] | mqtt clear)",
            .func = cmd_mqtt,
        },
        {
            .command = "ac",
            .help = "Control AC or select protocol (ac set <on|off> [mode] [temp] [fan] [swing_v] | ac protocol <name>)",
            .func = cmd_ac,
        },
        {
            .command = "ir_rx",
            .help = "Capture and decode IR signals (ir_rx start|stop)",
            .func = cmd_ir_rx,
        },
        {
            .command = "ir_raw",
            .help = "Save/replay raw learned IR frames (ir_raw save|send <0..3>)",
            .func = cmd_ir_raw,
        },
        {
            .command = "lcd",
            .help = "Adjust LCD settings (lcd brightness <0..100>)",
            .func = cmd_lcd,
        },
        {
            .command = "status",
            .help = "Show network, memory, and AC controller status",
            .func = cmd_status,
        },
        {
            .command = "reboot",
            .help = "Restart the ESP32-S3 controller",
            .func = cmd_reboot,
        },
    };

    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        ESP_RETURN_ON_ERROR(esp_console_cmd_register(&cmds[i]),
                            TAG, "register cmd '%s' failed", cmds[i].command);
    }
    return ESP_OK;
}

esp_err_t cli_console_start(void)
{
    if (s_repl != NULL) {
        return ESP_OK;
    }

    esp_console_repl_config_t repl_cfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_cfg.prompt = "ac> ";
    repl_cfg.max_cmdline_length = 256;
    repl_cfg.task_stack_size = 4096;
    repl_cfg.task_priority = 3;

#if defined(CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG)
    esp_console_dev_usb_serial_jtag_config_t usb_cfg =
        ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_console_new_repl_usb_serial_jtag(&usb_cfg, &repl_cfg, &s_repl),
                        TAG, "esp_console_new_repl_usb_serial_jtag failed");
#else
    esp_console_dev_uart_config_t uart_cfg = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_console_new_repl_uart(&uart_cfg, &repl_cfg, &s_repl),
                        TAG, "esp_console_new_repl_uart failed");
#endif

    ESP_RETURN_ON_ERROR(register_commands(), TAG, "register_commands failed");
    ESP_RETURN_ON_ERROR(esp_console_start_repl(s_repl), TAG, "esp_console_start_repl failed");

    ESP_LOGI(TAG, "USB console REPL started (type 'help' for commands)");
    return ESP_OK;
}
