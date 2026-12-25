"""
Background PySide6 + pyserial worker thread for non-blocking ESP32-S3 communication.

Carefully configures DTR=False and RTS=False before opening native USB Serial/JTAG
ports so connecting never resets the ESP32-S3 into ROM download mode.
"""

from __future__ import annotations

from dataclasses import dataclass
import queue
from typing import List, Optional

from PySide6.QtCore import QThread, Signal
import serial
from serial.tools import list_ports

from .serial_parser import SerialStreamParser

ESPRESSIF_USB_VID = 0x303A


@dataclass(frozen=True)
class SerialPortItem:
    """Discovered serial port entry sorted with ESP32 devices first."""

    device: str
    description: str
    is_esp32: bool

    @property
    def display_text(self) -> str:
        tag = "[ESP32] " if self.is_esp32 else ""
        if self.description and self.description != self.device:
            return f"{tag}{self.device} — {self.description}"
        return f"{tag}{self.device}"


def discover_serial_ports() -> List[SerialPortItem]:
    """Return available OS serial ports, prioritizing ESP32-S3 USB JTAG/Serial."""
    items: List[SerialPortItem] = []
    for info in list_ports.comports():
        dev = info.device or ""
        desc = info.description or ""
        hwid = (info.hwid or "").upper()
        desc_upper = desc.upper()
        dev_lower = dev.lower()

        is_esp = (
            info.vid == ESPRESSIF_USB_VID
            or "303A" in hwid
            or "ESP32" in desc_upper
            or "USB JTAG" in desc_upper
            or "USBMODEM" in dev_lower
            or "SLAB" in desc_upper
            or "CP210" in desc_upper
            or "CH340" in desc_upper
        )
        items.append(SerialPortItem(device=dev, description=desc, is_esp32=is_esp))

    items.sort(key=lambda x: (not x.is_esp32, x.device))
    return items


class SerialWorker(QThread):
    """Dedicated worker thread owning the pyserial handle and streaming parser."""

    lines_received = Signal(list)         # list[str]
    capture_received = Signal(object)     # CaptureRecord
    firmware_note_received = Signal(int, str)  # (parser_capture_id, note)
    status_received = Signal(object)      # DeviceStatus
    tx_logged = Signal(str)             # command sent
    connected_changed = Signal(bool, str)
    error_occurred = Signal(str)

    def __init__(self, port: str, baudrate: int = 115200, parent=None) -> None:
        super().__init__(parent)
        self._port = port
        self._baudrate = baudrate
        self._running = True
        self._tx_queue: "queue.Queue[str]" = queue.Queue()
        self._parser = SerialStreamParser()

    def send_command(self, cmd: str) -> None:
        """Thread-safely enqueue a CLI command string for transmission."""
        cleaned = cmd.strip()
        if cleaned:
            self._tx_queue.put(cleaned)

    def stop(self) -> None:
        """Signal the worker loop to close the port and terminate cleanly."""
        self._running = False

    def run(self) -> None:
        ser: Optional[serial.Serial] = None
        try:
            # Configure DTR/RTS False before open to avoid resetting ESP32-S3 USB JTAG
            ser = serial.Serial()
            ser.port = self._port
            ser.baudrate = self._baudrate
            ser.bytesize = serial.EIGHTBITS
            ser.parity = serial.PARITY_NONE
            ser.stopbits = serial.STOPBITS_ONE
            ser.timeout = 0.05
            ser.write_timeout = 1.0
            ser.rtscts = False
            ser.dsrdtr = False
            ser.dtr = False
            ser.rts = False
            ser.open()
        except Exception as exc:  # noqa: BLE001
            self.error_occurred.emit(f"无法打开串口 {self._port}: {exc}")
            self.connected_changed.emit(False, self._port)
            return

        self.connected_changed.emit(True, self._port)

        try:
            while self._running:
                # 1. Drain queued outgoing commands
                while True:
                    try:
                        cmd = self._tx_queue.get_nowait()
                    except queue.Empty:
                        break
                    payload = (cmd + "\r\n").encode("utf-8")
                    ser.write(payload)
                    ser.flush()
                    self.tx_logged.emit(cmd)

                # 2. Read available bytes (blocks up to 50 ms)
                waiting = ser.in_waiting
                chunk = ser.read(waiting if waiting > 0 else 1)
                if chunk:
                    events = self._parser.feed_bytes(chunk)
                    if events.lines:
                        self.lines_received.emit(events.lines)
                    for cap in events.captures:
                        self.capture_received.emit(cap)
                    for cap_id, note in events.firmware_notes:
                        self.firmware_note_received.emit(cap_id, note)
                    if events.status is not None:
                        self.status_received.emit(events.status)
        except serial.SerialException as exc:
            if self._running:
                self.error_occurred.emit(f"串口通信中断: {exc}")
        except Exception as exc:  # noqa: BLE001
            if self._running:
                self.error_occurred.emit(f"串口读取异常: {exc}")
        finally:
            pending = self._parser.flush_pending_capture()
            if pending is not None:
                self.capture_received.emit(pending)
            if ser is not None:
                try:
                    ser.close()
                except Exception:  # noqa: BLE001
                    pass
            self.connected_changed.emit(False, self._port)
