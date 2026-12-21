@echo off
rem SPDX-License-Identifier: MIT
rem Aurora Silicon J316s (MacBook Pro 16" M1 Pro) post-boot driver installer.
rem Right-click -> Run as administrator inside Windows 11 ARM64.
setlocal EnableExtensions EnableDelayedExpansion

net session >nul 2>&1
if errorlevel 1 (
    echo [AURORA] Please right-click this script and select "Run as administrator"!
    echo [AURORA] 请右键本脚本，选择“以管理员身份运行”！
    pause
    exit /b 1
)

set "SCRIPT_DIR=%~dp0"
if "%SCRIPT_DIR:~-1%"=="\" set "SCRIPT_DIR=%SCRIPT_DIR:~0,-1%"
for %%I in ("%SCRIPT_DIR%\..") do set "AURORA_ROOT=%%~fI"

if not exist "C:\Aurora" mkdir "C:\Aurora"
set "LOG=C:\Aurora\postboot-install.log"
echo ============================================================ >"%LOG%"
echo Aurora Silicon J316s Post-Boot Driver Installer >>"%LOG%"
echo AURORA_ROOT=%AURORA_ROOT% >>"%LOG%"
echo ============================================================ >>"%LOG%"
date /t >>"%LOG%"
time /t >>"%LOG%"

echo [AURORA] Installing J316s post-boot drivers from %AURORA_ROOT% ...
echo [AURORA] Full log: %LOG%
echo.

call :main >>"%LOG%" 2>&1
set "ERR=!ERRORLEVEL!"

echo.
echo ============================================================
echo [AURORA] Done (exit !ERR!). Summary saved to %LOG%
echo ============================================================
echo.
echo --- Problem Devices ---
pnputil.exe /enum-devices /problem
echo.
echo --- Target Devices (SPI3 / Wi-Fi / Display) ---
pnputil.exe /enum-devices /instanceid "ACPI\NTAS0001\0"
pnputil.exe /enum-devices /instanceid "ACPI\NTAS0070\0"
echo.
echo [AURORA] If AppleSpi3Diag or AppleDisplay was installed, check keyboard/trackpad
echo          and restart cleanly once if prompted (code 3010).
pause
exit /b !ERR!

:main
echo === 0. Test Signing & Certificate Trust ===
bcdedit.exe /enum {current} | find.exe /I "testsigning"
if exist "%AURORA_ROOT%\certs\aurora-j316s-test.cer" (
    certutil.exe -addstore -f Root "%AURORA_ROOT%\certs\aurora-j316s-test.cer"
    echo certutil Root exit=!ERRORLEVEL!
    certutil.exe -addstore -f TrustedPublisher "%AURORA_ROOT%\certs\aurora-j316s-test.cer"
    echo certutil TrustedPublisher exit=!ERRORLEVEL!
)

echo.
echo === 1. Built-in Keyboard & Precision Touchpad (AppleSpi3Diag) ===
if exist "%AURORA_ROOT%\drivers\post-boot\AppleSpi3Diag\AppleSpi3Diag.inf" (
    echo [AURORA] Installing AppleSpi3Diag (built-in keyboard/trackpad)... >con
    pnputil.exe /add-driver "%AURORA_ROOT%\drivers\post-boot\AppleSpi3Diag\AppleSpi3Diag.inf" /install
    echo pnputil AppleSpi3Diag exit=!ERRORLEVEL!
) else (
    echo [AURORA] SKIP: AppleSpi3Diag.inf not staged
)

echo.
echo === 2. BCM4387 Wi-Fi Firmware + Driver (AppleBcmWifi) ===
if exist "%AURORA_ROOT%\wireless\manifest.json" (
    echo [AURORA] Copying BCM4387 wireless firmware to C:\NTASI\wireless\ ... >con
    if not exist "C:\NTASI\wireless" mkdir "C:\NTASI\wireless"
    xcopy /y /i "%AURORA_ROOT%\wireless\*" "C:\NTASI\wireless\"
    echo xcopy wireless exit=!ERRORLEVEL!
) else (
    echo [AURORA] NOTE: No staged wireless\manifest.json under %AURORA_ROOT%
)

if exist "C:\NTASI\wireless\manifest.json" (
    if exist "%AURORA_ROOT%\drivers\post-boot\AppleBcmWifi\AppleBcmWifi.inf" (
        echo [AURORA] Installing AppleBcmWifi (BCM4387 Wi-Fi)... >con
        pnputil.exe /add-driver "%AURORA_ROOT%\drivers\post-boot\AppleBcmWifi\AppleBcmWifi.inf" /install
        echo pnputil AppleBcmWifi exit=!ERRORLEVEL!
    ) else (
        echo [AURORA] SKIP: AppleBcmWifi.inf not staged
    )
) else (
    echo [AURORA] SKIP: C:\NTASI\wireless\manifest.json missing (AppleBcmWifi requires verified firmware manifest)
)

echo.
echo === 3. Native Display Driver (AppleDisplay, EnableDcpTakeover stays 0) ===
if exist "%AURORA_ROOT%\drivers\post-boot\AppleDisplay\AppleDisplay.inf" (
    echo [AURORA] Installing AppleDisplay (safe mode, EnableDcpTakeover=0)... >con
    pnputil.exe /add-driver "%AURORA_ROOT%\drivers\post-boot\AppleDisplay\AppleDisplay.inf" /install
    echo pnputil AppleDisplay exit=!ERRORLEVEL!
) else (
    echo [AURORA] SKIP: AppleDisplay.inf not staged
)

echo.
echo === 4. Device Rescan & Status ===
pnputil.exe /scan-devices
echo.
echo --- Problem Devices ---
pnputil.exe /enum-devices /problem
echo.
echo --- Target Devices ---
pnputil.exe /enum-devices /instanceid "ACPI\NTAS0001\0"
pnputil.exe /enum-devices /instanceid "ACPI\NTAS0070\0"
pnputil.exe /enum-devices /class Net
exit /b 0
