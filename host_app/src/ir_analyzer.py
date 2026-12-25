"""
Infrared pulse waveform analyzer, Gree 8-byte codec, generic protocol fingerprinter,
two-frame bit/pulse diff engine, and JSON/C-array exporters.

Mirrors the exact bit layout and timing tolerances of
Firmware/components/ac_protocol/ac_protocol_gree.c so captured remote signals can
be visually inspected, decoded, compared, and exported on Windows/macOS.
"""

from __future__ import annotations

from dataclasses import asdict, dataclass, field
import json
import random
from typing import Dict, List, Optional, Sequence, Tuple

# Gree protocol timing constants (microseconds) matching ac_protocol_gree.c
GREE_MIN_TEMP_C = 16
GREE_MAX_TEMP_C = 30
GREE_FRAME_PULSES = 70
GREE_HDR_MARK_US = 9000
GREE_HDR_SPACE_US = 4500
GREE_BIT_MARK_US = 620
GREE_ZERO_SPACE_US = 540
GREE_ONE_SPACE_US = 1600
GREE_MSG_SPACE_US = 19980
GREE_CHECKSUM_START = 10

GREE_MODES = {0: "auto", 1: "cool", 2: "dry", 3: "fan", 4: "heat"}
GREE_MODES_REV = {v: k for k, v in GREE_MODES.items()}
GREE_FANS = {0: "auto", 1: "low", 2: "medium", 3: "high"}
GREE_FANS_REV = {v: k for k, v in GREE_FANS.items()}
GREE_SWING_V = {
    0: "off",
    1: "auto",
    2: "up",
    3: "mid_up",
    4: "middle",
    5: "mid_down",
    6: "down",
}
GREE_SWING_V_REV = {v: k for k, v in GREE_SWING_V.items()}

GREE_BYTE_DESC = [
    ("Byte 0", "Mode[2:0] | Power[3] | Fan[5:4] | SwingAuto[6] | Sleep[7]"),
    ("Byte 1", "TempOffset[3:0] (Temp - 16 C)"),
    ("Byte 2", "Turbo[4] | Light[5] | ModelA[6] (1=YAW1F, 0=YBOFB) | XFan[7]"),
    ("Byte 3", "Fixed magic 0x50 (0b0101_0000)"),
    ("Byte 4", "SwingV[3:0] | SwingH[6:4]"),
    ("Byte 5", "Fixed magic 0x20 (0b0010_0000)"),
    ("Byte 6", "Reserved 0x00"),
    ("Byte 7", "Econo[2] | Checksum[7:4]"),
]


@dataclass(frozen=True)
class IrPulse:
    """Single demodulated mark/space pulse pair in microseconds."""

    mark_us: int
    space_us: int


@dataclass
class PulseAnnotation:
    """Per-pulse visual metadata used by the oscilloscope widget."""

    index: int
    start_us: int
    mark_us: int
    space_us: int
    kind: str  # "header" | "bit0" | "bit1" | "footer" | "gap" | "stop" | "raw"
    bit_value: Optional[int] = None
    label: str = ""


@dataclass
class GreeDecoded:
    """Decoded fields from a standard 8-byte Gree AC IR frame."""

    raw_bytes: List[int]
    checksum_stored: int
    checksum_calc: int
    checksum_ok: bool
    model_a: bool
    protocol_id: str  # "gree_yaw1f" or "gree_ybofb"
    power: bool
    mode: str
    temperature_c: int
    fan_speed: str
    swing_v: str
    swing_h: bool
    turbo: bool
    sleep: bool
    light: bool
    econo: bool


@dataclass
class WaveformAnalysis:
    """Complete timing, decoding, and protocol fingerprinting result for a capture."""

    pulse_count: int
    total_duration_us: int
    header_mark_us: int
    header_space_us: int
    avg_bit_mark_us: float
    zero_space_us: Optional[float]
    one_space_us: Optional[float]
    gap_indices: List[int] = field(default_factory=list)
    protocol_family: str = "Unknown Raw"
    recommended_protocol: Optional[str] = None
    summary: str = ""
    gree: Optional[GreeDecoded] = None
    generic_bits: str = ""
    generic_bytes_lsb: List[int] = field(default_factory=list)
    annotations: List[PulseAnnotation] = field(default_factory=list)


@dataclass
class CaptureRecord:
    """A single captured IR waveform stored in session history."""

    capture_id: int
    timestamp: str
    label: str
    pulses: List[IrPulse]
    analysis: WaveformAnalysis
    firmware_note: str = ""


@dataclass
class CaptureDiff:
    """Comparison result between two IR captures."""

    pulse_count_a: int
    pulse_count_b: int
    differing_pulse_indices: List[int]
    pulse_deltas: List[Tuple[int, int, int, int, int]]  # (idx, mA, sA, mB, sB)
    byte_source: str  # "gree" | "generic" | "none"
    bytes_a: List[int]
    bytes_b: List[int]
    differing_bytes: List[Tuple[int, int, int, int]]  # (byte_idx, valA, valB, xor_mask)
    field_diffs: List[Tuple[str, str, str]]  # (field_name, valA, valB)


def timing_match(measured: int, expected: int, tol_pct: int) -> bool:
    """Check pulse timing within percentage tolerance with a 150 us floor."""
    delta = max(150, (expected * tol_pct) // 100)
    return (expected - delta) <= measured <= (expected + delta)


def gree_calc_checksum(raw: Sequence[int]) -> int:
    """Compute the 4-bit Gree checksum stored in raw[7] high nibble."""
    total = GREE_CHECKSUM_START
    for i in range(4):
        total += raw[i] & 0x0F
    for i in range(4, 7):
        total += (raw[i] >> 4) & 0x0F
    return total & 0x0F


def _decode_gree_bit(p: IrPulse) -> Optional[int]:
    if not timing_match(p.mark_us, GREE_BIT_MARK_US, 35):
        return None
    if timing_match(p.space_us, GREE_ONE_SPACE_US, 28):
        return 1
    if timing_match(p.space_us, GREE_ZERO_SPACE_US, 35):
        return 0
    return None


def try_decode_gree(pulses: Sequence[IrPulse]) -> Tuple[Optional[GreeDecoded], List[PulseAnnotation]]:
    """Attempt to decode a Gree 8-byte frame (returns result even if checksum mismatches)."""
    if len(pulses) < GREE_FRAME_PULSES - 1:
        return None, []

    if not (
        timing_match(pulses[0].mark_us, GREE_HDR_MARK_US, 25)
        and timing_match(pulses[0].space_us, GREE_HDR_SPACE_US, 25)
    ):
        return None, []

    raw = [0] * 8
    annotations: List[PulseAnnotation] = []
    t_us = 0
    annotations.append(
        PulseAnnotation(0, t_us, pulses[0].mark_us, pulses[0].space_us, "header", None, "HDR")
    )
    t_us += pulses[0].mark_us + pulses[0].space_us
    idx = 1

    # Block 1: Bytes 0..3 (LSB-first)
    for byte_i in range(4):
        val = 0
        for bit in range(8):
            p = pulses[idx]
            b = _decode_gree_bit(p)
            if b is None:
                return None, []
            val |= b << bit
            annotations.append(
                PulseAnnotation(
                    idx,
                    t_us,
                    p.mark_us,
                    p.space_us,
                    "bit1" if b else "bit0",
                    b,
                    f"B{byte_i}.{bit}",
                )
            )
            t_us += p.mark_us + p.space_us
            idx += 1
        raw[byte_i] = val

    # 3-bit block footer 0b010 (LSB-first: 0, 1, 0)
    footer = 0
    for bit in range(3):
        p = pulses[idx]
        b = _decode_gree_bit(p)
        if b is None:
            return None, []
        footer |= b << bit
        annotations.append(
            PulseAnnotation(idx, t_us, p.mark_us, p.space_us, "footer", b, f"F{bit}")
        )
        t_us += p.mark_us + p.space_us
        idx += 1
    if footer != 0x02:
        return None, []

    # Inter-block separator (~19.98 ms)
    p_gap = pulses[idx]
    if not (
        timing_match(p_gap.mark_us, GREE_BIT_MARK_US, 35)
        and timing_match(p_gap.space_us, GREE_MSG_SPACE_US, 25)
    ):
        return None, []
    annotations.append(
        PulseAnnotation(idx, t_us, p_gap.mark_us, p_gap.space_us, "gap", None, "GAP")
    )
    t_us += p_gap.mark_us + p_gap.space_us
    idx += 1

    # Block 2: Bytes 4..7 (LSB-first)
    for byte_i in range(4, 8):
        val = 0
        for bit in range(8):
            p = pulses[idx]
            b = _decode_gree_bit(p)
            if b is None:
                return None, []
            val |= b << bit
            annotations.append(
                PulseAnnotation(
                    idx,
                    t_us,
                    p.mark_us,
                    p.space_us,
                    "bit1" if b else "bit0",
                    b,
                    f"B{byte_i}.{bit}",
                )
            )
            t_us += p.mark_us + p.space_us
            idx += 1
        raw[byte_i] = val

    # Optional final stop pulse + trailing repeat pulses if any
    while idx < len(pulses):
        p = pulses[idx]
        kind = "stop" if idx == GREE_FRAME_PULSES - 1 else "raw"
        lbl = "STOP" if kind == "stop" else f"#{idx}"
        annotations.append(PulseAnnotation(idx, t_us, p.mark_us, p.space_us, kind, None, lbl))
        t_us += p.mark_us + p.space_us
        idx += 1

    chk_calc = gree_calc_checksum(raw)
    chk_stored = (raw[7] >> 4) & 0x0F
    model_a = bool((raw[2] >> 6) & 1)
    mode = GREE_MODES.get(raw[0] & 0x07, "auto")
    power = bool((raw[0] >> 3) & 1)
    fan = GREE_FANS.get((raw[0] >> 4) & 0x03, "auto")
    sleep = bool((raw[0] >> 7) & 1)
    temp_c = GREE_MIN_TEMP_C + (raw[1] & 0x0F)
    turbo = bool((raw[2] >> 4) & 1)
    light = bool((raw[2] >> 5) & 1)
    swing_v = GREE_SWING_V.get(raw[4] & 0x0F, "off")
    swing_h = ((raw[4] >> 4) & 0x07) != 0
    econo = bool((raw[7] >> 2) & 1)
    if swing_v == "off" and not swing_h and bool((raw[0] >> 6) & 1):
        swing_v = "auto"

    decoded = GreeDecoded(
        raw_bytes=raw,
        checksum_stored=chk_stored,
        checksum_calc=chk_calc,
        checksum_ok=(chk_stored == chk_calc),
        model_a=model_a,
        protocol_id="gree_yaw1f" if model_a else "gree_ybofb",
        power=power,
        mode=mode,
        temperature_c=temp_c,
        fan_speed=fan,
        swing_v=swing_v,
        swing_h=swing_h,
        turbo=turbo,
        sleep=sleep,
        light=light,
        econo=econo,
    )
    return decoded, annotations


def _cluster_spaces(spaces: Sequence[int]) -> Tuple[Optional[float], Optional[float], Optional[float]]:
    """Find two dominant bit-space durations (logic 0 and logic 1) via simple 1D 2-means."""
    bit_spaces = [s for s in spaces if 180 <= s <= 3200]
    if len(bit_spaces) < 4:
        return None, None, None

    lo = float(min(bit_spaces))
    hi = float(max(bit_spaces))
    if hi - lo < 250.0:
        # Single-cluster (all bits identical or non-pulse-distance encoding)
        avg = sum(bit_spaces) / len(bit_spaces)
        return avg, None, None

    c0, c1 = lo, hi
    for _ in range(12):
        g0 = [s for s in bit_spaces if abs(s - c0) <= abs(s - c1)]
        g1 = [s for s in bit_spaces if abs(s - c0) > abs(s - c1)]
        if not g0 or not g1:
            break
        c0 = sum(g0) / len(g0)
        c1 = sum(g1) / len(g1)

    if c0 > c1:
        c0, c1 = c1, c0
    if c1 - c0 < 250.0:
        return (c0 + c1) / 2.0, None, None
    return c0, c1, (c0 + c1) / 2.0


def _fingerprint_non_gree(
    pulses: Sequence[IrPulse],
    zero_us: Optional[float],
    one_us: Optional[float],
    bit_count: int,
    gap_indices: Sequence[int],
) -> Tuple[str, str]:
    """Heuristic brand/protocol family fingerprinting for non-Gree captures."""
    if not pulses:
        return "Empty", "No pulses captured."

    hdr = pulses[0]
    if timing_match(hdr.mark_us, 9000, 20) and timing_match(hdr.space_us, 4500, 20):
        if bit_count == 32:
            return "NEC 32-bit", "Standard NEC 9ms/4.5ms header with 32-bit payload."
        return (
            "NEC-like / Custom 9ms",
            f"9ms/4.5ms header with {bit_count} data bits ({len(gap_indices)} inter-block gap).",
        )
    if timing_match(hdr.mark_us, 4400, 20) and timing_match(hdr.space_us, 4400, 20):
        return (
            "Midea / Coolix (4.4ms/4.4ms)",
            f"Matches Midea/Coolix symmetric 4.4ms header ({bit_count} bits); use raw slots or add Midea adapter.",
        )
    if timing_match(hdr.mark_us, 3400, 20) and timing_match(hdr.space_us, 1700, 25):
        return (
            "Daikin / Panasonic (3.4ms/1.7ms)",
            f"Matches Daikin/Panasonic Kaseikyo-style header ({bit_count} bits).",
        )
    if timing_match(hdr.mark_us, 3000, 20) and timing_match(hdr.space_us, 3000, 20):
        return (
            "Haier (3ms/3ms)",
            f"Matches Haier 3ms/3ms header ({bit_count} bits).",
        )
    if zero_us is not None and one_us is not None and bit_count >= 16:
        return (
            f"Pulse-Distance ({bit_count} bits)",
            f"Detected two space clusters (~{zero_us:.0f} us = 0, ~{one_us:.0f} us = 1).",
        )
    return "Unknown Raw Waveform", "Non-standard timing; save to NVS raw slot (0..3) to replay verbatim."


def analyze_waveform(pulses: Sequence[IrPulse]) -> WaveformAnalysis:
    """Analyze timing statistics, decode Gree or extract generic bits, and annotate pulses."""
    if not pulses:
        return WaveformAnalysis(
            pulse_count=0,
            total_duration_us=0,
            header_mark_us=0,
            header_space_us=0,
            avg_bit_mark_us=0.0,
            zero_space_us=None,
            one_space_us=None,
            summary="Empty capture.",
        )

    total_us = sum(p.mark_us + p.space_us for p in pulses)
    hdr = pulses[0]
    gap_indices = [i for i, p in enumerate(pulses) if i > 0 and p.space_us >= 4000]

    # Try exact Gree 8-byte decode first
    gree_dec, gree_ann = try_decode_gree(pulses)
    if gree_dec is not None:
        bit_marks = [p.mark_us for p in pulses[1:33]]
        avg_mark = sum(bit_marks) / len(bit_marks)
        zero_spaces = [a.space_us for a in gree_ann if a.kind == "bit0"]
        one_spaces = [a.space_us for a in gree_ann if a.kind == "bit1"]
        z_avg = (sum(zero_spaces) / len(zero_spaces)) if zero_spaces else float(GREE_ZERO_SPACE_US)
        o_avg = (sum(one_spaces) / len(one_spaces)) if one_spaces else float(GREE_ONE_SPACE_US)

        if gree_dec.checksum_ok:
            family = f"Gree ({'YAW1F' if gree_dec.model_a else 'YBOFB'})"
            rec_proto = gree_dec.protocol_id
            summary = (
                f"Verified Gree {gree_dec.protocol_id}: "
                f"{'ON' if gree_dec.power else 'OFF'}, {gree_dec.mode}, {gree_dec.temperature_c}C, "
                f"fan={gree_dec.fan_speed}, swing_v={gree_dec.swing_v} (checksum 0x{gree_dec.checksum_stored:X} OK)"
            )
        else:
            family = "Gree (Checksum Error)"
            rec_proto = gree_dec.protocol_id
            summary = (
                f"Gree timing matched, but checksum mismatch: "
                f"stored=0x{gree_dec.checksum_stored:X}, calc=0x{gree_dec.checksum_calc:X}"
            )

        bits_lsb = "".join(str(a.bit_value) for a in gree_ann if a.bit_value is not None)
        return WaveformAnalysis(
            pulse_count=len(pulses),
            total_duration_us=total_us,
            header_mark_us=hdr.mark_us,
            header_space_us=hdr.space_us,
            avg_bit_mark_us=avg_mark,
            zero_space_us=z_avg,
            one_space_us=o_avg,
            gap_indices=gap_indices,
            protocol_family=family,
            recommended_protocol=rec_proto,
            summary=summary,
            gree=gree_dec,
            generic_bits=bits_lsb,
            generic_bytes_lsb=list(gree_dec.raw_bytes),
            annotations=gree_ann,
        )

    # Generic pulse-distance analysis for non-Gree remotes
    body_marks = [p.mark_us for p in pulses[1:] if p.mark_us < 2000]
    avg_mark = (sum(body_marks) / len(body_marks)) if body_marks else float(hdr.mark_us)
    z_us, o_us, mid_us = _cluster_spaces([p.space_us for p in pulses[1:]])

    annotations: List[PulseAnnotation] = []
    bits: List[int] = []
    t_us = 0
    for idx, p in enumerate(pulses):
        if idx == 0 and (p.mark_us >= 2000 or p.space_us >= 1500):
            annotations.append(PulseAnnotation(idx, t_us, p.mark_us, p.space_us, "header", None, "HDR"))
        elif p.space_us == 0:
            annotations.append(PulseAnnotation(idx, t_us, p.mark_us, p.space_us, "stop", None, "STOP"))
        elif p.space_us >= 4000:
            annotations.append(PulseAnnotation(idx, t_us, p.mark_us, p.space_us, "gap", None, "GAP"))
        elif mid_us is not None and 180 <= p.space_us <= 3200:
            b = 1 if p.space_us > mid_us else 0
            bit_idx = len(bits)
            bits.append(b)
            annotations.append(
                PulseAnnotation(
                    idx,
                    t_us,
                    p.mark_us,
                    p.space_us,
                    "bit1" if b else "bit0",
                    b,
                    f"b{bit_idx}",
                )
            )
        else:
            annotations.append(PulseAnnotation(idx, t_us, p.mark_us, p.space_us, "raw", None, f"#{idx}"))
        t_us += p.mark_us + p.space_us

    generic_bytes: List[int] = []
    for start in range(0, len(bits) - (len(bits) % 8), 8):
        val = 0
        for b_i in range(8):
            val |= bits[start + b_i] << b_i
        generic_bytes.append(val)

    family, summary = _fingerprint_non_gree(pulses, z_us, o_us, len(bits), gap_indices)
    return WaveformAnalysis(
        pulse_count=len(pulses),
        total_duration_us=total_us,
        header_mark_us=hdr.mark_us,
        header_space_us=hdr.space_us,
        avg_bit_mark_us=avg_mark,
        zero_space_us=z_us,
        one_space_us=o_us,
        gap_indices=gap_indices,
        protocol_family=family,
        recommended_protocol=None,
        summary=summary,
        gree=None,
        generic_bits="".join(str(b) for b in bits),
        generic_bytes_lsb=generic_bytes,
        annotations=annotations,
    )


def diff_captures(cap_a: CaptureRecord, cap_b: CaptureRecord) -> CaptureDiff:
    """Compare two captures pulse-by-pulse, byte-by-byte, and by decoded AC fields."""
    pa, pb = cap_a.pulses, cap_b.pulses
    common = min(len(pa), len(pb))
    diff_pulses: List[int] = []
    pulse_deltas: List[Tuple[int, int, int, int, int]] = []

    for i in range(common):
        # Flag significant duration differences (> 220 us) indicating bit or framing changes
        if abs(pa[i].mark_us - pb[i].mark_us) > 220 or abs(pa[i].space_us - pb[i].space_us) > 220:
            diff_pulses.append(i)
            pulse_deltas.append((i, pa[i].mark_us, pa[i].space_us, pb[i].mark_us, pb[i].space_us))

    for i in range(common, max(len(pa), len(pb))):
        diff_pulses.append(i)
        mA, sA = (pa[i].mark_us, pa[i].space_us) if i < len(pa) else (0, 0)
        mB, sB = (pb[i].mark_us, pb[i].space_us) if i < len(pb) else (0, 0)
        pulse_deltas.append((i, mA, sA, mB, sB))

    byte_source = "none"
    bytes_a: List[int] = []
    bytes_b: List[int] = []
    field_diffs: List[Tuple[str, str, str]] = []

    if cap_a.analysis.gree and cap_b.analysis.gree:
        byte_source = "gree"
        bytes_a = list(cap_a.analysis.gree.raw_bytes)
        bytes_b = list(cap_b.analysis.gree.raw_bytes)
        ga, gb = cap_a.analysis.gree, cap_b.analysis.gree
        check_fields = [
            ("Protocol", ga.protocol_id, gb.protocol_id),
            ("Power", "ON" if ga.power else "OFF", "ON" if gb.power else "OFF"),
            ("Mode", ga.mode, gb.mode),
            ("Temperature", f"{ga.temperature_c} C", f"{gb.temperature_c} C"),
            ("Fan", ga.fan_speed, gb.fan_speed),
            ("Swing V", ga.swing_v, gb.swing_v),
            ("Swing H", "ON" if ga.swing_h else "OFF", "ON" if gb.swing_h else "OFF"),
            ("Turbo", "ON" if ga.turbo else "OFF", "ON" if gb.turbo else "OFF"),
            ("Sleep", "ON" if ga.sleep else "OFF", "ON" if gb.sleep else "OFF"),
            ("Light", "ON" if ga.light else "OFF", "ON" if gb.light else "OFF"),
            ("Econo", "ON" if ga.econo else "OFF", "ON" if gb.econo else "OFF"),
        ]
        field_diffs = [(k, va, vb) for k, va, vb in check_fields if va != vb]
    elif cap_a.analysis.generic_bytes_lsb and cap_b.analysis.generic_bytes_lsb:
        byte_source = "generic"
        bytes_a = list(cap_a.analysis.generic_bytes_lsb)
        bytes_b = list(cap_b.analysis.generic_bytes_lsb)

    diff_bytes: List[Tuple[int, int, int, int]] = []
    for i in range(max(len(bytes_a), len(bytes_b))):
        va = bytes_a[i] if i < len(bytes_a) else 0
        vb = bytes_b[i] if i < len(bytes_b) else 0
        if va != vb:
            diff_bytes.append((i, va, vb, va ^ vb))

    return CaptureDiff(
        pulse_count_a=len(pa),
        pulse_count_b=len(pb),
        differing_pulse_indices=diff_pulses,
        pulse_deltas=pulse_deltas,
        byte_source=byte_source,
        bytes_a=bytes_a,
        bytes_b=bytes_b,
        differing_bytes=diff_bytes,
        field_diffs=field_diffs,
    )


def export_capture_json(record: CaptureRecord) -> str:
    """Serialize a capture and its analysis into formatted JSON."""
    payload: Dict[str, object] = {
        "capture_id": record.capture_id,
        "timestamp": record.timestamp,
        "label": record.label,
        "protocol_family": record.analysis.protocol_family,
        "recommended_protocol": record.analysis.recommended_protocol,
        "summary": record.analysis.summary,
        "pulse_count": record.analysis.pulse_count,
        "total_duration_us": record.analysis.total_duration_us,
        "firmware_note": record.firmware_note,
        "pulses": [{"mark_us": p.mark_us, "space_us": p.space_us} for p in record.pulses],
    }
    if record.analysis.gree is not None:
        payload["gree_decoded"] = asdict(record.analysis.gree)
    elif record.analysis.generic_bytes_lsb:
        payload["generic_bytes_hex"] = [f"0x{b:02X}" for b in record.analysis.generic_bytes_lsb]
    return json.dumps(payload, indent=2, ensure_ascii=False)


def export_capture_c_array(record: CaptureRecord, var_name: str = "g_captured_ir_frame") -> str:
    """Export captured pulses as a C99 ir_pulse_t array ready for ac_protocol.h."""
    safe_name = "".join(ch if (ch.isalnum() or ch == "_") else "_" for ch in var_name)
    if not safe_name or safe_name[0].isdigit():
        safe_name = "ir_" + safe_name

    lines = [
        f"/* Capture #{record.capture_id} ({record.timestamp}) - {record.analysis.protocol_family} */",
        f"/* {record.analysis.summary} */",
        f"static const ir_pulse_t {safe_name}[{len(record.pulses)}] = {{",
    ]
    for i in range(0, len(record.pulses), 4):
        chunk = record.pulses[i : i + 4]
        items = ", ".join(f"{{ {p.mark_us:5d}U, {p.space_us:5d}U }}" for p in chunk)
        lines.append(f"    {items},")
    lines.append("};")
    return "\n".join(lines) + "\n"


def encode_gree_demo_pulses(
    power: bool = True,
    mode: str = "cool",
    temperature_c: int = 25,
    fan_speed: str = "auto",
    swing_v: str = "off",
    swing_h: bool = False,
    light: bool = True,
    model_a: bool = True,
    jitter_us: int = 0,
    seed: int = 42,
) -> List[IrPulse]:
    """Generate a valid Gree 70-pulse frame (optionally with realistic receiver jitter)."""
    rng = random.Random(seed)

    def jit(val: int) -> int:
        if jitter_us <= 0 or val == 0:
            return val
        return max(100, val + rng.randint(-jitter_us, jitter_us))

    m_val = GREE_MODES_REV.get(mode, 1)
    f_val = 1 if mode == "dry" else GREE_FANS_REV.get(fan_speed, 0)
    sv_val = GREE_SWING_V_REV.get(swing_v, 0)
    sh_val = 1 if swing_h else 0
    swing_auto = (swing_v == "auto") or swing_h

    raw = [0] * 8
    raw[0] = (
        (m_val & 0x07)
        | ((1 if power else 0) << 3)
        | ((f_val & 0x03) << 4)
        | ((1 if swing_auto else 0) << 6)
    )
    raw[1] = (max(GREE_MIN_TEMP_C, min(GREE_MAX_TEMP_C, temperature_c)) - GREE_MIN_TEMP_C) & 0x0F
    raw[2] = ((1 if light else 0) << 5) | ((1 if model_a else 0) << 6)
    raw[3] = 0x50
    raw[4] = (sv_val & 0x0F) | ((sh_val & 0x07) << 4)
    raw[5] = 0x20
    raw[6] = 0x00
    raw[7] = gree_calc_checksum(raw) << 4

    pulses = [IrPulse(jit(GREE_HDR_MARK_US), jit(GREE_HDR_SPACE_US))]
    for b in raw[:4]:
        for bit in range(8):
            one = bool((b >> bit) & 1)
            pulses.append(IrPulse(jit(GREE_BIT_MARK_US), jit(GREE_ONE_SPACE_US if one else GREE_ZERO_SPACE_US)))
    for bit_val in (0, 1, 0):
        pulses.append(IrPulse(jit(GREE_BIT_MARK_US), jit(GREE_ONE_SPACE_US if bit_val else GREE_ZERO_SPACE_US)))
    pulses.append(IrPulse(jit(GREE_BIT_MARK_US), jit(GREE_MSG_SPACE_US)))
    for b in raw[4:]:
        for bit in range(8):
            one = bool((b >> bit) & 1)
            pulses.append(IrPulse(jit(GREE_BIT_MARK_US), jit(GREE_ONE_SPACE_US if one else GREE_ZERO_SPACE_US)))
    pulses.append(IrPulse(jit(GREE_BIT_MARK_US), 0))
    return pulses


def encode_nec_demo_pulses(address: int = 0x04, command: int = 0x08, jitter_us: int = 20) -> List[IrPulse]:
    """Generate a realistic 32-bit NEC IR frame for demonstrating non-Gree analysis."""
    rng = random.Random(address * 256 + command)

    def jit(val: int) -> int:
        if jitter_us <= 0 or val == 0:
            return val
        return max(100, val + rng.randint(-jitter_us, jitter_us))

    frame = [address & 0xFF, (~address) & 0xFF, command & 0xFF, (~command) & 0xFF]
    pulses = [IrPulse(jit(9000), jit(4500))]
    for byte_val in frame:
        for bit in range(8):
            one = bool((byte_val >> bit) & 1)
            pulses.append(IrPulse(jit(560), jit(1690 if one else 560)))
    pulses.append(IrPulse(jit(560), 0))
    return pulses
