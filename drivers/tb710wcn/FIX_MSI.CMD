@echo off
set "KEY=HKLM\SYSTEM\CurrentControlSet\Enum\PCI\VEN_17CB&DEV_1107&SUBSYS_110717CB&REV_01\4&37df7ad1&0&0000\Device Parameters\Interrupt Management\MessageSignaledInterruptProperties"
echo === Setting MSISupported=0 and MessageNumberLimit=0 (no hot-restart!) ===
reg add "%KEY%" /v MSISupported /t REG_DWORD /d 0 /f
reg add "%KEY%" /v MessageNumberLimit /t REG_DWORD /d 0 /f
if errorlevel 1 (
    echo Direct reg add failed, retrying as NT AUTHORITY\SYSTEM...
    schtasks /Create /TN TB710FixMsi /SC ONCE /ST 00:00 /RU SYSTEM /RL HIGHEST /F /TR "cmd /c reg add \"%KEY%\" /v MSISupported /t REG_DWORD /d 0 /f & reg add \"%KEY%\" /v MessageNumberLimit /t REG_DWORD /d 0 /f"
    schtasks /Run /TN TB710FixMsi
    timeout /t 2 /nobreak >nul
    schtasks /Delete /TN TB710FixMsi /F >nul 2>&1
)
echo.
echo === Verify Registry Value ===
reg query "%KEY%"
echo.
echo Verify MessageNumberLimit = 0x0 above, then reboot Windows 11 cleanly!
pause
