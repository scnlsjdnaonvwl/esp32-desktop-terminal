@echo off
setlocal
if not exist "%~dp0.venv\Scripts\pythonw.exe" (
    echo Python environment not found. See pc_tools\README.md to restore it.
    pause
    exit /b 1
)
start "" "%~dp0.venv\Scripts\pythonw.exe" "%~dp0music_launcher.py"
exit /b 0
