"""Unit tests for host_app.src.ir_analyzer."""

from __future__ import annotations

import json
from pathlib import Path
import sys
import unittest

HOST_APP_DIR = Path(__file__).resolve().parents[1]
if str(HOST_APP_DIR) not in sys.path:
    sys.path.insert(0, str(HOST_APP_DIR))

from src.ir_analyzer import (  # noqa: E402
    CaptureRecord,
    GREE_BIT_MARK_US,
    GREE_ONE_SPACE_US,
    GREE_ZERO_SPACE_US,
    IrPulse,
    analyze_waveform,
    diff_captures,
    encode_gree_demo_pulses,
    encode_nec_demo_pulses,
    export_capture_c_array,
    export_capture_json,
    gree_calc_checksum,
    try_decode_gree,
)


def _make_generic_frame(hdr_mark: int, hdr_space: int, data_bytes: list[int]) -> list[IrPulse]:
    """Build a synthetic pulse-distance frame with custom header timing."""
    pulses = [IrPulse(hdr_mark, hdr_space)]
    for val in data_bytes:
        for bit in range(8):
            one = bool((val >> bit) & 1)
            pulses.append(IrPulse(560, 1650 if one else 560))
    pulses.append(IrPulse(560, 0))
    return pulses


class TestIrAnalyzer(unittest.TestCase):
    """Verify Gree decoding, generic fingerprinting, diffing, and exporters."""

    def test_gree_reference_vector_yaw1f(self) -> None:
        pulses = encode_gree_demo_pulses(
            power=True,
            mode="cool",
            temperature_c=25,
            fan_speed="auto",
            swing_v="off",
            swing_h=False,
            light=True,
            model_a=True,
            jitter_us=0,
        )
        self.assertEqual(len(pulses), 70)

        analysis = analyze_waveform(pulses)
        self.assertIsNotNone(analysis.gree)
        assert analysis.gree is not None

        self.assertEqual(
            analysis.gree.raw_bytes,
            [0x09, 0x09, 0x60, 0x50, 0x00, 0x20, 0x00, 0xE0],
        )
        self.assertTrue(analysis.gree.checksum_ok)
        self.assertEqual(analysis.gree.checksum_calc, 0x0E)
        self.assertEqual(analysis.gree.checksum_stored, 0x0E)
        self.assertEqual(analysis.gree.protocol_id, "gree_yaw1f")
        self.assertEqual(analysis.recommended_protocol, "gree_yaw1f")
        self.assertTrue(analysis.gree.power)
        self.assertEqual(analysis.gree.mode, "cool")
        self.assertEqual(analysis.gree.temperature_c, 25)
        self.assertEqual(analysis.gree.fan_speed, "auto")
        self.assertEqual(analysis.gree.swing_v, "off")
        self.assertFalse(analysis.gree.swing_h)
        self.assertTrue(analysis.gree.light)
        self.assertEqual(len(analysis.annotations), 70)
        self.assertEqual(analysis.annotations[0].kind, "header")
        self.assertEqual(analysis.annotations[36].kind, "gap")
        self.assertEqual(analysis.annotations[69].kind, "stop")

    def test_gree_ybofb_variant_with_receiver_jitter(self) -> None:
        pulses = encode_gree_demo_pulses(
            power=True,
            mode="heat",
            temperature_c=28,
            fan_speed="high",
            swing_v="auto",
            swing_h=True,
            light=False,
            model_a=False,
            jitter_us=100,
            seed=7,
        )
        analysis = analyze_waveform(pulses)
        self.assertIsNotNone(analysis.gree)
        assert analysis.gree is not None

        self.assertTrue(analysis.gree.checksum_ok)
        self.assertFalse(analysis.gree.model_a)
        self.assertEqual(analysis.gree.protocol_id, "gree_ybofb")
        self.assertEqual(analysis.protocol_family, "Gree (YBOFB)")
        self.assertEqual(analysis.gree.mode, "heat")
        self.assertEqual(analysis.gree.temperature_c, 28)
        self.assertEqual(analysis.gree.fan_speed, "high")
        self.assertEqual(analysis.gree.swing_v, "auto")
        self.assertTrue(analysis.gree.swing_h)
        self.assertFalse(analysis.gree.light)

    def test_gree_checksum_mismatch_still_decoded_with_flag(self) -> None:
        pulses = encode_gree_demo_pulses(
            power=True, mode="cool", temperature_c=25, model_a=True, jitter_us=0
        )
        # Flip bit 0 of Byte 1 (pulse index 9) from 1 -> 0 without recalculating Byte 7
        corrupted = list(pulses)
        corrupted[9] = IrPulse(GREE_BIT_MARK_US, GREE_ZERO_SPACE_US)

        analysis = analyze_waveform(corrupted)
        self.assertIsNotNone(analysis.gree)
        assert analysis.gree is not None
        self.assertFalse(analysis.gree.checksum_ok)
        self.assertEqual(analysis.protocol_family, "Gree (Checksum Error)")
        self.assertEqual(analysis.gree.temperature_c, 24)
        self.assertNotEqual(analysis.gree.checksum_calc, analysis.gree.checksum_stored)

    def test_gree_corrupted_footer_falls_back_to_generic(self) -> None:
        pulses = list(encode_gree_demo_pulses(jitter_us=0))
        # Footer is at pulse indices 33, 34, 35 (expected 0, 1, 0); flip index 34 to 0
        pulses[34] = IrPulse(GREE_BIT_MARK_US, GREE_ZERO_SPACE_US)
        dec, ann = try_decode_gree(pulses)
        self.assertIsNone(dec)
        self.assertEqual(ann, [])

        analysis = analyze_waveform(pulses)
        self.assertIsNone(analysis.gree)
        self.assertEqual(analysis.protocol_family, "NEC-like / Custom 9ms")

    def test_nec_32bit_fingerprinting(self) -> None:
        pulses = encode_nec_demo_pulses(address=0x04, command=0x08, jitter_us=20)
        analysis = analyze_waveform(pulses)
        self.assertIsNone(analysis.gree)
        self.assertEqual(analysis.protocol_family, "NEC 32-bit")
        self.assertIsNone(analysis.recommended_protocol)
        self.assertEqual(len(analysis.generic_bits), 32)
        self.assertEqual(analysis.generic_bytes_lsb, [0x04, 0xFB, 0x08, 0xF7])

    def test_non_gree_brand_header_fingerprints(self) -> None:
        midea = analyze_waveform(_make_generic_frame(4400, 4400, [0xB2, 0x4D, 0xBF, 0x40, 0xD0, 0x2F]))
        self.assertIn("Midea", midea.protocol_family)
        self.assertEqual(midea.generic_bytes_lsb, [0xB2, 0x4D, 0xBF, 0x40, 0xD0, 0x2F])

        daikin = analyze_waveform(_make_generic_frame(3400, 1700, [0x11, 0xDA, 0x27, 0x00]))
        self.assertIn("Daikin", daikin.protocol_family)

        haier = analyze_waveform(_make_generic_frame(3000, 3000, [0xA6, 0x59, 0x00, 0xFF]))
        self.assertIn("Haier", haier.protocol_family)

        unknown = analyze_waveform([IrPulse(400, 400), IrPulse(400, 400), IrPulse(400, 0)])
        self.assertEqual(unknown.protocol_family, "Unknown Raw Waveform")

    def test_diff_captures_gree_temperature_step(self) -> None:
        p_25 = encode_gree_demo_pulses(True, "cool", 25, "auto", model_a=True, jitter_us=0)
        p_26 = encode_gree_demo_pulses(True, "cool", 26, "auto", model_a=True, jitter_us=0)
        rec_a = CaptureRecord(1, "12:00:00", "25C", p_25, analyze_waveform(p_25))
        rec_b = CaptureRecord(2, "12:00:01", "26C", p_26, analyze_waveform(p_26))

        diff = diff_captures(rec_a, rec_b)
        self.assertEqual(diff.byte_source, "gree")
        self.assertEqual(diff.field_diffs, [("Temperature", "25 C", "26 C")])
        # Byte 1: 0x09 -> 0x0A (XOR 0x03); Byte 7: 0xE0 -> 0xF0 (XOR 0x10)
        self.assertEqual(
            diff.differing_bytes,
            [(1, 0x09, 0x0A, 0x03), (7, 0xE0, 0xF0, 0x10)],
        )
        # Pulse indices: Byte 1 bits 0 & 1 -> 9, 10; Byte 7 bit 4 -> 37 + 3*8 + 4 = 65
        self.assertEqual(diff.differing_pulse_indices, [9, 10, 65])

    def test_diff_captures_generic_length_mismatch(self) -> None:
        p_a = encode_nec_demo_pulses(0x01, 0x02, jitter_us=0)
        p_b = encode_nec_demo_pulses(0x01, 0x03, jitter_us=0) + [IrPulse(560, 0)]
        rec_a = CaptureRecord(1, "12:00:00", "A", p_a, analyze_waveform(p_a))
        rec_b = CaptureRecord(2, "12:00:01", "B", p_b, analyze_waveform(p_b))

        diff = diff_captures(rec_a, rec_b)
        self.assertEqual(diff.byte_source, "generic")
        self.assertEqual(diff.pulse_count_a, 34)
        self.assertEqual(diff.pulse_count_b, 35)
        self.assertIn(34, diff.differing_pulse_indices)
        # Command byte (index 2) and inverted command byte (index 3) differ
        diff_byte_indices = [item[0] for item in diff.differing_bytes]
        self.assertEqual(diff_byte_indices, [2, 3])

    def test_export_json_and_c_array(self) -> None:
        pulses = encode_gree_demo_pulses(True, "cool", 25, jitter_us=0)
        rec = CaptureRecord(
            capture_id=5,
            timestamp="18:30:00",
            label="#5 Gree",
            pulses=pulses,
            analysis=analyze_waveform(pulses),
            firmware_note="Decoded GREE OK",
        )

        json_str = export_capture_json(rec)
        parsed = json.loads(json_str)
        self.assertEqual(parsed["capture_id"], 5)
        self.assertEqual(parsed["pulse_count"], 70)
        self.assertEqual(len(parsed["pulses"]), 70)
        self.assertEqual(parsed["gree_decoded"]["temperature_c"], 25)

        c_src = export_capture_c_array(rec, var_name="123-test frame!")
        self.assertIn("static const ir_pulse_t ir_123_test_frame_[70] = {", c_src)
        self.assertIn("{  9000U,  4500U }", c_src)
        self.assertIn("{   620U,     0U }", c_src)

    def test_gree_checksum_helper_and_empty_input(self) -> None:
        self.assertEqual(gree_calc_checksum([0x09, 0x09, 0x60, 0x50, 0x00, 0x20, 0x00, 0x00]), 0x0E)
        empty = analyze_waveform([])
        self.assertEqual(empty.pulse_count, 0)
        self.assertEqual(empty.total_duration_us, 0)
        self.assertIsNone(empty.gree)
        self.assertEqual(GREE_ONE_SPACE_US, 1600)


if __name__ == "__main__":
    unittest.main()
