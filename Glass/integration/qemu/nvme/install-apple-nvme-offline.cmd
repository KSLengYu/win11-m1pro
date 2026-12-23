@echo off
setlocal EnableExtensions EnableDelayedExpansion

set "MEDIA=%~1"
set "WINDOWS=%~2"
if not "%MEDIA%"=="" goto media_ready
for %%D in (C D E F G H I J K L M N O P Q R S T U V W X Y Z) do (
    if exist "%%D:\NTASI-APPLE-NVME-STAGE.TAG" set "MEDIA=%%D:\"
)
:media_ready
if "%MEDIA%"=="" exit /b 20

if not "%WINDOWS%"=="" goto windows_ready
for %%D in (C D E F G H I J K L M N O P Q R S T U V W X Y Z) do (
    if /I not "%%D:"=="%SystemDrive%" if exist "%%D:\Windows\System32\config\SYSTEM" set "WINDOWS=%%D:"
)
:windows_ready
if "%WINDOWS%"=="" exit /b 21

if not exist "%MEDIA%results" mkdir "%MEDIA%results"
set "LOG=%MEDIA%results\offline-install.log"
call :main >"%LOG%" 2>&1
set "RESULT=!ERRORLEVEL!"
echo !RESULT!>"%MEDIA%results\offline-install.result"
type "%LOG%"
exit /b !RESULT!

:run
echo.
echo ^> %*
%*
if errorlevel 1 exit /b !ERRORLEVEL!
exit /b 0

:main
echo NT-for-ASi Apple ANS/NVMe offline package qualification
echo Stage media: %MEDIA%
echo Offline Windows: %WINDOWS%
ver

if not exist "%MEDIA%NTASI-APPLE-NVME-STAGE.TAG" exit /b 10
if not exist "%MEDIA%package\AppleNvme.inf" exit /b 11
if not exist "%MEDIA%package\AppleNvme.sys" exit /b 12
if not exist "%MEDIA%package\AppleNvme.cat" exit /b 14
if not exist "%MEDIA%package\BUILD-MODE.txt" exit /b 15
if not exist "%WINDOWS%\Windows\System32\config\SYSTEM" exit /b 13

set "BUILD_MODE="
for /f "usebackq tokens=1,* delims==" %%A in ("%MEDIA%package\BUILD-MODE.txt") do (
    if /I "%%A"=="mode" set "BUILD_MODE=%%B"
)
if /I not "!BUILD_MODE!"=="standard" if /I not "!BUILD_MODE!"=="readonly-validation" if /I not "!BUILD_MODE!"=="internal-boot" exit /b 16
echo Package mode: !BUILD_MODE!

call :run "%MEDIA%tools\infverif.exe" /w /v "%MEDIA%package\AppleNvme.inf"
if errorlevel 1 exit /b %ERRORLEVEL%

call :run dism.exe /Image:%WINDOWS%\ /Add-Driver /Driver:%MEDIA%package\AppleNvme.inf /ForceUnsigned
if errorlevel 1 exit /b %ERRORLEVEL%

call :run reg.exe load HKLM\NTASI_NVME_SYSTEM "%WINDOWS%\Windows\System32\config\SYSTEM"
if errorlevel 1 exit /b %ERRORLEVEL%

set "DEFAULT_CONTROL_SET_VALUE="
for /f "tokens=3" %%S in ('reg.exe query HKLM\NTASI_NVME_SYSTEM\Select /v Default 2^>nul') do (
    set /a DEFAULT_CONTROL_SET_VALUE=%%S
)
if not defined DEFAULT_CONTROL_SET_VALUE (
    reg.exe unload HKLM\NTASI_NVME_SYSTEM
    echo Offline SYSTEM hive does not identify Select\Default.
    exit /b 30
)
set "DEFAULT_CONTROL_SET_PAD=00!DEFAULT_CONTROL_SET_VALUE!"
set "DEFAULT_CONTROL_SET=ControlSet!DEFAULT_CONTROL_SET_PAD:~-3!"
echo Offline boot control set: !DEFAULT_CONTROL_SET!
(
    echo default_control_set=!DEFAULT_CONTROL_SET!
    reg.exe query HKLM\NTASI_NVME_SYSTEM\!DEFAULT_CONTROL_SET!\Services\AppleNvmeT8015
    reg.exe query HKLM\NTASI_NVME_SYSTEM\!DEFAULT_CONTROL_SET!\Services\AppleNvmeSart2
    reg.exe query HKLM\NTASI_NVME_SYSTEM\!DEFAULT_CONTROL_SET!\Services\AppleNvmeSart3
) >"%MEDIA%results\offline-services.txt" 2>&1

reg.exe query HKLM\NTASI_NVME_SYSTEM\!DEFAULT_CONTROL_SET!\Services\AppleNvmeSart2 /v Start | findstr.exe /i /r /c:"Start.*REG_DWORD.*0x3" >nul
if errorlevel 1 (
    reg.exe unload HKLM\NTASI_NVME_SYSTEM
    echo AppleNvmeSart2 is not demand-start in !DEFAULT_CONTROL_SET!.
    exit /b 31
)
if /I "!BUILD_MODE!"=="internal-boot" (
    reg.exe query HKLM\NTASI_NVME_SYSTEM\!DEFAULT_CONTROL_SET!\Services\AppleNvmeSart3 /v Start | findstr.exe /i /r /c:"Start.*REG_DWORD.*0x0" >nul
    if errorlevel 1 (
        reg.exe unload HKLM\NTASI_NVME_SYSTEM
        echo Internal-boot package did not install AppleNvmeSart3 Start=0 in !DEFAULT_CONTROL_SET!.
        exit /b 32
    )
) else (
    reg.exe query HKLM\NTASI_NVME_SYSTEM\!DEFAULT_CONTROL_SET!\Services\AppleNvmeSart3 /v Start | findstr.exe /i /r /c:"Start.*REG_DWORD.*0x3" >nul
    if errorlevel 1 (
        reg.exe unload HKLM\NTASI_NVME_SYSTEM
        echo Non-boot package did not keep AppleNvmeSart3 demand-start in !DEFAULT_CONTROL_SET!.
        exit /b 33
    )
)
reg.exe unload HKLM\NTASI_NVME_SYSTEM

dism.exe /Image:%WINDOWS%\ /Get-Drivers /Format:Table >"%MEDIA%results\offline-drivers.txt" 2>&1
echo Apple ANS/NVMe package injected into offline Windows successfully.
exit /b 0
