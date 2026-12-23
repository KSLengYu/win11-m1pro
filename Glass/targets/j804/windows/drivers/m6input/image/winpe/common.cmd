@echo off
rem SPDX-License-Identifier: MIT
rem common.cmd: helpers shared by the job scripts (called, never run alone).
rem   call common.cmd :findwin   -> sets W (e.g. C:) to the one volume with
rem                                 \Windows\System32\config\SYSTEM, else fails
rem   call common.cmd :log text  -> appends to %LOG% and echoes
goto %1
:log
shift
echo %1 %2 %3 %4 %5 %6 %7 %8 %9
>>"%LOG%" echo %1 %2 %3 %4 %5 %6 %7 %8 %9
goto :eof
:findwin
set W=
set WCOUNT=0
for %%d in (C D E F G H I J K L M N O Q R S T U V W Y Z) do if exist %%d:\Windows\System32\config\SYSTEM (set W=%%d:& set /a WCOUNT+=1)
goto :eof
