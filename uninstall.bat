@echo off
setlocal
cd /d "%~dp0"

net session >nul 2>&1
if %errorlevel% neq 0 (
    powershell -Command "Start-Process '%~f0' -Verb RunAs"
    exit /b
)

echo [1/4] Stopping service and killing ntvdm...
taskkill /F /IM ntvdm.exe >nul 2>&1
sc stop IntelHaxmNtvdm >nul 2>&1
timeout /t 2 /nobreak >nul

echo [2/4] Removing service registration...
sc delete IntelHaxmNtvdm >nul 2>&1

echo [3/4] Removing driver file...
if exist "%SystemRoot%\System32\drivers\aehd_ntvdm.sys" (
    del /F /Q "%SystemRoot%\System32\drivers\aehd_ntvdm.sys" >nul 2>&1
    if exist "%SystemRoot%\System32\drivers\aehd_ntvdm.sys" (
        echo [WARNING] Driver file is still locked in memory. It will be removed after reboot.
    )
)

echo [4/4] Cleaning up test certificate...
if exist aehd_ntvdm.cer (
    for /f "tokens=2 delims=:" %%a in ('certutil -dump aehd_ntvdm.cer ^| findstr /I "Serial Number:"') do (
        set "SERIAL=%%a"
    )
    if defined SERIAL (
        set "SERIAL=%SERIAL: =%"
        certutil -delstore "Root" "%SERIAL%" >nul 2>&1
        certutil -delstore "TrustedPublisher" "%SERIAL%" >nul 2>&1
    )
)

echo Done! Universal AEHD-NTVDM driver has been uninstalled.
pause
endlocal
