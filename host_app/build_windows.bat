@echo off
setlocal enabledelayedexpansion
cd /d "%~dp0"

echo [1/4] Checking Python installation...
where python >nul 2>&1
if errorlevel 1 (
    echo ERROR: Python 3.10+ not found on PATH. Please install Python from https://www.python.org/
    exit /b 1
)

echo [2/4] Setting up virtual environment and installing dependencies...
if not exist ".venv\Scripts\python.exe" (
    python -m venv .venv
    if errorlevel 1 exit /b 1
)
call ".venv\Scripts\activate.bat"
python -m pip install --upgrade pip
python -m pip install -r requirements-dev.txt
if errorlevel 1 exit /b 1

echo [3/4] Running unit tests...
python -m unittest discover -s tests -v
if errorlevel 1 exit /b 1

echo [4/4] Building Windows executable with PyInstaller...
pyinstaller --noconfirm --clean ac_studio.spec
if errorlevel 1 exit /b 1

echo.
echo Build succeeded!
echo Output: %CD%\dist\AC-Assistant-Studio.exe
endlocal
