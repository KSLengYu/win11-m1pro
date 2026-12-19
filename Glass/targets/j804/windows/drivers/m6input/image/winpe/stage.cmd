@echo off
rem SPDX-License-Identifier: MIT
rem stage.cmd (payload \job.cmd for the "stage" job): add m6input to the
rem offline Windows on the target disk and turn on BCD testsigning.
rem Writes \out\stage.log on the payload; the last line is M6STAGE-OK or
rem M6STAGE-FAIL <reason>.
setlocal enableextensions enabledelayedexpansion
set P=%1
set LOG=%P%\out\stage.log
set C=%P%\common.cmd
mkdir %P%\out 2>nul
call %C% :log M6STAGE-BEGIN
call %C% :findwin
if not "%WCOUNT%"=="1" (call %C% :log M6STAGE-FAIL windows-volumes:%WCOUNT% & exit /b 1)
call %C% :log windows-volume %W%

rem The ESP is partition 1 of the disk holding %W% (checked on the host
rem before the run). Find that disk with diskpart and give the ESP S:.
(echo select volume %W:~0,1%& echo detail volume) > X:\m6dp1.txt
diskpart /s X:\m6dp1.txt > %P%\out\diskpart-detail.txt
set DISK=
rem This WinPE has no findstr.exe (find.exe only): parse the "* Disk N" line in cmd.
for /f "usebackq tokens=1-3" %%a in ("%P%\out\diskpart-detail.txt") do if "%%a"=="*" if /i "%%b"=="Disk" set DISK=%%c
if "%DISK%"=="" (call %C% :log M6STAGE-FAIL no-disk-for-%W% & exit /b 1)
(echo select disk %DISK%& echo select partition 1& echo assign letter=S) > X:\m6dp2.txt
diskpart /s X:\m6dp2.txt > %P%\out\diskpart-assign.txt
if not exist S:\EFI\Microsoft\Boot\BCD (call %C% :log M6STAGE-FAIL no-BCD-on-disk-%DISK%-partition-1 & exit /b 1)
call %C% :log esp S: disk %DISK%

dism /English /Image:%W%\ /Add-Driver /Driver:%P%\pkg\m6input.inf /ForceUnsigned /LogPath:%P%\out\dism-add.log > %P%\out\dism-add.txt 2>&1
set RC=%ERRORLEVEL%
call %C% :log dism-add-driver rc:%RC%
if not "%RC%"=="0" (call %C% :log M6STAGE-FAIL dism-add-driver & exit /b 1)
dism /English /Image:%W%\ /Get-Drivers /Format:Table > %P%\out\dism-drivers.txt 2>&1
type %P%\out\dism-drivers.txt | find /i "m6input.inf" >nul || (call %C% :log M6STAGE-FAIL driver-not-listed & exit /b 1)

bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} testsigning on > %P%\out\bcdedit-set.txt 2>&1
set RC=%ERRORLEVEL%
call %C% :log bcdedit-testsigning rc:%RC%
if not "%RC%"=="0" (call %C% :log M6STAGE-FAIL bcdedit & exit /b 1)
bcdedit /store S:\EFI\Microsoft\Boot\BCD /enum {default} /v > %P%\out\bcd-default.txt 2>&1
type %P%\out\bcd-default.txt | find /i "testsigning" | find /i "Yes" >nul || (call %C% :log M6STAGE-FAIL testsigning-not-set & exit /b 1)

if exist %P%\pkg\m6input-cert.reg (
  reg load HKLM\M6SW %W%\Windows\System32\config\SOFTWARE > %P%\out\cert.txt 2>&1
  reg import %P%\pkg\m6input-cert.reg >> %P%\out\cert.txt 2>&1
  set RC=!ERRORLEVEL!
  reg unload HKLM\M6SW >> %P%\out\cert.txt 2>&1
  call %C% :log cert-import rc:!RC!
  if not "!RC!"=="0" (call %C% :log M6STAGE-FAIL cert-import & exit /b 1)
)
(echo select volume S& echo remove letter=S) > X:\m6dp3.txt
diskpart /s X:\m6dp3.txt >nul
call %C% :log M6STAGE-OK
exit /b 0
