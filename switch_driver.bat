@echo off
setlocal
cd /d "%~dp0"

net session >nul 2>&1
if %errorlevel% neq 0 (
    powershell -Command "Start-Process '%~f0' -Verb RunAs"
    exit /b
)

echo [1] Switch to AEHD-NTVDM (aehd_ntvdm.sys)
echo [2] Switch to Original HAXM (IntelHaxmNtvdm.sys)
set /p choice="Select driver (1 or 2): "

taskkill /F /IM ntvdm.exe >nul 2>&1
sc stop IntelHaxmNtvdm >nul 2>&1
timeout /t 1 /nobreak >nul

if "%choice%"=="1" (
    copy /Y aehd_ntvdm.sys "%SystemRoot%\System32\drivers\aehd_ntvdm.sys" >nul
    sc config IntelHaxmNtvdm binPath= "System32\drivers\aehd_ntvdm.sys"
) else if "%choice%"=="2" (
    sc config IntelHaxmNtvdm binPath= "System32\drivers\IntelHaxmNtvdm.sys"
) else (
    echo Invalid choice.
    pause
    exit /b 1
)

sc start IntelHaxmNtvdm
sc query IntelHaxmNtvdm
pause
endlocal
