"""Unit tests for host_app.src.serial_parser."""

from __future__ import annotations

from pathlib import Path
import sys
import unittest

HOST_APP_DIR = Path(__file__).resolve().parents[1]
if str(HOST_APP_DIR) not in sys.path:
    sys.path.insert(0, str(HOST_APP_DIR))

from src.ir_analyzer import encode_gree_demo_pulses  # noqa: E402
from src.serial_parser import SerialStreamParser, strip_ansi  # noqa: E402


def _format_cli_ir_rx_dump(pulses) -> str:
    """Format pulses identically to Firmware/components/cli_console/cli_console.c."""
    lines = [f"[IR RX] Captured {len(pulses)} pulse pairs:"]
    row: list[str] = []
    for idx, p in enumerate(pulses):
        row.append(f" ({p.mark_us},{p.space_us})")
        if (idx + 1) % 8 == 0 or (idx + 1) == len(pulses):
            lines.append("".join(row))
            row = []
    return "\n".join(lines) + "\n"


class TestSerialParser(unittest.TestCase):
    """Verify incremental serial stream parsing for IR captures and status blocks."""

    def test_strip_ansi_removes_colors_and_cr(self) -> None:
        raw = "\x1b[0;32mI (1234) ac_manager: Ready\x1b[0m\r"
        self.assertEqual(strip_ansi(raw), "I (1234) ac_manager: Ready")

    def test_fragmented_gree_capture_and_firmware_note(self) -> None:
        pulses = encode_gree_demo_pulses(True, "cool", 25, "auto", model_a=True, jitter_us=15)
        stream = (
            "ac> \x1b[0;32m[IR RX] Captured 70 pulse pairs:\x1b[0m\r\n"
            + "\n".join(_format_cli_ir_rx_dump(pulses).splitlines()[1:])
            + "\r\n"
            + "[IR RX] Decoded GREE (YAW1F/ModelA=1): 09 09 60 50 00 20 00 E0 (checksum OK)\r\n"
            + "        power=ON mode=cool temp=25C fan=auto swing_v=off swing_h=OFF light=ON\r\n"
        ).encode("utf-8")

        parser = SerialStreamParser()
        all_captures = []
        all_notes = []
        # Feed in small 7-byte fragments to stress line splitting across USB chunks
        for offset in range(0, len(stream), 7):
            ev = parser.feed_bytes(stream[offset : offset + 7])
            all_captures.extend(ev.captures)
            all_notes.extend(ev.firmware_notes)

        self.assertEqual(len(all_captures), 1)
        cap = all_captures[0]
        self.assertEqual(cap.capture_id, 1)
        self.assertEqual(len(cap.pulses), 70)
        self.assertIsNotNone(cap.analysis.gree)
        assert cap.analysis.gree is not None
        self.assertTrue(cap.analysis.gree.checksum_ok)
        self.assertEqual(cap.analysis.gree.temperature_c, 25)

        self.assertEqual(len(all_notes), 1)
        note_cap_id, note_text = all_notes[0]
        self.assertEqual(note_cap_id, 1)
        self.assertIn("Decoded GREE (YAW1F/ModelA=1)", note_text)

    def test_capture_truncated_and_non_gree_note(self) -> None:
        parser = SerialStreamParser()
        text = (
            "[IR RX] Captured 20 pulse pairs:\n"
            " (4400,4400) (560,1650) (560,560) (560,0)\n"
            "[IR RX] Not a standard 8-byte Gree frame (ESP_ERR_INVALID_SIZE); use 'ir_raw save <0..3>' to store\n"
        )
        ev = parser.feed_bytes(text.encode("utf-8"))
        self.assertEqual(len(ev.captures), 1)
        self.assertEqual(len(ev.captures[0].pulses), 4)
        self.assertEqual(len(ev.firmware_notes), 1)
        self.assertIn("Not a standard 8-byte Gree frame", ev.captures[0].firmware_note)

    def test_flush_pending_capture_on_eof(self) -> None:
        parser = SerialStreamParser()
        parser.feed_line("[IR RX] Captured 10 pulse pairs:")
        ev = parser.feed_line(" (9000,4500) (620,540)")
        self.assertEqual(ev.captures, [])

        flushed = parser.flush_pending_capture()
        self.assertIsNotNone(flushed)
        assert flushed is not None
        self.assertEqual(len(flushed.pulses), 2)
        self.assertIsNone(parser.flush_pending_capture())

    def test_parse_status_block_standard(self) -> None:
        status_output = (
            "ac> --- AI Smart AC Assistant Status ---\r\n"
            "Reset reason : POWERON | Uptime: 142 s\r\n"
            "Heap (int)   : free=215040 B, min=198656 B | PSRAM free=8123456 B\r\n"
            "Wi-Fi        : cfg=yes conn=yes ip=192.168.1.88 rssi=-54 dBm\r\n"
            "MQTT         : cfg=yes conn=no\r\n"
            "Time (SNTP)  : synced=yes epoch=1760000123\r\n"
            "AC Protocol  : gree_yaw1f\r\n"
            "Target State : power=ON mode=cool temp=26C fan=medium swing_v=auto swing_h=ON\r\n"
            "Command      : state=EXECUTED last_id=cli_142000 err=-\r\n"
            "Observed     : unknown (confidence=0.25)\r\n"
        )
        parser = SerialStreamParser()
        ev = parser.feed_bytes(status_output.encode("utf-8"))
        self.assertIsNotNone(ev.status)
        assert ev.status is not None

        st = ev.status
        self.assertEqual(st.reset_reason, "POWERON")
        self.assertEqual(st.uptime_s, 142)
        self.assertEqual(st.heap_free_b, 215040)
        self.assertEqual(st.heap_min_b, 198656)
        self.assertEqual(st.psram_free_b, 8123456)
        self.assertTrue(st.wifi_configured)
        self.assertTrue(st.wifi_connected)
        self.assertEqual(st.wifi_ip, "192.168.1.88")
        self.assertEqual(st.wifi_rssi, -54)
        self.assertTrue(st.mqtt_configured)
        self.assertFalse(st.mqtt_connected)
        self.assertTrue(st.time_synced)
        self.assertEqual(st.epoch_s, 1760000123)
        self.assertEqual(st.protocol_name, "gree_yaw1f")
        self.assertTrue(st.power)
        self.assertEqual(st.mode, "cool")
        self.assertEqual(st.temperature_c, 26)
        self.assertEqual(st.fan_speed, "medium")
        self.assertEqual(st.swing_v, "auto")
        self.assertTrue(st.swing_h)
        self.assertEqual(st.cmd_state, "EXECUTED")
        self.assertEqual(st.last_cmd_id, "cli_142000")
        self.assertEqual(st.last_error, "-")
        self.assertEqual(st.observed_state, "unknown")
        self.assertAlmostEqual(st.confidence, 0.25)
        self.assertEqual(st.battery_mv, 0)

    def test_parse_status_block_with_optional_battery(self) -> None:
        status_output = (
            "--- AI Smart AC Assistant Status ---\n"
            "Reset reason : SW | Uptime: 10 s\n"
            "Battery      : 3865 mV\n"
            "Observed     : unknown (confidence=0.00)\n"
        )
        parser = SerialStreamParser()
        ev = parser.feed_bytes(status_output.encode("utf-8"))
        self.assertIsNotNone(ev.status)
        assert ev.status is not None
        self.assertEqual(ev.status.battery_mv, 3865)
        self.assertEqual(ev.status.uptime_s, 10)


if __name__ == "__main__":
    unittest.main()
