@echo off
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0install_batt.ps1" -Src "%~dp0."
pause
