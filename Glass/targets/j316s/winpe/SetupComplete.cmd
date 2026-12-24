@echo off
rem SPDX-License-Identifier: MIT
rem Aurora Silicon J316s first-boot setup verification, certificate trust, and post-boot finishing.
setlocal EnableExtensions

set "AURORA_DIR=C:\Aurora"
set "LOG=%AURORA_DIR%\firstboot-complete.log"
if not exist "%AURORA_DIR%" mkdir "%AURORA_DIR%"

call :main >"%LOG%" 2>&1
exit /b 0

:main
echo ============================================================
echo Aurora Silicon J316s SetupComplete (First Boot Finishing)
echo ============================================================
date /t
time /t

echo.
echo [1/5] Importing Aurora test-signing and WDK HAL certificates...
if exist "%AURORA_DIR%\certs\aurora-j316s-test.cer" (
    certutil.exe -addstore -f Root "%AURORA_DIR%\certs\aurora-j316s-test.cer"
    certutil.exe -addstore -f TrustedPublisher "%AURORA_DIR%\certs\aurora-j316s-test.cer"
)
if exist "%AURORA_DIR%\certs\OEM_Root_CA_2017.cer" (
    certutil.exe -addstore -f Root "%AURORA_DIR%\certs\OEM_Root_CA_2017.cer"
)
if exist "%AURORA_DIR%\certs\OEM_Intermediate_Cert_2017.cer" (
    certutil.exe -addstore -f CA "%AURORA_DIR%\certs\OEM_Intermediate_Cert_2017.cer"
)
if exist "%AURORA_DIR%\certs\OEM_HAL_Extension_Test_Cert_2017.cer" (
    certutil.exe -addstore -f TrustedPublisher "%AURORA_DIR%\certs\OEM_HAL_Extension_Test_Cert_2017.cer"
)

echo.
echo [2/5] Verifying AppleTso service...
sc.exe query AppleTso
sc.exe start AppleTso

echo.
echo [3/5] Checking AppleNvmeSart3 service and BCD...
sc.exe query AppleNvmeSart3
bcdedit.exe /enum {current}

echo.
echo [4/5] Running two-phase J316s SetupComplete finishing script...
if exist "%AURORA_DIR%\j316s-firstboot.ps1" (
    powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%AURORA_DIR%\j316s-firstboot.ps1" -Phase SetupComplete -StageRoot "%AURORA_DIR%\stage" -DriverRoot "%AURORA_DIR%\stage\drivers" -IncludeOptional -InstallRootPdos
    echo j316s-firstboot.ps1 exit=%ERRORLEVEL%
) else (
    echo WARNING: %AURORA_DIR%\j316s-firstboot.ps1 not found
)

echo.
echo [5/5] Enumerating third-party drivers and PnP problem devices...
pnputil.exe /enum-drivers
pnputil.exe /enum-devices /problem

echo.
echo SetupComplete finished.
exit /b 0
