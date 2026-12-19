@echo off
rem SPDX-License-Identifier: MIT
setlocal EnableExtensions EnableDelayedExpansion

set "MEDIA=%~1"
if "%MEDIA%"=="" exit /b 20
if not exist "%MEDIA%NTASI-APPLE-BCM-WIRELESS-STAGE.TAG" exit /b 21
if not exist "%MEDIA%package-wifi\AppleBcmWifi.inf" exit /b 22
if not exist "%MEDIA%package-wifi\AppleBcmWifi.sys" exit /b 23
if not exist "%MEDIA%package-wifi\AppleBcmWifi.cdf" exit /b 24
if not exist "%MEDIA%package-bt\AppleBcmBluetooth.inf" exit /b 25
if not exist "%MEDIA%package-bt\AppleBcmBluetooth.sys" exit /b 26
if not exist "%MEDIA%package-bt\AppleBcmBluetooth.cdf" exit /b 27
if not exist "%MEDIA%makecat\makecat.exe" exit /b 28

if not exist "%MEDIA%results" mkdir "%MEDIA%results"
set "LOG=%MEDIA%results\make-catalog.log"
pushd "%MEDIA%package-wifi"
"%MEDIA%makecat\makecat.exe" -v AppleBcmWifi.cdf >"%LOG%" 2>&1
set "RESULT=!ERRORLEVEL!"
popd
if not "!RESULT!"=="0" exit /b !RESULT!
if not exist "%MEDIA%package-wifi\AppleBcmWifi.cat" exit /b 29
pushd "%MEDIA%package-bt"
"%MEDIA%makecat\makecat.exe" -v AppleBcmBluetooth.cdf >>"%LOG%" 2>&1
set "RESULT=!ERRORLEVEL!"
popd
if not "!RESULT!"=="0" exit /b !RESULT!
if not exist "%MEDIA%package-bt\AppleBcmBluetooth.cat" exit /b 30
exit /b 0
