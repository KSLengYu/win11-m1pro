@echo off
setlocal EnableExtensions EnableDelayedExpansion

set "MEDIA=%~1"
if "%MEDIA%"=="" set "MEDIA=%~d0\"
set "LOGDIR=C:\NTASI-NVME"
set "LOG=%LOGDIR%\install.log"
if not exist "%LOGDIR%" mkdir "%LOGDIR%"
xcopy /e /i /y "%MEDIA%*" "%LOGDIR%\stage\" >nul
set "STAGE=%LOGDIR%\stage\"

call :main >"%LOG%" 2>&1
set "RESULT=!ERRORLEVEL!"
echo !RESULT!>"%LOGDIR%\install.result"
if not exist "%MEDIA%results" mkdir "%MEDIA%results"
copy /y "%LOG%" "%MEDIA%results\install.log" >nul
copy /y "%LOGDIR%\install.result" "%MEDIA%results\install.result" >nul
pnputil.exe /enum-drivers >"%MEDIA%results\driver-store.txt" 2>&1
bcdedit.exe /enum {current} >"%MEDIA%results\bcd-current.txt" 2>&1
type "%LOG%"
exit /b !RESULT!

:run
echo.
echo ^> %*
%*
if errorlevel 1 exit /b !ERRORLEVEL!
exit /b 0

:main
echo NT-for-ASi Apple ANS/NVMe package qualification
ver
whoami.exe /all

if not exist "%STAGE%NTASI-APPLE-NVME-STAGE.TAG" exit /b 10
if not exist "%STAGE%package\AppleNvme.inf" exit /b 11
if not exist "%STAGE%package\AppleNvme.sys" exit /b 12
if not exist "%STAGE%package\AppleNvme.cat" exit /b 13

call :run bcdedit.exe /set {current} testsigning on
if errorlevel 1 exit /b %ERRORLEVEL%
call :run certutil.exe -addstore -f Root "%STAGE%certs\OEM_Root_CA_2017.cer"
if errorlevel 1 exit /b %ERRORLEVEL%
call :run certutil.exe -addstore -f CA "%STAGE%certs\OEM_Intermediate_Cert_2017.cer"
if errorlevel 1 exit /b %ERRORLEVEL%
call :run certutil.exe -addstore -f TrustedPublisher "%STAGE%certs\OEM_Test_Cert_2017.cer"
if errorlevel 1 exit /b %ERRORLEVEL%

call :run "%STAGE%tools\infverif.exe" /w /v "%STAGE%package\AppleNvme.inf"
if errorlevel 1 exit /b %ERRORLEVEL%
call :run "%STAGE%tools\signtool.exe" verify /v /kp "%STAGE%package\AppleNvme.sys"
if errorlevel 1 exit /b %ERRORLEVEL%
call :run "%STAGE%tools\signtool.exe" verify /v /kp /c "%STAGE%package\AppleNvme.cat" "%STAGE%package\AppleNvme.sys"
if errorlevel 1 exit /b %ERRORLEVEL%

call :run pnputil.exe /add-driver "%STAGE%package\AppleNvme.inf" /install
if errorlevel 1 exit /b %ERRORLEVEL%
call :run pnputil.exe /scan-devices
if errorlevel 1 exit /b %ERRORLEVEL%

copy /y "%STAGE%package\AppleNvme.cat" "%MEDIA%results\AppleNvme.cat" >nul
certutil.exe -hashfile "%STAGE%package\AppleNvme.sys" SHA256 >"%MEDIA%results\AppleNvme-sys-sha256.txt"
certutil.exe -hashfile "%STAGE%package\AppleNvme.cat" SHA256 >"%MEDIA%results\AppleNvme-cat-sha256.txt"
echo Apple ANS/NVMe package verified and staged successfully.
echo Reboot is required after enabling test signing or changing a boot-start driver.
exit /b 0
