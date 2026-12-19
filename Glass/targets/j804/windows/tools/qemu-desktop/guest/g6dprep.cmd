@echo off
rem SPDX-License-Identifier: MIT
rem g6dprep.cmd (payload \job.cmd, WinRE, THROWAWAY overlay): DISM /Add-Driver g18wddm full + the
rem g18d3d10 UMD, C:\g6u (UMD trace switch, world-writable out\), C:\g6d (SYSTEM monitor), the DxgKrnl ETW
rem autologger and the g6dsys service. The shell stays Explorer.
setlocal EnableExtensions EnableDelayedExpansion
set P=%1
set O=%P%\out
set LOG=%O%\prep.log
mkdir %O% 2>nul
call :log G6DPREP-BEGIN
set W=
set WCOUNT=0
for %%d in (C D E F G H I J K L M N O Q R S T U V W Y Z) do if exist %%d:\Windows\System32\config\SYSTEM (set W=%%d:& set /a WCOUNT+=1)
if not "!WCOUNT!"=="1" (call :log G6DPREP-FAIL windows-volumes:!WCOUNT!& exit /b 1)
dism /English /Image:!W!\ /Add-Driver /Driver:%P%\pkg\g18wddm.inf /ForceUnsigned /LogPath:%O%\dism-add.log > %O%\dism-add.txt 2>&1
set RC=!ERRORLEVEL!
call :log dism-add rc:!RC!
if not "!RC!"=="0" (call :log G6DPREP-FAIL dism-add& exit /b 1)
rmdir /s /q !W!\g6d 2>nul
mkdir !W!\g6d
xcopy /e /i /y %P%\g6d !W!\g6d >> %LOG% 2>&1
mkdir !W!\g6d\log 2>nul
mkdir !W!\g6w 2>nul
mkdir !W!\g6w\log 2>nul
icacls !W!\g6w\log /grant *S-1-1-0:(OI)(CI)F >> %LOG% 2>&1
rmdir /s /q !W!\g6u 2>nul
mkdir !W!\g6u
xcopy /e /i /y %P%\g6u !W!\g6u >> %LOG% 2>&1
mkdir !W!\g6u\out 2>nul
icacls !W!\g6u\out /grant *S-1-1-0:(OI)(CI)F >> %LOG% 2>&1
call :log icacls rc:!ERRORLEVEL!
reg load HKLM\G6SYS !W!\Windows\System32\config\SYSTEM >> %O%\reg.txt 2>&1 || (call :log G6DPREP-FAIL load-system& exit /b 1)
set A=HKLM\G6SYS\ControlSet001\Control\WMI\Autologger\G6DDXG
reg add !A! /v Start /t REG_DWORD /d 1 /f >> %O%\reg.txt 2>&1
reg add !A! /v Guid /t REG_SZ /d {6a6f7b1e-1d0c-4d3e-9a51-0c0e5d7b6a02} /f >> %O%\reg.txt 2>&1
reg add !A! /v FileName /t REG_SZ /d C:\g6d\log\dxg.etl /f >> %O%\reg.txt 2>&1
reg add !A! /v BufferSize /t REG_DWORD /d 64 /f >> %O%\reg.txt 2>&1
reg add !A! /v MaximumBuffers /t REG_DWORD /d 128 /f >> %O%\reg.txt 2>&1
reg add !A! /v MaxFileSize /t REG_DWORD /d 256 /f >> %O%\reg.txt 2>&1
reg add !A!\{802ec45a-1e99-4b83-9920-87c98277ba9d} /v Enabled /t REG_DWORD /d 1 /f >> %O%\reg.txt 2>&1
reg add !A!\{802ec45a-1e99-4b83-9920-87c98277ba9d} /v EnableLevel /t REG_DWORD /d 5 /f >> %O%\reg.txt 2>&1
reg add !A!\{802ec45a-1e99-4b83-9920-87c98277ba9d} /v MatchAnyKeyword /t REG_QWORD /d 0xffffffffffffffff /f >> %O%\reg.txt 2>&1
set S=HKLM\G6SYS\ControlSet001\Services\g6dsys
reg add !S! /v Type /t REG_DWORD /d 16 /f >> %O%\reg.txt 2>&1
reg add !S! /v Start /t REG_DWORD /d 2 /f >> %O%\reg.txt 2>&1
reg add !S! /v ErrorControl /t REG_DWORD /d 0 /f >> %O%\reg.txt 2>&1
reg add !S! /v ImagePath /t REG_EXPAND_SZ /d "C:\Windows\System32\cmd.exe /c C:\g6d\svc.cmd" /f >> %O%\reg.txt 2>&1
reg add !S! /v ObjectName /t REG_SZ /d LocalSystem /f >> %O%\reg.txt 2>&1
set RC=!ERRORLEVEL!
reg unload HKLM\G6SYS >> %O%\reg.txt 2>&1
if not "!RC!"=="0" (call :log G6DPREP-FAIL service& exit /b 1)
reg load HKLM\G6SW !W!\Windows\System32\config\SOFTWARE >> %O%\reg.txt 2>&1 || (call :log G6DPREP-FAIL load-software& exit /b 1)
rem an Explorer window after logon (the shell runs the Run key)
reg add "HKLM\G6SW\Microsoft\Windows\CurrentVersion\Run" /v g6dwin /t REG_SZ /d "explorer.exe C:\g6d" /f >> %O%\reg.txt 2>&1
set RC=!ERRORLEVEL!
rem a DwmFlush-paced moving bar (g6anim: DWM timing once a second in C:\g6w\log\anim.txt)
if exist !W!\g6d\g6anim.exe reg add "HKLM\G6SW\Microsoft\Windows\CurrentVersion\Run" /v g6danim /t REG_SZ /d "cmd.exe /c ping -n 90 127.0.0.1 > nul & start C:\g6d\g6anim.exe" /f >> %O%\reg.txt 2>&1
reg unload HKLM\G6SW >> %O%\reg.txt 2>&1
if not "!RC!"=="0" (call :log G6DPREP-FAIL run-key& exit /b 1)
call :log G6DPREP-OK
exit /b 0
:log
echo %*
>>"%LOG%" echo %*
goto :eof
