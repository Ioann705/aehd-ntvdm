@echo off
setlocal
cd /d "%~dp0"

net session >nul 2>&1
if %errorlevel% neq 0 (
    powershell -Command "Start-Process '%~f0' -Verb RunAs"
    exit /b
)

echo [1/4] Installing testing certificate...
if exist aehd_ntvdm.cer (
    certutil -addstore -f "Root" aehd_ntvdm.cer >nul
    certutil -addstore -f "TrustedPublisher" aehd_ntvdm.cer >nul
)

echo [2/4] Stopping conflicting HAXM services and ntvdm...
taskkill /F /IM ntvdm.exe >nul 2>&1
sc stop IntelHaxmNtvdm >nul 2>&1
sc stop intelhaxm >nul 2>&1
sc config intelhaxm start= demand >nul 2>&1
timeout /t 2 /nobreak >nul

echo [3/4] Copying driver and configuring IntelHaxmNtvdm...
copy /Y aehd_ntvdm.sys "%SystemRoot%\System32\drivers\aehd_ntvdm.sys" >nul
if errorlevel 1 (
    echo [ERROR] Failed to copy aehd_ntvdm.sys! Driver is locked in memory. REBOOT REQUIRED!
    pause
    exit /b 1
)

sc query IntelHaxmNtvdm >nul 2>&1
if %errorlevel% neq 0 (
    sc create IntelHaxmNtvdm binPath= "System32\drivers\aehd_ntvdm.sys" type= kernel start= system error= normal >nul
) else (
    sc config IntelHaxmNtvdm binPath= "System32\drivers\aehd_ntvdm.sys" type= kernel start= system error= normal >nul
    reg delete "HKLM\SYSTEM\CurrentControlSet\Services\IntelHaxmNtvdm" /v DeleteFlag /f >nul 2>&1
)

echo [4/4] Starting universal AEHD-NTVDM hypervisor...
sc start IntelHaxmNtvdm
sc query IntelHaxmNtvdm

pause
endlocal
