@echo off
rem SPDX-License-Identifier: MIT
rem selftest-prep.cmd (payload \job.cmd): set the m6input self-test switch
rem HKLM\SYSTEM\<every ControlSet>\Control\M6Input\SelfTest = 1 in the
rem offline SYSTEM hive. Only ever run against the throwaway self-test
rem overlay. Last log line: M6PREP-OK / M6PREP-FAIL.
setlocal enableextensions enabledelayedexpansion
set P=%1
set LOG=%P%\out\prep.log
set C=%P%\common.cmd
mkdir %P%\out 2>nul
call %C% :log M6PREP-BEGIN
call %C% :findwin
if not "%WCOUNT%"=="1" (call %C% :log M6PREP-FAIL windows-volumes:%WCOUNT% & exit /b 1)
reg load HKLM\M6SYS %W%\Windows\System32\config\SYSTEM > %P%\out\prep-reg.txt 2>&1 || (call %C% :log M6PREP-FAIL reg-load & exit /b 1)
set N=0
for %%s in (ControlSet001 ControlSet002 ControlSet003) do (
  reg query HKLM\M6SYS\%%s\Control >nul 2>&1 && (
    reg add HKLM\M6SYS\%%s\Control\M6Input /v SelfTest /t REG_DWORD /d 1 /f >> %P%\out\prep-reg.txt 2>&1 && set /a N+=1
  )
)
reg unload HKLM\M6SYS >> %P%\out\prep-reg.txt 2>&1
if "%N%"=="0" (call %C% :log M6PREP-FAIL no-controlset & exit /b 1)
call %C% :log controlsets-set %N%
call %C% :log M6PREP-OK
exit /b 0
