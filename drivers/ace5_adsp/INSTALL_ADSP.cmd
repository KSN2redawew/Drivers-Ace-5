@echo off
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0install_adsp.ps1" -Src "%~dp0."
pause
