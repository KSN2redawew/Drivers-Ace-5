@echo off
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0install_bt.ps1" -Src "%~dp0."
pause
