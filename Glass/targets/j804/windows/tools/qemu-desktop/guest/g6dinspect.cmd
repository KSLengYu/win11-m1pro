@echo off
rem SPDX-License-Identifier: MIT
rem g6dinspect.cmd (payload \job.cmd, WinRE): C:\g6d\log, C:\g6u\out, event logs, WER, display keys.
setlocal EnableExtensions EnableDelayedExpansion
set P=%1
set O=%P%\out
set LOG=%O%\inspect.log
mkdir %O% 2>nul
set W=
for %%d in (C D E F G H I J K L M N O Q R S T U V W Y Z) do if exist %%d:\Windows\System32\config\SYSTEM set W=%%d:
mkdir %O%\g6d
mkdir %O%\g6u
xcopy /y /q /s !W!\g6d\log\*.* %O%\g6d\ > nul 2>&1
xcopy /y /q /s !W!\g6u\out\*.* %O%\g6u\ > nul 2>&1
copy /y !W!\g6w\log\anim.txt %O%\g6d\ > nul 2>&1
copy /y !W!\Windows\INF\setupapi.dev.log %O%\ >nul 2>&1
wevtutil qe !W!\Windows\System32\winevt\Logs\System.evtx /lf:true /f:text /rd:true /c:300 > %O%\system-events.txt 2>&1
wevtutil qe !W!\Windows\System32\winevt\Logs\Application.evtx /lf:true /f:text /rd:true /c:300 > %O%\application-events.txt 2>&1
for %%f in (!W!\Windows\System32\winevt\Logs\Microsoft-Windows-DxgKrnl*.evtx) do wevtutil qe "%%f" /lf:true /f:text /rd:true /c:200 >> %O%\dxgkrnl-events.txt 2>&1
for %%f in (!W!\Windows\System32\winevt\Logs\Microsoft-Windows-Dwm*.evtx) do wevtutil qe "%%f" /lf:true /f:text /rd:true /c:200 >> %O%\dwm-events.txt 2>&1
dir /s /b !W!\ProgramData\Microsoft\Windows\WER\ReportArchive > %O%\wer.txt 2>&1
dir /s /b !W!\ProgramData\Microsoft\Windows\WER\ReportQueue >> %O%\wer.txt 2>&1
mkdir %O%\wer 2>nul
for /d %%d in (!W!\ProgramData\Microsoft\Windows\WER\ReportArchive\* !W!\ProgramData\Microsoft\Windows\WER\ReportQueue\*) do copy /y "%%d\Report.wer" "%O%\wer\%%~nxd.wer" >nul 2>&1
reg load HKLM\G6SYS !W!\Windows\System32\config\SYSTEM > %O%\reg.txt 2>&1
reg query HKLM\G6SYS\ControlSet001\Enum\ACPI\AGHN0002 /s > %O%\enum-aghn0002.txt 2>&1
reg unload HKLM\G6SYS >> %O%\reg.txt 2>&1
call :log G6DINSPECT-OK
exit /b 0
:log
echo %*
>>"%LOG%" echo %*
goto :eof
