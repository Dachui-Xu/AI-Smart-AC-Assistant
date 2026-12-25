# AI Smart AC Assistant — MQTT Protocol Specification

This document is the authoritative MQTT interface specification derived directly from the ESP32-S3 firmware implementation:

- Transport & lifecycle: `Firmware/components/mqtt_service/mqtt_service.c`
- JSON codec: `Firmware/components/mqtt_service/mqtt_codec.c`
- Command validation & deduplication: `Firmware/components/ac_manager/ac_cmd_validator.c`
- Execution & side effects: `Firmware/components/ac_manager/ac_manager.c`
- Enum canonical strings & aliases: `Firmware/components/ac_protocol/ac_protocol.c`
- State strings: `Firmware/components/state_manager/state_manager.c`
- Provisioning CLI: `Firmware/components/cli_console/cli_console.c`

---

## 1. Connection & Provisioning

| Parameter | Value / Rule |
| :--- | :--- |
| **Provisioning (USB CLI)** | `mqtt set <uri> [username] [password] [topic_prefix]`<br>`mqtt clear` |
| **Omit auth while setting prefix** | Pass `-` for unused `username` / `password`, e.g.:<br>`mqtt set mqtt://192.168.1.10:1883 - - bedroom/ac` |
| **Supported URI schemes** | Standard `espressif/mqtt` URIs (e.g., `mqtt://host:1883`, `mqtts://host:8883`) |
| **Client ID** | Auto-generated from Wi-Fi STA MAC: `ac-ctrl-<mac3><mac4><mac5>` (lowercase hex, e.g., `ac-ctrl-a1b2c3`) |
| **Keepalive** | `60 s` |
| **Reconnect / Network Timeout** | `5000 ms` reconnect delay, `10000 ms` network timeout |
| **Default Topic Prefix** | `home/ac` (`CONFIG_AC_MQTT_TOPIC_PREFIX`) |
| **Field Buffer Limits** | URI ≤ 127 B, Username ≤ 63 B, Password ≤ 63 B, Prefix ≤ 31 B, Full Topic ≤ 63 B |
| **Max Incoming Command Size** | `1024` bytes (`MQTT_CMD_MAX_PAYLOAD`, chunked delivery supported) |

---

## 2. Topic Summary

All topics share `<prefix>` (default `home/ac`):

| Topic | Direction (Device) | QoS | Retain | Payload Format | Purpose |
| :--- | :--- | :---: | :---: | :--- | :--- |
| `<prefix>/cmd` | **Subscribe** | 1 | No | JSON Object | Partial-patch AC control command |
| `<prefix>/state` | **Publish** | 1 | **Yes** | JSON Object | Authoritative controller target/command/observed state |
| `<prefix>/ack` | **Publish** | 1 | No | JSON Object | Per-command execution receipt and error code |
| `<prefix>/availability` | **Publish** | 1 | **Yes** | Plain Text | `"online"` on connect; LWT `"offline"` on disconnect |
| `<prefix>/telemetry` | **Publish** | 0 | No | JSON Object | Periodic RSSI, heap, and uptime heartbeat (default 60 s) |

> **Important:** Do **not** publish retained messages to `<prefix>/cmd`; otherwise the controller will replay the command on every reconnect unless deduplicated or expired.

---

## 3. Command Topic (`<prefix>/cmd`)

Incoming payloads use **partial-patch semantics**: include only the fields you want to change; all omitted fields preserve the controller's current `target_state`. At least **one** control field must be present.

### 3.1 Envelope Metadata Fields (Optional)

| JSON Key | Type | Constraints | Behavior |
| :--- | :--- | :--- | :--- |
| `command_id` | `string` | Max 39 chars (truncated if longer) | Echoed in `<prefix>/ack` and `last_command_id`. Deduplicated against the last **4** successfully executed IDs (`AC_CMD_DEDUP_SLOTS = 4`). |
| `expires_at` | `number` | Non-negative Unix epoch seconds (`>= 0`) | `0` or omitted disables expiration checks. If `> 0`, firmware requires SNTP sync (`now >= 1700000000`) and rejects commands where `now > expires_at`. |

### 3.2 Control Fields (At Least One Required)

JSON keys are **case-sensitive**. String enum values are parsed **case-insensitively**.

| JSON Key | JSON Type | Canonical Values | Accepted Aliases | Notes |
| :--- | :--- | :--- | :--- | :--- |
| `power` | `boolean` | `true`, `false` | — | `true` = ON, `false` = OFF |
| `mode` | `string` | `"auto"`, `"cool"`, `"dry"`, `"fan"`, `"heat"` | — | In Gree IR protocol, `"dry"` forces fan speed to `low` in the encoded frame |
| `temperature` | `integer` | `16`..`30` (Gree adapters) | — | Must be a whole integer (`0..100` in JSON parser; validated against active protocol adapter `min_temp_c..max_temp_c`) |
| `fan_speed` | `string` | `"auto"`, `"low"`, `"medium"`, `"high"` | `"min"` / `"1"` → `low`<br>`"med"` / `"mid"` / `"2"` → `medium`<br>`"max"` / `"3"` → `high` | — |
| `swing_v` | `string` or `boolean` | `"off"`, `"auto"`, `"up"`, `"mid_up"`, `"middle"`, `"mid_down"`, `"down"` | `true` / `"on"` / `"swing"` → `auto`<br>`false` / `"stop"` → `off`<br>`"highest"` → `up`<br>`"upper_middle"` → `mid_up`<br>`"mid"` → `middle`<br>`"lower_middle"` → `mid_down`<br>`"lowest"` → `down` | Vertical louver sweep / fixed angle |
| `swing_h` | `boolean` | `true`, `false` | — | Horizontal louver auto-swing |
| `turbo` | `boolean` | `true`, `false` | — | Fast cool/heat turbo boost |
| `sleep` | `boolean` | `true`, `false` | — | Night sleep curve |
| `light` | `boolean` | `true`, `false` | — | Indoor unit LED display on/off |
| `econo` | `boolean` | `true`, `false` | — | Energy-saving mode (Gree Byte 7 bit 2) |

### 3.3 Side Effects on Valid Command Execution

When a valid command executes on `<prefix>/cmd`:
1. Wakes the onboard LCD backlight (`ui_manager_notify_activity()`).
2. Blinks the onboard WS2812B LED blue (`device_hw_blink_ir_tx()`) and transmits the encoded 38 kHz IR frame via GPIO4.
3. Records `command_id` in the 4-slot deduplication ring buffer and persists updated `target_state` to NVS.
4. Publishes `<prefix>/ack` (`status: "ok"`) followed by updated retained `<prefix>/state`.

### 3.4 Command Examples

Full power-on cooling preset with idempotency and expiration:

```json
{
  "command_id": "cmd-20261225-001",
  "expires_at": 1798189200,
  "power": true,
  "mode": "cool",
  "temperature": 25,
  "fan_speed": "auto",
  "swing_v": "auto",
  "swing_h": false,
  "light": true
}
```

Partial update (change temperature only, keeping current power/mode/fan/swing):

```json
{
  "command_id": "cmd-20261225-002",
  "temperature": 26
}
```

Enable sleep mode and turn off indoor unit LED display:

```json
{
  "command_id": "cmd-20261225-003",
  "sleep": true,
  "light": false
}
```

Power off:

```json
{
  "command_id": "cmd-20261225-004",
  "power": false
}
```

---

## 4. Command Acknowledgement Topic (`<prefix>/ack`)

Published once for every message received on `<prefix>/cmd` (QoS 1, non-retained).

### 4.1 Schema

```json
{
  "command_id": "cmd-20261225-001",
  "status": "ok",
  "error": "",
  "timestamp": 1798188600
}
```

| Field | Type | Values |
| :--- | :--- | :--- |
| `command_id` | `string` | Echoed from command (`""` if omitted or if JSON failed to parse) |
| `status` | `string` | `"ok"`, `"invalid"`, `"expired"`, `"duplicate"`, `"error"` |
| `error` | `string` | `""` when `status == "ok"`, otherwise a machine-readable error code below |
| `timestamp` | `number` | Device Unix epoch seconds (`0` / low value if SNTP not yet synced) |

### 4.2 Complete Error Code Reference

| `status` | `error` | Trigger Condition |
| :--- | :--- | :--- |
| `"ok"` | `""` | Command validated, IR frame transmitted, state saved |
| `"invalid"` | `"payload_too_large"` | Incoming `<prefix>/cmd` payload > `1024` bytes |
| `"invalid"` | `"empty_payload"` | Zero-length payload |
| `"invalid"` | `"invalid_json"` | Malformed JSON or root value is not a JSON object |
| `"invalid"` | `"invalid_command_id"` | `command_id` is not a string |
| `"invalid"` | `"invalid_expires_at"` | `expires_at` is not a number or `< 0` |
| `"invalid"` | `"invalid_power"` | `power` is not a boolean |
| `"invalid"` | `"invalid_mode"` | `mode` is not a recognized mode string |
| `"invalid"` | `"invalid_temperature"` | `temperature` is not a number |
| `"invalid"` | `"temperature_out_of_range"` | `temperature` is `< 0`, `> 100`, or non-integer (e.g., `25.5`) |
| `"invalid"` | `"temp_out_of_range_<min>_<max>"` | Temperature outside active protocol range (e.g., `temp_out_of_range_16_30`) |
| `"invalid"` | `"invalid_fan_speed"` | `fan_speed` is not a recognized fan string/alias |
| `"invalid"` | `"invalid_swing_v"` | `swing_v` is neither a boolean nor a recognized swing string/alias |
| `"invalid"` | `"invalid_swing_h"` | `swing_h` is not a boolean |
| `"invalid"` | `"invalid_turbo"` | `turbo` is not a boolean |
| `"invalid"` | `"invalid_sleep"` | `sleep` is not a boolean |
| `"invalid"` | `"invalid_light"` | `light` is not a boolean |
| `"invalid"` | `"invalid_econo"` | `econo` is not a boolean |
| `"invalid"` | `"no_control_fields"` | JSON object contained no recognized control keys |
| `"duplicate"` | `"duplicate_command_id"` | `command_id` already exists in the 4-entry dedup cache |
| `"expired"` | `"clock_not_synced"` | `expires_at > 0` sent before SNTP synced valid wall-clock time |
| `"expired"` | `"command_expired"` | `now_epoch > expires_at` |
| `"error"` | `"controller_unready"` | Command arrived before `ac_manager` callback registered |
| `"error"` | `"queue_full"` | `ac_manager` work queue (depth 8) full after 50 ms wait |
| `"error"` | `"encode_failed_<ESP_ERR>"` | Active IR protocol adapter returned encoding error |
| `"error"` | `"ir_tx_failed_<ESP_ERR>"` | RMT IR transmitter failed to send pulse train |
| `"error"` | `"internal_null_arg"` | Internal defensive null check |

---

## 5. Controller State Topic (`<prefix>/state`)

Published with **QoS 1, Retained** on MQTT connect, after every executed control command (from MQTT, USB CLI, or BOOT button), and after a runtime protocol switch.

### 5.1 Schema & Example

```json
{
  "target_state": {
    "power": true,
    "mode": "cool",
    "temperature": 25,
    "fan_speed": "auto",
    "swing_v": "auto",
    "swing_h": false,
    "turbo": false,
    "sleep": false,
    "light": true
  },
  "command_state": "sent",
  "observed_state": "unknown",
  "confidence": 0,
  "protocol": "gree_yaw1f",
  "last_command_id": "cmd-20261225-001",
  "reset_reason": "poweron",
  "uptime_s": 142,
  "timestamp": 1798188600
}
```

### 5.2 Field Definitions

| Field | Type | Possible Values |
| :--- | :--- | :--- |
| `target_state.*` | `object` | Last applied logical AC state (`power`, `mode`, `temperature`, `fan_speed`, `swing_v`, `swing_h`, `turbo`, `sleep`, `light`) |
| `command_state` | `string` | `"idle"`, `"sending"`, `"sent"`, `"failed"` |
| `observed_state` | `string` | `"unknown"` (Phase 1 default), `"off"`, `"running"` (Phase 2 IMU feedback) |
| `confidence` | `number` | `0.0` .. `1.0` observation confidence score |
| `protocol` | `string` | Active IR adapter name: `"gree_yaw1f"` or `"gree_ybofb"` |
| `last_command_id` | `string` | Latest processed command ID (MQTT `command_id`, `cli_<ms>`, or `btn_<ms>`) |
| `reset_reason` | `string` | `"poweron"`, `"software"`, `"panic"`, `"int_wdt"`, `"task_wdt"`, `"wdt"`, `"deepsleep"`, `"brownout"`, `"usb"`, `"unknown"` |
| `uptime_s` | `number` | Seconds since ESP32-S3 boot |
| `timestamp` | `number` | Current Unix epoch seconds |

---

## 6. Availability Topic (`<prefix>/availability`)

- **On MQTT connect**: Device publishes `"online"` (`QoS 1`, `Retain = true`).
- **On unexpected disconnect**: Broker automatically publishes the configured Last Will and Testament (LWT) `"offline"` (`QoS 1`, `Retain = true`).

---

## 7. Telemetry Heartbeat Topic (`<prefix>/telemetry`)

Published periodically every `CONFIG_AC_TELEMETRY_INTERVAL_SEC` seconds (default `60 s`, set to `0` in `menuconfig` to disable) with **QoS 0, non-retained**.

```json
{
  "wifi_rssi": -54,
  "free_heap": 215040,
  "min_free_heap": 198656,
  "uptime_s": 360,
  "timestamp": 1798188818
}
```

---

## 8. Quick CLI Testing (`mosquitto_sub` / `mosquitto_pub`)

Subscribe to all device topics:

```bash
mosquitto_sub -h 192.168.1.10 -p 1883 -u <user> -P <pass> -v -t "home/ac/#"
```

Turn on cooling to 25 °C:

```bash
mosquitto_pub -h 192.168.1.10 -p 1883 -u <user> -P <pass> \
  -t "home/ac/cmd" \
  -m '{"command_id":"test-001","power":true,"mode":"cool","temperature":25,"fan_speed":"auto"}'
```

Adjust temperature only to 27 °C:

```bash
mosquitto_pub -h 192.168.1.10 -p 1883 -u <user> -P <pass> \
  -t "home/ac/cmd" \
  -m '{"command_id":"test-002","temperature":27}'
```

Turn off AC:

```bash
mosquitto_pub -h 192.168.1.10 -p 1883 -u <user> -P <pass> \
  -t "home/ac/cmd" \
  -m '{"command_id":"test-003","power":false}'
```

---

## 9. Current Limitations & Roadmap Extension Points

The following items reflect exact current firmware behavior so downstream developers know what is already supported versus what requires a small firmware extension:

1. **`econo` in `<prefix>/state`**: `econo` is parsed on `<prefix>/cmd` (`mqtt_codec_parse_command`), but `mqtt_codec_format_state_json()` does not yet include `"econo"` in `target_state`.
2. **Battery metrics in MQTT**: Li-ion voltage (`battery_mv`, `battery_low`) is sampled and shown on the LCD/LED via `state_manager`, but is not yet serialized into `<prefix>/state` or `<prefix>/telemetry`.
3. **Protocol switch & raw IR slot replay over MQTT**: `ac protocol <name>` and `ir_raw send <0..3>` are currently local USB CLI / BOOT-button actions only. To expose them over MQTT in future development, extend `mqtt_codec_parse_command()` and `ac_manager.c` (e.g., a `raw_slot` or `protocol` command field or a dedicated `<prefix>/raw/cmd` topic).
4. **Home Assistant MQTT Discovery**: Not yet auto-published; can be added on `MQTT_EVENT_CONNECTED` using `homeassistant/climate/<client_id>/config` mapped onto the existing `<prefix>/cmd`, `<prefix>/state`, and `<prefix>/availability` topics.
