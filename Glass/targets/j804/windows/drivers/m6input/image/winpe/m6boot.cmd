@echo off
rem SPDX-License-Identifier: MIT
rem m6boot.cmd: generic WinPE bootstrap for the m6input image jobs.
rem Lives in boot.wim (\Windows\System32). Waits for the payload volume
rem (FAT, file \M6INPKG.TAG), runs its \job.cmd, then powers off.
setlocal enableextensions
echo M6BOOT: wpeinit
wpeinit
set P=
set /a TRIES=0
:find
for %%d in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do if exist %%d:\M6INPKG.TAG set P=%%d:
if defined P goto found
set /a TRIES+=1
if %TRIES% GEQ 40 goto nopayload
ping -n 3 127.0.0.1 >nul
goto find
:nopayload
echo M6BOOT-NO-PAYLOAD: no volume with \M6INPKG.TAG after about 80 s
cmd /k
goto :eof
:found
echo M6BOOT: payload %P%
call %P%\job.cmd %P%
echo M6BOOT-JOB-DONE %ERRORLEVEL%
wpeutil shutdown
