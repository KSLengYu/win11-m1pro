@echo off
rem SPDX-License-Identifier: MIT
rem C:\g6w\mon.cmd (Run key, the autologon user): display adapters, DWM and extras every 30 s.
set L=C:\g6w\log\mon.txt
echo ==== start %date% %time% >> %L%
if exist C:\g6w\extra.cmd start "" /min cmd /c C:\g6w\extra.cmd
for /l %%i in (1,1,40) do (
  echo ==== %%i %time% >> %L%
  pnputil /enum-devices /class Display /drivers >> %L% 2>&1
  tasklist /fi "imagename eq dwm.exe" >> %L% 2>&1
  if %%i==4 dxdiag /t C:\g6w\log\dxdiag.txt
  ping -n 31 127.0.0.1 > nul
)
