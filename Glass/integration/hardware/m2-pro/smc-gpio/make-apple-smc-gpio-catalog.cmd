@echo off
rem SPDX-License-Identifier: MIT
setlocal EnableExtensions EnableDelayedExpansion

set "MEDIA=%~1"
if "%MEDIA%"=="" exit /b 20
if not exist "%MEDIA%NTASI-APPLE-SMC-GPIO-STAGE.TAG" exit /b 21
if not exist "%MEDIA%package\AppleSmcGpio.inf" exit /b 22
if not exist "%MEDIA%package\AppleSmcGpio.sys" exit /b 23
if not exist "%MEDIA%package\AppleSmcGpio.cdf" exit /b 24
if not exist "%MEDIA%package-smc\AppleSmc.inf" exit /b 25
if not exist "%MEDIA%package-smc\AppleSmc.sys" exit /b 26
if not exist "%MEDIA%package-smc\AppleSmc.cdf" exit /b 27
if not exist "%MEDIA%makecat\makecat.exe" exit /b 28

if not exist "%MEDIA%results" mkdir "%MEDIA%results"
set "LOG=%MEDIA%results\make-catalog.log"
pushd "%MEDIA%package"
"%MEDIA%makecat\makecat.exe" -v AppleSmcGpio.cdf >"%LOG%" 2>&1
set "RESULT=!ERRORLEVEL!"
popd
if not "!RESULT!"=="0" exit /b !RESULT!
if not exist "%MEDIA%package\AppleSmcGpio.cat" exit /b 29
pushd "%MEDIA%package-smc"
"%MEDIA%makecat\makecat.exe" -v AppleSmc.cdf >>"%LOG%" 2>&1
set "RESULT=!ERRORLEVEL!"
popd
if not "!RESULT!"=="0" exit /b !RESULT!
if not exist "%MEDIA%package-smc\AppleSmc.cat" exit /b 30
exit /b 0
