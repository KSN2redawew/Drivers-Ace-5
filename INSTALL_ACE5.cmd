@echo off
net session >nul 2>&1
if %errorlevel% neq 0 (
    powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath 'powershell.exe' -ArgumentList '-NoProfile -ExecutionPolicy Bypass -File C:\ace5_bundle\INSTALL_ACE5.ps1' -Verb RunAs"
    exit /b
)
powershell -NoProfile -ExecutionPolicy Bypass -File C:\ace5_bundle\INSTALL_ACE5.ps1
