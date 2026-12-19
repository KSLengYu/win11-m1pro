@echo off
rem SPDX-License-Identifier: MIT
setlocal EnableExtensions EnableDelayedExpansion

wpeinit
set "MEDIA="
for %%D in (C D E F G H I J K L M N O P Q R S T U V W X Y Z) do (
    if exist "%%D:\NTASI-APPLE-BCM-WIRELESS-STAGE.TAG" set "MEDIA=%%D:\"
)
if "%MEDIA%"=="" (
    echo 20>X:\ntasi-bcm-wireless-catalog.result
    wpeutil shutdown
    exit /b 20
)

call "%MEDIA%make-apple-bcm-wireless-catalog.cmd" "%MEDIA%"
set "RESULT=!ERRORLEVEL!"
echo !RESULT!>"%MEDIA%results\catalog-winpe.result"
wpeutil shutdown
exit /b !RESULT!
