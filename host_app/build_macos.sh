#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "${SCRIPT_DIR}"

echo "[1/4] Checking Python 3 installation..."
if ! command -v python3 >/dev/null 2>&1; then
    echo "ERROR: python3 not found. Install Python 3.10+ (e.g. brew install python@3.12)." >&2
    exit 1
fi

echo "[2/4] Setting up virtual environment and installing dependencies..."
if [ ! -x ".venv/bin/python" ]; then
    python3 -m venv .venv
fi
# shellcheck disable=SC1091
source ".venv/bin/activate"
python -m pip install --upgrade pip
python -m pip install -r requirements-dev.txt

echo "[3/4] Running unit tests..."
python -m unittest discover -s tests -v

echo "[4/4] Building macOS .app bundle with PyInstaller..."
pyinstaller --noconfirm --clean ac_studio.spec

ARCH="$(uname -m)"
ZIP_OUT="dist/AC-Assistant-Studio-macOS-${ARCH}.zip"
rm -f "${ZIP_OUT}"
ditto -c -k --sequesterRsrc --keepParent "dist/AC-Assistant-Studio.app" "${ZIP_OUT}"

echo ""
echo "Build succeeded!"
echo "App Bundle : ${SCRIPT_DIR}/dist/AC-Assistant-Studio.app"
echo "Archive    : ${SCRIPT_DIR}/${ZIP_OUT}"
echo "Note       : If macOS Gatekeeper blocks an unsigned build, run:"
echo "             xattr -cr \"${SCRIPT_DIR}/dist/AC-Assistant-Studio.app\""
