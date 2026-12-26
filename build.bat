@echo off
setlocal
cd /d "%~dp0"

echo [1/3] Building asmgen (Release x64)...
msbuild "asmgen\asmgen.vcxproj" /p:Configuration="Release" /p:Platform="x64" /p:WindowsTargetPlatformVersion="10.0.19041.0" /p:RuntimeLibrary="MultiThreaded"
if errorlevel 1 (
    echo [ERROR] asmgen build failed!
    pause
    exit /b 1
)

if not exist "build\asmgen\x64\Debug" mkdir "build\asmgen\x64\Debug"
copy /Y "build\asmgen\x64\Release\asmgen.exe" "build\asmgen\x64\Debug\asmgen.exe" >nul

echo [2/3] Building aehd_ntvdm driver (Release x64)...
msbuild "aehd\aehd.vcxproj" /p:Configuration="Release" /p:Platform="x64" /p:WindowsTargetPlatformVersion="10.0.19041.0"
if errorlevel 1 (
    echo [ERROR] aehd_ntvdm build failed!
    pause
    exit /b 1
)

echo [3/3] Packaging release files into dist\...
if not exist "dist" mkdir "dist"
copy /Y "Release\aehd_ntvdm.sys" "dist\aehd_ntvdm.sys" >nul
copy /Y "Release\aehd_ntvdm.cer" "dist\aehd_ntvdm.cer" >nul
copy /Y "Release\aehd_ntvdm.pdb" "dist\aehd_ntvdm.pdb" >nul

if exist "install.bat" copy /Y "install.bat" "dist\install.bat" >nul
if exist "uninstall.bat" copy /Y "uninstall.bat" "dist\uninstall.bat" >nul
if exist "switch_driver.bat" copy /Y "switch_driver.bat" "dist\switch_driver.bat" >nul

echo Done! Output files are located in: %~dp0dist\
pause
endlocal
