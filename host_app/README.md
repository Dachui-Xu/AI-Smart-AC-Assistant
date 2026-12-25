# AI Smart AC Assistant Studio (Host Tool)

Cross-platform desktop GUI (Windows / macOS / Linux) for controlling, provisioning, and reverse-engineering IR waveforms on the ESP32-S3 AI Smart AC Assistant over USB Serial/JTAG (`115200 8N1`).

## Features

- **Full CLI Command Deck**: One-click buttons for `status`, `ac set`, `ac protocol`, `ir_rx start/stop`, `ir_raw save/send 0..3`, `wifi set/clear`, `mqtt set/clear`, `lcd brightness`, and `reboot`, plus live device telemetry and color-coded console log.
- **Interactive IR Oscilloscope**: Zoom (`1x..60x`) anchored at cursor, drag-pan, overview minimap, hover timing caliper (`mark`/`space`/total µs), 38 kHz carrier overlay, and GPIO5 active-low RX view.
- **Protocol Decoder & Bit-Field Inspector**: Exact 8-byte Gree decoder (`gree_yaw1f` / `gree_ybofb`) mirroring `Firmware/components/ac_protocol/ac_protocol_gree.c` with checksum verification, bidirectional pulse-to-byte click highlighting, one-click protocol switch, and generic pulse-distance fingerprinting (NEC, Midea/Coolix, Daikin/Panasonic, Haier).
- **Two-Frame Diff & Export**: Byte-level XOR mask and pulse-width delta comparison (>220 µs highlighted in red on the oscilloscope), capture history, raw log paste-import, demo waveforms, and JSON / C99 `ir_pulse_t[]` export.
- **ESP32-S3 Safe Serial Open**: Sets `DTR=False` and `RTS=False` before opening the port so connecting never resets ESP32-S3 into ROM bootloader mode.

## Run from Source (Python 3.10+)

```bash
cd host_app
python3 -m venv .venv
# Windows: .venv\Scripts\activate
# macOS / Linux: source .venv/bin/activate
pip install -r requirements.txt
python run.py
```

## Run Unit Tests

```bash
python3 -m unittest discover -s host_app/tests -v
```

## Build Standalone Executables

### Option 1: GitHub Actions (Recommended for Windows + macOS)

Push changes under `host_app/` (or click **Actions -> Build Host App (Windows & macOS) -> Run workflow** on GitHub). The workflow builds and uploads three artifacts:

- `AC-Assistant-Studio-Windows-x64.zip` (`AC-Assistant-Studio.exe`)
- `AC-Assistant-Studio-macOS-arm64.zip` (`AC-Assistant-Studio.app`, Apple Silicon)
- `AC-Assistant-Studio-macOS-x64.zip` (`AC-Assistant-Studio.app`, Intel Mac)

Publishing a GitHub Release also attaches all three archives automatically.

### Option 2: Local Packaging

- **Windows**: Double-click or run `host_app\build_windows.bat` -> outputs `host_app\dist\AC-Assistant-Studio.exe`.
- **macOS**: Run `./host_app/build_macos.sh` -> outputs `host_app/dist/AC-Assistant-Studio.app` and a zipped archive.

### macOS Gatekeeper Note (Unsigned Builds)

Because CI and local builds are not Apple-notarized, macOS Gatekeeper may warn on first launch. Clear the quarantine attribute after unzipping:

```bash
xattr -cr /path/to/AC-Assistant-Studio.app
```
