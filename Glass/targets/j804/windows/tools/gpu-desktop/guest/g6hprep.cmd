@echo off
rem SPDX-License-Identifier: MIT
rem g6hprep.cmd (payload \job.cmd; WinRE under QEMU TCG) on an APFS clone of the base desktop image for
rem J804: a g18win (KMDF) package leaves the driver store, g18svc is disabled, the test-signed
rem g18wddm package (\pkg\, display-only or full + UMD) is added for ACPI\AGHN0001 (GPU0), C:\g6w (load and
rem extras) and its Run-key entry.
rem Last log line G6HPREP-OK or G6HPREP-FAIL <why>.
setlocal EnableExtensions EnableDelayedExpansion
set P=%1
set O=%P%\out
set LOG=%O%\prep.log
mkdir %O% 2>nul
call :log G6HPREP-BEGIN
set W=
set WCOUNT=0
for %%d in (C D E F G H I J K L M N O Q R S T U V W Y Z) do if exist %%d:\Windows\System32\config\SYSTEM (set W=%%d:& set /a WCOUNT+=1)
if not "!WCOUNT!"=="1" (call :log G6HPREP-FAIL windows-volumes:!WCOUNT!& exit /b 1)
dism /English /Image:!W!\ /Get-Drivers /Format:Table > %O%\dism-drivers-before.txt 2>&1
for /f "usebackq tokens=1,2 delims=| " %%a in ("%O%\dism-drivers-before.txt") do (
  if /i "%%b"=="g18win.inf" (
    call :log remove %%a g18win.inf
    dism /English /Image:!W!\ /Remove-Driver /Driver:%%a >> %O%\dism-remove.txt 2>&1
    call :log dism-remove %%a rc:!ERRORLEVEL!
  )
  if /i "%%b"=="g18wddm.inf" (
    call :log remove %%a g18wddm.inf
    dism /English /Image:!W!\ /Remove-Driver /Driver:%%a >> %O%\dism-remove.txt 2>&1
    call :log dism-remove %%a rc:!ERRORLEVEL!
  )
)
dism /English /Image:!W!\ /Add-Driver /Driver:%P%\pkg\g18wddm.inf /ForceUnsigned /LogPath:%O%\dism-add.log > %O%\dism-add.txt 2>&1
set RC=!ERRORLEVEL!
call :log dism-add rc:!RC!
if not "!RC!"=="0" (call :log G6HPREP-FAIL dism-add& exit /b 1)
dism /English /Image:!W!\ /Get-Drivers /Format:Table > %O%\dism-drivers.txt 2>&1
set N=0
for /f "usebackq tokens=1,2 delims=| " %%a in ("%O%\dism-drivers.txt") do if /i "%%b"=="g18win.inf" set /a N+=1
if not "!N!"=="0" (call :log G6HPREP-FAIL g18win-still-staged:!N!& exit /b 1)
mkdir !W!\g6w 2>nul
mkdir !W!\g6w\log 2>nul
xcopy /y /q %P%\g6w\*.* !W!\g6w\ > nul
if exist %P%\g6x\g18\g6hlog.exe (
  mkdir !W!\g6x 2>nul
  xcopy /y /e /i /q %P%\g6x !W!\g6x > nul
  call :log g6x-copied rc:!ERRORLEVEL!
)
reg load HKLM\G6SW !W!\Windows\System32\config\SOFTWARE > %O%\reg.txt 2>&1 || (call :log G6HPREP-FAIL load-software& exit /b 1)
reg add "HKLM\G6SW\Microsoft\Windows\CurrentVersion\Run" /v g6wmon /t REG_SZ /d "cmd.exe /c C:\g6w\mon.cmd" /f >> %O%\reg.txt 2>&1
set RC=!ERRORLEVEL!
if exist %P%\g6w\hw.cmd (
  reg add "HKLM\G6SW\Microsoft\Windows NT\CurrentVersion\Winlogon" /v Shell /t REG_SZ /d "cmd.exe /c C:\g6w\hw.cmd" /f >> %O%\reg.txt 2>&1
  call :log winlogon-shell-hw rc:!ERRORLEVEL!
)
set U=
for /f "tokens=1,2,*" %%a in ('reg query "HKLM\G6SW\Microsoft\Windows NT\CurrentVersion\Winlogon" /v DefaultUserName 2^>nul') do if /i "%%a"=="DefaultUserName" set U=%%c
if exist %P%\g6w\lowfx.on (
  reg add "HKLM\G6SW\Policies\Microsoft\Windows\DWM" /v DisallowAnimations /t REG_DWORD /d 1 /f >> %O%\reg.txt 2>&1
  call :log lowfx-policy rc:!ERRORLEVEL!
)
reg unload HKLM\G6SW >> %O%\reg.txt 2>&1
rem r6 lowfx: DWM's memory on the G18: transparency, animations and visual effects off (best performance),
rem no wallpaper, for the autologon user
if exist %P%\g6w\lowfx.on (
  if "!U!"=="" (call :log G6HPREP-FAIL lowfx-no-autologon-user& exit /b 1)
  reg load HKLM\G6USR "!W!\Users\!U!\NTUSER.DAT" >> %O%\reg.txt 2>&1 || (call :log G6HPREP-FAIL lowfx-load-user& exit /b 1)
  set UK=HKLM\G6USR
  reg add "!UK!\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize" /v EnableTransparency /t REG_DWORD /d 0 /f >> %O%\reg.txt 2>&1
  set RC1=!ERRORLEVEL!
  reg add "!UK!\Software\Microsoft\Windows\CurrentVersion\Explorer\VisualEffects" /v VisualFXSetting /t REG_DWORD /d 2 /f >> %O%\reg.txt 2>&1
  reg add "!UK!\Control Panel\Desktop" /v UserPreferencesMask /t REG_BINARY /d 9012038010000000 /f >> %O%\reg.txt 2>&1
  reg add "!UK!\Control Panel\Desktop" /v DragFullWindows /t REG_SZ /d 0 /f >> %O%\reg.txt 2>&1
  reg add "!UK!\Control Panel\Desktop" /v WallPaper /t REG_SZ /d "" /f >> %O%\reg.txt 2>&1
  reg add "!UK!\Control Panel\Colors" /v Background /t REG_SZ /d "0 0 0" /f >> %O%\reg.txt 2>&1
  reg add "!UK!\Control Panel\Desktop\WindowMetrics" /v MinAnimate /t REG_SZ /d 0 /f >> %O%\reg.txt 2>&1
  reg add "!UK!\Software\Microsoft\Windows\CurrentVersion\Explorer\Advanced" /v TaskbarAnimations /t REG_DWORD /d 0 /f >> %O%\reg.txt 2>&1
  reg add "!UK!\Software\Microsoft\Windows\CurrentVersion\Explorer\Advanced" /v ListviewAlphaSelect /t REG_DWORD /d 0 /f >> %O%\reg.txt 2>&1
  reg add "!UK!\Software\Microsoft\Windows\CurrentVersion\Explorer\Advanced" /v ListviewShadow /t REG_DWORD /d 0 /f >> %O%\reg.txt 2>&1
  reg add "!UK!\Software\Microsoft\Windows\DWM" /v EnableAeroPeek /t REG_DWORD /d 0 /f >> %O%\reg.txt 2>&1
  reg add "!UK!\Software\Microsoft\Windows\DWM" /v AlwaysHibernateThumbnails /t REG_DWORD /d 0 /f >> %O%\reg.txt 2>&1
  reg query "!UK!\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize" >> %O%\reg.txt 2>&1
  reg unload HKLM\G6USR >> %O%\reg.txt 2>&1
  call :log lowfx-user !U! rc:!RC1!
  if not "!RC1!"=="0" (call :log G6HPREP-FAIL lowfx-user& exit /b 1)
)
call :log run-key rc:!RC!
if not "!RC!"=="0" (call :log G6HPREP-FAIL run-key& exit /b 1)
reg load HKLM\G6SYS !W!\Windows\System32\config\SYSTEM >> %O%\reg.txt 2>&1 || (call :log G6HPREP-FAIL load-system& exit /b 1)
reg add HKLM\G6SYS\ControlSet001\Services\g18svc /v Start /t REG_DWORD /d 4 /f >> %O%\reg.txt 2>&1
set RC=!ERRORLEVEL!
reg query HKLM\G6SYS\ControlSet001\Services\g18svc >> %O%\reg.txt 2>&1
if exist %P%\g6w\hw0.cmd (
  reg add HKLM\G6SYS\ControlSet001\Services\g6hrun /v Type /t REG_DWORD /d 16 /f >> %O%\reg.txt 2>&1
  reg add HKLM\G6SYS\ControlSet001\Services\g6hrun /v Start /t REG_DWORD /d 2 /f >> %O%\reg.txt 2>&1
  reg add HKLM\G6SYS\ControlSet001\Services\g6hrun /v ErrorControl /t REG_DWORD /d 0 /f >> %O%\reg.txt 2>&1
  reg add HKLM\G6SYS\ControlSet001\Services\g6hrun /v ObjectName /t REG_SZ /d LocalSystem /f >> %O%\reg.txt 2>&1
  reg add HKLM\G6SYS\ControlSet001\Services\g6hrun /v ImagePath /t REG_EXPAND_SZ /d "%%SystemRoot%%\System32\cmd.exe /c start /b C:\g6w\hw0.cmd" /f >> %O%\reg.txt 2>&1
  call :log g6hrun-service rc:!ERRORLEVEL!
)
if exist %P%\g6w\dwmzink.on (
  reg add "HKLM\G6SYS\ControlSet001\Control\Session Manager\Environment" /v GALLIUM_DRIVER /t REG_SZ /d zink /f >> %O%\reg.txt 2>&1
  reg add "HKLM\G6SYS\ControlSet001\Control\Session Manager\Environment" /v ZINK_VULKAN_ICD /t REG_SZ /d C:\g6x\g18\vulkan_asahi.dll /f >> %O%\reg.txt 2>&1
  call :log dwm-zink-env rc:!ERRORLEVEL!
)
reg unload HKLM\G6SYS >> %O%\reg.txt 2>&1
call :log g18svc-disabled rc:!RC!
call :log G6HPREP-OK
exit /b 0

:log
echo %*
>>"%LOG%" echo %*
goto :eof
