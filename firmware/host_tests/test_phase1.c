#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "ac_command.h"
#include "ac_manager.h"
#include "ac_protocol.h"
#include "ac_state.h"

static int s_tests_run = 0;

#define RUN_TEST(fn) do { \
    printf("[RUN ] %s\n", #fn); \
    fn(); \
    s_tests_run++; \
    printf("[PASS] %s\n", #fn); \
} while (0)

static void test_gree_known_reference_vector(void)
{
    /*
     * Verified IRremoteESP8266 reference capture:
     * {0x41, 0x03, 0x20, 0x50, 0x11, 0x20, 0x00, 0x10}
     * Mode=COOL(1), Power=0, Fan=AUTO(0), SwingAuto=1, Sleep=0
     * Temp=19C (3 + 16), Light=1, ModelA=0 (YBOFB), SwingV=AUTO(1), SwingH=AUTO(1)
     */
    const uint8_t ref[AC_GREE_STATE_BYTES] = {
        0x41, 0x03, 0x20, 0x50, 0x11, 0x20, 0x00, 0x10
    };

    assert(ac_gree_calc_checksum(ref) == 0x01U);
    assert(ac_gree_valid_checksum(ref));

    ac_state_t decoded;
    bool model_a = true;
    assert(ac_gree_decode_bytes(ref, &decoded, &model_a) == ESP_OK);
    assert(decoded.power == false);
    assert(decoded.mode == AC_MODE_COOL);
    assert(decoded.temperature_c == 19U);
    assert(decoded.fan_speed == AC_FAN_AUTO);
    assert(decoded.swing_v == AC_SWING_AUTO);
    assert(decoded.swing_h == true);
    assert(decoded.light == true);
    assert(model_a == false);

    uint8_t reencoded[AC_GREE_STATE_BYTES] = {0};
    assert(ac_gree_encode_bytes(&decoded, false, reencoded) == ESP_OK);
    assert(memcmp(ref, reencoded, AC_GREE_STATE_BYTES) == 0);
}

static void test_gree_pulse_roundtrip_with_jitter(void)
{
    const ac_protocol_adapter_t *yaw1f = ac_protocol_find("gree_yaw1f");
    const ac_protocol_adapter_t *ybofb = ac_protocol_find("gree_ybofb");
    assert(yaw1f != NULL && ybofb != NULL);
    assert(yaw1f->carrier_hz == 38000U);

    const ac_mode_t modes[] = {
        AC_MODE_AUTO, AC_MODE_COOL, AC_MODE_DRY, AC_MODE_FAN, AC_MODE_HEAT
    };
    const ac_fan_speed_t fans[] = {
        AC_FAN_AUTO, AC_FAN_LOW, AC_FAN_MEDIUM, AC_FAN_HIGH
    };
    const ac_swing_v_t swings[] = {
        AC_SWING_OFF, AC_SWING_AUTO, AC_SWING_UP, AC_SWING_MID_UP,
        AC_SWING_MIDDLE, AC_SWING_MID_DOWN, AC_SWING_DOWN
    };

    ir_pulse_t pulses[AC_IR_MAX_PULSES];
    size_t count = 0;

    for (size_t mi = 0; mi < sizeof(modes) / sizeof(modes[0]); mi++) {
        for (uint8_t temp = 16U; temp <= 30U; temp += 2U) {
            for (size_t fi = 0; fi < sizeof(fans) / sizeof(fans[0]); fi++) {
                ac_state_t in;
                ac_state_init_default(&in);
                in.power = (temp % 4U) == 0U;
                in.mode = modes[mi];
                in.temperature_c = temp;
                in.fan_speed = fans[fi];
                in.swing_v = swings[(mi + fi) % (sizeof(swings) / sizeof(swings[0]))];
                in.swing_h = (fi == 2U);
                in.turbo = (mi == 1U && fi == 3U);
                in.sleep = (mi == 4U && fi == 1U);
                in.light = (mi != 0U);
                in.econo = (temp == 26U);

                const ac_protocol_adapter_t *adapter = ((mi + fi) % 2U == 0U) ? yaw1f : ybofb;
                assert(adapter->encode(&in, pulses, AC_IR_MAX_PULSES, &count) == ESP_OK);
                assert(count == AC_GREE_FRAME_PULSES);
                assert(ac_protocol_raw_validate(pulses, count) == ESP_OK);

                /* Inject realistic +/- 12% hardware IR receiver pulse distortion. */
                for (size_t k = 0; k < count; k++) {
                    int32_t sign = (k % 2U == 0U) ? 1 : -1;
                    pulses[k].mark_us = (uint16_t)((int32_t)pulses[k].mark_us +
                                                   sign * ((int32_t)pulses[k].mark_us * 12 / 100));
                    if (pulses[k].space_us > 0) {
                        pulses[k].space_us = (uint16_t)((int32_t)pulses[k].space_us -
                                                        sign * ((int32_t)pulses[k].space_us * 12 / 100));
                    }
                }

                ac_state_t out;
                assert(adapter->decode(pulses, count, &out) == ESP_OK);

                /* In DRY mode, Gree hardware forces fan speed to LOW. */
                ac_state_t expected = in;
                if (expected.mode == AC_MODE_DRY) {
                    expected.fan_speed = AC_FAN_LOW;
                }
                assert(ac_state_equals(&expected, &out));
            }
        }
    }
}

static void test_gree_error_handling(void)
{
    const ac_protocol_adapter_t *adapter = ac_protocol_get_default();
    ac_state_t st;
    ac_state_init_default(&st);

    ir_pulse_t pulses[AC_IR_MAX_PULSES];
    size_t count = 0;

    /* Out-of-range temperatures */
    st.temperature_c = 15U;
    assert(adapter->encode(&st, pulses, AC_IR_MAX_PULSES, &count) == ESP_ERR_INVALID_ARG);
    st.temperature_c = 31U;
    assert(adapter->encode(&st, pulses, AC_IR_MAX_PULSES, &count) == ESP_ERR_INVALID_ARG);

    /* Buffer too small */
    st.temperature_c = 26U;
    assert(adapter->encode(&st, pulses, AC_GREE_FRAME_PULSES - 1U, &count) == ESP_ERR_INVALID_SIZE);

    /* Valid encode, then corrupt checksum bit in byte 7 */
    uint8_t raw[AC_GREE_STATE_BYTES];
    assert(ac_gree_encode_bytes(&st, true, raw) == ESP_OK);
    raw[7] ^= 0x10U;
    assert(!ac_gree_valid_checksum(raw));
    assert(ac_gree_decode_bytes(raw, &st, NULL) == ESP_ERR_INVALID_CRC);

    assert(ac_gree_encode_pulses_from_bytes(raw, pulses, AC_IR_MAX_PULSES, &count) == ESP_OK);
    uint8_t decoded_raw[AC_GREE_STATE_BYTES];
    assert(ac_gree_decode_pulses_to_bytes(pulses, count, decoded_raw) == ESP_ERR_INVALID_CRC);

    /* Corrupt header mark */
    pulses[0].mark_us = 3000U;
    assert(ac_gree_decode_pulses_to_bytes(pulses, count, decoded_raw) == ESP_ERR_INVALID_RESPONSE);
}

static void test_command_validator_and_dedup(void)
{
    const ac_protocol_adapter_t *adapter = ac_protocol_get_default();
    ac_state_t cur;
    ac_state_init_default(&cur);
    cur.power = true;
    cur.mode = AC_MODE_COOL;
    cur.temperature_c = 26U;
    cur.fan_speed = AC_FAN_AUTO;

    ac_cmd_dedup_cache_t dedup;
    ac_cmd_dedup_init(&dedup);

    ac_state_t merged;
    char err[64];

    /* 1. Partial patch: update temperature only, keep existing mode/power/fan */
    ac_command_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    snprintf(cmd.command_id, sizeof(cmd.command_id), "cmd_001");
    cmd.expires_at = 1798182000LL;
    cmd.field_mask = AC_FIELD_TEMP;
    cmd.patch.temperature_c = 24U;

    assert(ac_cmd_validate_and_merge(&cmd, &cur, adapter, &dedup,
                                     true, 1798181900LL, &merged, err, sizeof(err)) == AC_ACK_OK);
    assert(merged.power == true);
    assert(merged.mode == AC_MODE_COOL);
    assert(merged.temperature_c == 24U);
    assert(merged.fan_speed == AC_FAN_AUTO);

    /* Record and verify duplicate rejection */
    ac_cmd_dedup_record(&dedup, cmd.command_id);
    assert(ac_cmd_validate_and_merge(&cmd, &cur, adapter, &dedup,
                                     true, 1798181905LL, &merged, err, sizeof(err)) == AC_ACK_DUPLICATE);

    /* 2. Expired command rejected */
    snprintf(cmd.command_id, sizeof(cmd.command_id), "cmd_002");
    assert(ac_cmd_validate_and_merge(&cmd, &cur, adapter, &dedup,
                                     true, 1798182001LL, &merged, err, sizeof(err)) == AC_ACK_EXPIRED);

    /* 3. Time-bounded command rejected when SNTP clock is unsynced */
    assert(ac_cmd_validate_and_merge(&cmd, &cur, adapter, &dedup,
                                     false, 100LL, &merged, err, sizeof(err)) == AC_ACK_EXPIRED);

    /* 4. Real-time command (expires_at == 0) allowed even without SNTP */
    cmd.expires_at = 0;
    assert(ac_cmd_validate_and_merge(&cmd, &cur, adapter, &dedup,
                                     false, 100LL, &merged, err, sizeof(err)) == AC_ACK_OK);

    /* 5. Out-of-range temperature rejected */
    snprintf(cmd.command_id, sizeof(cmd.command_id), "cmd_003");
    cmd.patch.temperature_c = 35U;
    assert(ac_cmd_validate_and_merge(&cmd, &cur, adapter, &dedup,
                                     true, 1798181900LL, &merged, err, sizeof(err)) == AC_ACK_INVALID);

    /* 6. Local button toggle power */
    memset(&cmd, 0, sizeof(cmd));
    cmd.source = AC_CMD_SOURCE_BUTTON;
    cmd.field_mask = AC_FIELD_TOGGLE_PWR;
    assert(ac_cmd_validate_and_merge(&cmd, &cur, adapter, &dedup,
                                     false, 0, &merged, err, sizeof(err)) == AC_ACK_OK);
    assert(merged.power == false);

    /* 7. Dedup ring buffer eviction after AC_CMD_DEDUP_SLOTS entries */
    for (int i = 0; i < AC_CMD_DEDUP_SLOTS; i++) {
        char id[16];
        snprintf(id, sizeof(id), "evict_%d", i);
        ac_cmd_dedup_record(&dedup, id);
    }
    assert(!ac_cmd_dedup_contains(&dedup, "cmd_001"));
    assert(ac_cmd_dedup_contains(&dedup, "evict_3"));
}

static void test_string_parsers(void)
{
    ac_mode_t m;
    assert(ac_mode_from_str("COOL", &m) && m == AC_MODE_COOL);
    assert(ac_mode_from_str("heat", &m) && m == AC_MODE_HEAT);
    assert(!ac_mode_from_str("turbo", &m));

    ac_fan_speed_t f;
    assert(ac_fan_from_str("Auto", &f) && f == AC_FAN_AUTO);
    assert(ac_fan_from_str("med", &f) && f == AC_FAN_MEDIUM);
    assert(!ac_fan_from_str("99", &f));

    ac_swing_v_t sv;
    assert(ac_swing_v_from_str("auto", &sv) && sv == AC_SWING_AUTO);
    assert(ac_swing_v_from_str("mid_down", &sv) && sv == AC_SWING_MID_DOWN);
    assert(!ac_swing_v_from_str("sideways", &sv));
}

int main(void)
{
    RUN_TEST(test_gree_known_reference_vector);
    RUN_TEST(test_gree_pulse_roundtrip_with_jitter);
    RUN_TEST(test_gree_error_handling);
    RUN_TEST(test_command_validator_and_dedup);
    RUN_TEST(test_string_parsers);

    printf("\nAll %d host unit test suites PASSED.\n", s_tests_run);
    return 0;
}
