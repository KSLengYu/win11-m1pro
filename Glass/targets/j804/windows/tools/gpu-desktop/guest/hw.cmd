@echo off
rem SPDX-License-Identifier: MIT
rem C:\g6w\hw.cmd (J804, the Winlogon shell of the hw image): the logon marker, Explorer and a
rem present load. The GPU steps run at boot as SYSTEM in hw0.cmd (g6hrun).
setlocal EnableExtensions EnableDelayedExpansion
set L=C:\g6w\log
mkdir %L% 2>nul
set LOG=C:\g6x\g18\g6hlog.exe
echo G6H-SHELL logon reached (user shell up) > %L%\shell.txt
%LOG% %L%\shell.txt G6H
reg query "HKCU\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize" /v EnableTransparency > %L%\fx.txt 2>&1
reg query "HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\VisualEffects" /v VisualFXSetting >> %L%\fx.txt 2>&1
reg query "HKCU\Control Panel\Desktop" /v UserPreferencesMask >> %L%\fx.txt 2>&1
start "" explorer.exe
ping -n 45 127.0.0.1 > nul
if exist C:\g6w\g6anim.exe start "" C:\g6w\g6anim.exe
rem window activity for the panel check (g6win waits for zink.on + 90 s; seconds from C:\g6w\win.sec)
set WINSEC=300
if exist C:\g6w\win.sec set /p WINSEC=<C:\g6w\win.sec
if exist C:\g6w\g6win.exe start "" C:\g6w\g6win.exe !WINSEC!
echo G6H-SHELL explorer and g6anim started > %L%\shell.txt
%LOG% %L%\shell.txt G6H
rem the windowed d3d11tri runs here, in the user's session (session 0 has no DWM), once hw0.cmd's
rem offscreen runs are done (C:\g6w\log\triw.go): softpipe first, then zink on hk; hw0.cmd logs them
for /l %%i in (1,1,240) do (
  if exist %L%\triw.go goto :triw
  ping -n 6 127.0.0.1 > nul
)
goto :eof
:triw
cd /d %L%
C:\g6x\g18\d3d11tri.exe --hw --window --frames 120 --out %L%\triwu-sw.bmp > %L%\triwu-sw.txt 2>&1
echo G6H-STEP d3d11tri-window session 1 softpipe rc=!ERRORLEVEL! >> %L%\triwu-sw.txt
set GALLIUM_DRIVER=zink
set ZINK_VULKAN_ICD=C:\g6x\g18\vulkan_asahi.dll
set G18UMD_LOG=%L%\umd-triwu.log
C:\g6x\g18\d3d11tri.exe --hw --window --frames 300 --out %L%\triwu-zk.bmp > %L%\triwu-zk.txt 2>&1
echo G6H-STEP d3d11tri-window session 1 zink rc=!ERRORLEVEL! >> %L%\triwu-zk.txt
set GALLIUM_DRIVER=
set ZINK_VULKAN_ICD=
set G18UMD_LOG=
echo done > %L%\triwu.done
