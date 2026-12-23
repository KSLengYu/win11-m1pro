@echo off
rem SPDX-License-Identifier: MIT
setlocal EnableDelayedExpansion
rem C:\g6d\sys.cmd (LocalSystem, session 0): stop + decode the DxgKrnl autologger after logon, then log
rem dwm/explorer processes every 30 s.
set L=C:\g6d\log\sys.txt
if exist C:\g6d\log\sys.started exit /b 0
echo started > C:\g6d\log\sys.started
echo ==== start %date% %time% >> %L%
if exist C:\g6d\extra-sys.cmd call C:\g6d\extra-sys.cmd
ping -n 241 127.0.0.1 > nul
echo ==== etw stop %time% >> %L%
logman stop G6DDXG -ets >> %L% 2>&1
tracerpt C:\g6d\log\dxg.etl -o C:\g6d\log\dxg.xml -of XML -y > C:\g6d\log\tracerpt.txt 2>&1
findstr /i /c:"returning" /c:"fail" /c:"invalid" /c:"violation" C:\g6d\log\dxg.xml > C:\g6d\log\dxg-err.txt 2>&1
tar -czf C:\g6d\log\dxg-xml.tgz -C C:\g6d\log dxg.xml >> %L% 2>&1
del C:\g6d\log\dxg.xml
echo ==== etw done %time% >> %L%
for /l %%i in (1,1,60) do (
  echo ==== %%i !time! >> %L%
  tasklist /fi "imagename eq dwm.exe" /fo csv /nh >> %L% 2>&1
  tasklist /fi "imagename eq explorer.exe" /fo csv /nh >> %L% 2>&1
  tasklist /fi "imagename eq WerFault.exe" /fo csv /nh >> %L% 2>&1
  ping -n 31 127.0.0.1 > nul
)
