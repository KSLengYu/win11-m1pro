@echo off
setlocal EnableExtensions EnableDelayedExpansion

set "MEDIA=%~1"
if not "%MEDIA%"=="" goto media_ready
for %%D in (C D E F G H I J K L M N O P Q R S T U V W X Y Z) do (
    if exist "%%D:\NTASI-APPLE-NVME-STAGE.TAG" set "MEDIA=%%D:\"
)
:media_ready
if "%MEDIA%"=="" exit /b 20

if not exist "%MEDIA%results" mkdir "%MEDIA%results"
set "LOG=%MEDIA%results\make-catalog.log"
pushd "%MEDIA%package"
"%MEDIA%makecat\makecat.exe" -v AppleBcmBluetooth.cdf >"%LOG%" 2>&1
set "RESULT=!ERRORLEVEL!"
popd
echo !RESULT!>"%MEDIA%results\make-catalog.result"
type "%LOG%"
if not "!RESULT!"=="0" exit /b !RESULT!
if not exist "%MEDIA%package\AppleBcmBluetooth.cat" exit /b 21
exit /b 0
