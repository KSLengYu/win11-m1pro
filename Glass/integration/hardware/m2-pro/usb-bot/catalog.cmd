@echo off
rem SPDX-License-Identifier: MIT
setlocal EnableExtensions EnableDelayedExpansion

set "MEDIA="
for %%D in (C D E F G H I J K L M N O P Q R S T U V W X Y Z) do (
    if exist "%%D:\AURORA-USB-BOT-CATALOG.TAG" set "MEDIA=%%D:\"
)
if not defined MEDIA exit /b 20

if not exist "%MEDIA%results" mkdir "%MEDIA%results"
set "LOG=%MEDIA%results\catalog.log"
call :main >"%LOG%" 2>&1
set "RESULT=!ERRORLEVEL!"
echo !RESULT!>"%MEDIA%results\catalog.result"
type "%LOG%"
wpeutil shutdown
exit /b !RESULT!

:main
echo Aurora Silicon USB BOT INF-only catalog generation
echo Stage media: %MEDIA%
ver
if not exist "%MEDIA%package\AuroraUsbBot.inf" exit /b 21
if not exist "%MEDIA%package\AuroraUsbBot.cdf" exit /b 22
if exist "%MEDIA%package\AuroraUsbBot.sys" exit /b 23
if not exist "%MEDIA%package\DESCRIPTOR-GATE.json" exit /b 24
if exist "%MEDIA%package\DESCRIPTOR-GATE-REQUIRED.txt" exit /b 25
if not exist "%MEDIA%makecat\makecat.exe" exit /b 26

pushd "%MEDIA%package"
"%MEDIA%makecat\makecat.exe" -v AuroraUsbBot.cdf
set "RESULT=!ERRORLEVEL!"
popd
if not "!RESULT!"=="0" exit /b !RESULT!
if not exist "%MEDIA%package\AuroraUsbBot.cat" exit /b 27
exit /b 0
