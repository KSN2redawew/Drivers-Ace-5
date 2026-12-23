@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File S:\TB710_DRIVERS\wifi\install_wifi.ps1
echo.
echo === PCIE_PROBE.LOG ===
if exist S:\PCIE_PROBE.LOG type S:\PCIE_PROBE.LOG
pause
