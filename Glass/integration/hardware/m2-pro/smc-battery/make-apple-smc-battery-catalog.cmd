@echo off
rem SPDX-License-Identifier: MIT
setlocal EnableExtensions EnableDelayedExpansion

set "MEDIA=%~1"
if "%MEDIA%"=="" exit /b 20
if not exist "%MEDIA%NTASI-APPLE-SMC-BATTERY-STAGE.TAG" exit /b 21
if not exist "%MEDIA%package\AppleSmcBattery.inf" exit /b 22
if not exist "%MEDIA%package\AppleSmcBattery.sys" exit /b 23
if not exist "%MEDIA%package\AppleSmcBattery.cdf" exit /b 24
if not exist "%MEDIA%makecat\makecat.exe" exit /b 25

if not exist "%MEDIA%results" mkdir "%MEDIA%results"
set "LOG=%MEDIA%results\make-catalog.log"
pushd "%MEDIA%package"
"%MEDIA%makecat\makecat.exe" -v AppleSmcBattery.cdf >"%LOG%" 2>&1
set "RESULT=!ERRORLEVEL!"
popd
if not "!RESULT!"=="0" exit /b !RESULT!
if not exist "%MEDIA%package\AppleSmcBattery.cat" exit /b 26
exit /b 0
