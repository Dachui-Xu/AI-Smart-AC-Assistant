"""
Incremental serial stream parser for ESP32-S3 cli_console.c output.

Handles fragmented USB Serial/JTAG reads, strips ANSI escape codes, reassembles
multi-line `[IR RX] Captured N pulse pairs:` blocks, and parses `status` reports
into structured Python dataclasses.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from datetime import datetime
import re
from typing import List, Optional, Tuple

from .ir_analyzer import CaptureRecord, IrPulse, analyze_waveform

ANSI_RE = re.compile(r"\x1b\[[0-9;?]*[ -/]*[@-~]")
PROMPT_PREFIX_RE = re.compile(r"^(?:ac>\s*)+")
IR_CAPTURE_HDR_RE = re.compile(r"\[IR RX\]\s+Captured\s+(\d+)\s+pulse\s+pairs:")
IR_PAIR_RE = re.compile(r"\((\d+),(\d+)\)")
IR_NOTE_RE = re.compile(r"\[IR RX\]\s+(Decoded GREE.*|Not a standard.*)")


@dataclass
class DeviceStatus:
    """Structured snapshot parsed from the firmware's `status` CLI command."""

    reset_reason: str = "-"
    uptime_s: int = 0
    heap_free_b: int = 0
    heap_min_b: int = 0
    psram_free_b: int = 0
    wifi_configured: bool = False
    wifi_connected: bool = False
    wifi_ip: str = "-"
    wifi_rssi: int = 0
    mqtt_configured: bool = False
    mqtt_connected: bool = False
    time_synced: bool = False
    epoch_s: int = 0
    protocol_name: str = "-"
    power: bool = False
    mode: str = "-"
    temperature_c: int = 0
    fan_speed: str = "-"
    swing_v: str = "-"
    swing_h: bool = False
    cmd_state: str = "-"
    last_cmd_id: str = "-"
    last_error: str = "-"
    observed_state: str = "unknown"
    confidence: float = 0.0
    battery_mv: int = 0


@dataclass
class ParsedEvents:
    """Events extracted from one or more incoming serial bytes/lines."""

    lines: List[str] = field(default_factory=list)
    captures: List[CaptureRecord] = field(default_factory=list)
    firmware_notes: List[Tuple[int, str]] = field(default_factory=list)
    status: Optional[DeviceStatus] = None


def strip_ansi(text: str) -> str:
    """Remove ANSI escape sequences and carriage returns."""
    return ANSI_RE.sub("", text).replace("\r", "")


class SerialStreamParser:
    """Stateful line-based parser for ESP32-S3 cli_console output."""

    def __init__(self) -> None:
        self._buf = ""
        self._next_capture_id = 1

        # Active IR capture accumulation state
        self._in_capture = False
        self._expected_pulses = 0
        self._pending_pulses: List[IrPulse] = []
        self._last_capture_id: Optional[int] = None

        # Active `status` block state
        self._in_status = False
        self._pending_status = DeviceStatus()

    def reset(self) -> None:
        """Reset transient parser buffers (keeps capture ID counter monotonic)."""
        self._buf = ""
        self._in_capture = False
        self._expected_pulses = 0
        self._pending_pulses = []
        self._last_capture_id = None
        self._in_status = False
        self._pending_status = DeviceStatus()

    def feed_bytes(self, data: bytes) -> ParsedEvents:
        """Feed raw bytes received from pyserial and return extracted events."""
        text = data.decode("utf-8", errors="replace")
        self._buf += text
        events = ParsedEvents()

        while "\n" in self._buf:
            raw_line, self._buf = self._buf.split("\n", 1)
            self._process_line(raw_line, events)

        return events

    def feed_line(self, line: str) -> ParsedEvents:
        """Convenience helper to feed a single complete line."""
        events = ParsedEvents()
        self._process_line(line, events)
        return events

    def flush_pending_capture(self) -> Optional[CaptureRecord]:
        """Force-emit an in-progress capture if the stream ends early."""
        if self._in_capture and self._pending_pulses:
            rec = self._finalize_capture()
            return rec
        self._in_capture = False
        self._pending_pulses = []
        return None

    def _finalize_capture(self) -> CaptureRecord:
        pulses = list(self._pending_pulses)
        analysis = analyze_waveform(pulses)
        cap_id = self._next_capture_id
        self._next_capture_id += 1
        ts = datetime.now().strftime("%H:%M:%S")
        rec = CaptureRecord(
            capture_id=cap_id,
            timestamp=ts,
            label=f"#{cap_id} {analysis.protocol_family}",
            pulses=pulses,
            analysis=analysis,
        )
        self._in_capture = False
        self._expected_pulses = 0
        self._pending_pulses = []
        self._last_capture_id = cap_id
        return rec

    def _process_line(self, raw_line: str, events: ParsedEvents) -> None:
        clean = strip_ansi(raw_line)
        events.lines.append(clean)
        stripped = PROMPT_PREFIX_RE.sub("", clean.strip())

        # 1. IR RX capture header
        m_hdr = IR_CAPTURE_HDR_RE.search(stripped)
        if m_hdr:
            if self._in_capture and self._pending_pulses:
                events.captures.append(self._finalize_capture())
            self._in_capture = True
            self._expected_pulses = int(m_hdr.group(1))
            self._pending_pulses = []
            return

        # 2. Accumulate (mark, space) pulse pairs while capturing
        if self._in_capture:
            pairs = IR_PAIR_RE.findall(stripped)
            if pairs:
                for m_str, s_str in pairs:
                    self._pending_pulses.append(IrPulse(int(m_str), int(s_str)))
                if self._expected_pulses > 0 and len(self._pending_pulses) >= self._expected_pulses:
                    events.captures.append(self._finalize_capture())
                return
            # Non-pair line terminates capture block cleanly
            if self._pending_pulses:
                events.captures.append(self._finalize_capture())
            else:
                self._in_capture = False

        # 3. Record firmware decode summary note for the most recent capture
        m_note = IR_NOTE_RE.search(stripped)
        if m_note and self._last_capture_id is not None:
            note = m_note.group(1).strip()
            events.firmware_notes.append((self._last_capture_id, note))
            for cap in events.captures:
                if cap.capture_id == self._last_capture_id:
                    cap.firmware_note = note
            return

        # 4. Parse `status` block from cli_console.c
        if "--- AI Smart AC Assistant Status ---" in stripped:
            self._in_status = True
            self._pending_status = DeviceStatus()
            return

        if self._in_status:
            if self._parse_status_line(stripped):
                if stripped.startswith("Observed"):
                    events.status = self._pending_status
                    self._in_status = False
            elif stripped:
                # Non-status line arrived before Observed (partial output)
                events.status = self._pending_status
                self._in_status = False

    def _parse_status_line(self, line: str) -> bool:
        st = self._pending_status

        m = re.match(r"Reset reason\s*:\s*(\S+)\s*\|\s*Uptime:\s*(\d+)\s*s", line)
        if m:
            st.reset_reason = m.group(1)
            st.uptime_s = int(m.group(2))
            return True

        m = re.match(r"Heap \(int\)\s*:\s*free=(\d+)\s*B,\s*min=(\d+)\s*B\s*\|\s*PSRAM free=(\d+)\s*B", line)
        if m:
            st.heap_free_b = int(m.group(1))
            st.heap_min_b = int(m.group(2))
            st.psram_free_b = int(m.group(3))
            return True

        m = re.match(r"Wi-Fi\s*:\s*cfg=(yes|no)\s+conn=(yes|no)\s+ip=(\S+)\s+rssi=(-?\d+)\s*dBm", line)
        if m:
            st.wifi_configured = m.group(1) == "yes"
            st.wifi_connected = m.group(2) == "yes"
            st.wifi_ip = m.group(3)
            st.wifi_rssi = int(m.group(4))
            return True

        m = re.match(r"MQTT\s*:\s*cfg=(yes|no)\s+conn=(yes|no)", line)
        if m:
            st.mqtt_configured = m.group(1) == "yes"
            st.mqtt_connected = m.group(2) == "yes"
            return True

        m = re.match(r"Time \(SNTP\)\s*:\s*synced=(yes|no)\s+epoch=(-?\d+)", line)
        if m:
            st.time_synced = m.group(1) == "yes"
            st.epoch_s = int(m.group(2))
            return True

        m = re.match(r"AC Protocol\s*:\s*(\S+)", line)
        if m:
            st.protocol_name = m.group(1)
            return True

        m = re.match(
            r"Target State\s*:\s*power=(ON|OFF)\s+mode=(\S+)\s+temp=(\d+)C\s+"
            r"fan=(\S+)\s+swing_v=(\S+)\s+swing_h=(ON|OFF)",
            line,
        )
        if m:
            st.power = m.group(1) == "ON"
            st.mode = m.group(2)
            st.temperature_c = int(m.group(3))
            st.fan_speed = m.group(4)
            st.swing_v = m.group(5)
            st.swing_h = m.group(6) == "ON"
            return True

        m = re.match(r"Command\s*:\s*state=(\S+)\s+last_id=(\S+)\s+err=(.*)", line)
        if m:
            st.cmd_state = m.group(1)
            st.last_cmd_id = m.group(2)
            st.last_error = m.group(3).strip()
            return True

        m = re.match(r"Battery\s*:\s*(\d+)\s*mV", line)
        if m:
            st.battery_mv = int(m.group(1))
            return True

        m = re.match(r"Observed\s*:\s*(\S+)\s*\(confidence=([0-9.]+)\)", line)
        if m:
            st.observed_state = m.group(1)
            st.confidence = float(m.group(2))
            return True

        return False
