@echo off
rem SPDX-License-Identifier: MIT
rem inspect.cmd (payload \job.cmd): after the self-test boot, copy what the
rem host needs to judge it: the NTAS2040 and HID enum keys (with the
rem driver's Device Parameters counters), the m6input service key and the
rem PnP install logs. Read only towards the target. Last log line:
rem M6INSPECT-OK / M6INSPECT-FAIL.
setlocal enableextensions enabledelayedexpansion
set P=%1
set LOG=%P%\out\inspect.log
set C=%P%\common.cmd
set O=%P%\out
mkdir %O% 2>nul
call %C% :log M6INSPECT-BEGIN
call %C% :findwin
if not "%WCOUNT%"=="1" (call %C% :log M6INSPECT-FAIL windows-volumes:%WCOUNT% & exit /b 1)
reg load HKLM\M6SYS %W%\Windows\System32\config\SYSTEM > %O%\inspect-reg.txt 2>&1 || (call %C% :log M6INSPECT-FAIL reg-load & exit /b 1)
reg query HKLM\M6SYS\Select > %O%\select.txt 2>&1
for %%s in (ControlSet001 ControlSet002) do (
  reg query HKLM\M6SYS\%%s\Enum\ACPI\NTAS2040 /s > %O%\%%s-enum-acpi.txt 2>&1
  reg query "HKLM\M6SYS\%%s\Enum\HID" /s /f "VID_1209" /k > %O%\%%s-hid-keys.txt 2>&1
  for %%c in (Col01 Col02 Col03 Col04) do reg query "HKLM\M6SYS\%%s\Enum\HID\VID_1209&PID_0001&%%c" /s > %O%\%%s-hid-%%c.txt 2>&1
  rem hidclass may name the children after the ACPI parent (HID\NTAS2040&Col0N), not VID/PID: dump all of Enum\HID
  reg query HKLM\M6SYS\%%s\Enum\HID /s > %O%\%%s-enum-hid.txt 2>&1
  reg query HKLM\M6SYS\%%s\Services\m6input /s > %O%\%%s-service.txt 2>&1
)
reg unload HKLM\M6SYS >> %O%\inspect-reg.txt 2>&1
copy /y %W%\Windows\INF\setupapi.dev.log %O%\ >nul 2>&1
copy /y %W%\Windows\INF\setupapi.offline.log %O%\ >nul 2>&1
call %C% :log M6INSPECT-OK
exit /b 0
