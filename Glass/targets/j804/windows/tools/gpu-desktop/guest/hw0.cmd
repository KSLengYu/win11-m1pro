@echo off
rem SPDX-License-Identifier: MIT
rem C:\g6w\hw0.cmd (J804): started at boot as SYSTEM by the g6hrun service entry (cmd /c start /b,
rem so no logon is needed; the full-KMD runs never reached the Winlogon shell). The render node through the WDDM
rem adapter's upper filter (g18win), START (g18replay --go-live --live-control), vkrender on the G18, then
rem the D3D11 UMD with zink on hk (d3d11tri --hw), then DWM restarted onto zink (C:\g6w\zink.on: the UMD
rem picks zink only once the node is live), Explorer and a present load. Results go to the serial through
rem g6hlog (paced: first and last 24 lines per file). AGX_WIN_CALLSTATS=60: per-command render-node call
rem times every 60 SUBMITs.
setlocal EnableExtensions EnableDelayedExpansion
set L=C:\g6w\log
mkdir %L% 2>nul
del /q C:\g6w\zink.on 2>nul
del /q C:\g6w\zink.off 2>nul
set LOG=C:\g6x\g18\g6hlog.exe
subst X: C:\g6x
rem wait for \\.\G18Win0 (g6hlog exits 3 while it cannot open it), at most 10 min
echo G6H-STEP hw0 (SYSTEM, boot) up > %L%\steps0.txt
for /l %%i in (1,1,120) do (
  %LOG% %L%\steps0.txt G6H
  if !ERRORLEVEL!==0 goto :node
  ping -n 6 127.0.0.1 > nul
)
:node
ping -n 20 127.0.0.1 > nul
pnputil /enum-devices /class Display /drivers /services > %L%\pnp.txt 2>&1
%LOG% %L%\pnp.txt G6H-PNP
cd /d X:\g18
echo G6H-STEP start > %L%\steps.txt
X:\g18\g18replay.exe --go-live --live-control --no-window > %L%\replay.txt 2>&1
echo G6H-STEP g18replay rc=!ERRORLEVEL! >> %L%\steps.txt
%LOG% %L%\replay.txt G6H-REPLAY
%LOG% %L%\steps.txt G6H
set MESA_SHADER_CACHE_DISABLE=true
set AGX_WIN_CALLSTATS=60
set VKRENDER_SUBMITS=300
rem an OPTIMAL-tiled run (copy to a buffer) with the step 5 variants (vertex buffer, varying, BGRA:
rem what zink's D3D11 triangle needs and the plain triangle does not), then the default linear run (async
rem render SUBMITs) with the variants and the timed submits
set VKRENDER_VARIANTS=1
set VKRENDER_OPTIMAL=1
set VKRENDER_SUBMITS=0
X:\g18\vkrender.exe > %L%\vkr0.txt 2>&1
echo G6H-STEP vkrender-optimal rc=!ERRORLEVEL! >> %L%\vkr0.txt
%LOG% %L%\vkr0.txt G6H-VKR0
set VKRENDER_OPTIMAL=
set VKRENDER_SUBMITS=300
X:\g18\vkrender.exe > %L%\vkr.txt 2>&1
echo G6H-STEP vkrender rc=!ERRORLEVEL! >> %L%\vkr.txt
%LOG% %L%\vkr.txt G6H-VKR
rem every step 5 VARIANT line of both runs (ZL, VBCOPY, ...), paced (g6hlog's head/tail cut them before)
findstr /c:"VARIANT" %L%\vkr0.txt %L%\vkr.txt > %L%\vkvar.txt 2>&1
%LOG% %L%\vkvar.txt G6H-VKVAR slow
set VKRENDER_VARIANTS=
set GALLIUM_DRIVER=zink
set ZINK_VULKAN_ICD=X:\g18\vulkan_asahi.dll
set G18UMD_LOG=%L%\umd-tri.log
X:\g18\d3d11tri.exe --hw > %L%\tri.txt 2>&1
set TRIRC=!ERRORLEVEL!
echo G6H-STEP d3d11tri-zink rc=!TRIRC! >> %L%\tri.txt
%LOG% %L%\tri.txt G6H-TRI
%LOG% %L%\umd-tri.log G6H-UMD
del /q %L%\umd-tri.log 2>nul
X:\g18\d3d11tri.exe --hw --window > %L%\triw.txt 2>&1
echo G6H-STEP d3d11tri-zink-window rc=!ERRORLEVEL! >> %L%\triw.txt
%LOG% %L%\triw.txt G6H-TRIW
rem session 0 (this SYSTEM service) has no DWM, so a windowed swap chain cannot exist here
rem (0x887a0022 on softpipe too). hw.cmd (the user shell, session 1) runs the windowed d3d11tri on
rem softpipe and on zink once triw.go exists; at most 5 min for its triwu.done
del /q %L%\triwu.done 2>nul
echo go > %L%\triw.go
for /l %%i in (1,1,60) do (
  if exist %L%\triwu.done goto :triwu
  ping -n 6 127.0.0.1 > nul
)
:triwu
%LOG% %L%\fx.txt G6H-FX
findstr /c:"CreateSwapChain" /c:"presented" /c:"offscreen" /c:"RESULT" /c:"G6H-STEP" %L%\triwu-sw.txt %L%\triwu-zk.txt > %L%\triwu-key.txt 2>&1
%LOG% %L%\triwu-key.txt G6H-TRIWU-KEY slow
%LOG% %L%\triwu-sw.txt G6H-TRIWU-SW
%LOG% %L%\triwu-zk.txt G6H-TRIWU-ZK
%LOG% %L%\umd-triwu.log G6H-UMDW
findstr /c:"zc" /c:"LockCb" %L%\umd-triwu.log > %L%\umdw-zc.txt 2>&1
%LOG% %L%\umdw-zc.txt G6H-UMDW-ZC slow
set GALLIUM_DRIVER=
set ZINK_VULKAN_ICD=
set G18UMD_LOG=
set AGX_WIN_CALLSTATS=
rem DWM goes onto zink only when d3d11tri passed on zink (a failing zink DWM restarts in a loop and
rem every restart costs a render-node VM)
if not "!TRIRC!"=="0" (
  echo G6H-STEP dwm stays on softpipe: d3d11tri-zink rc=!TRIRC! > %L%\steps.txt
  %LOG% %L%\steps.txt G6H
  goto :watch
)
rem with transparency, animations and visual effects off (g6hprep lowfx). DWM moves onto zink; 60 s later the newest application errors (a crashing DWM shows here)
mkdir C:\g6u\out 2>nul
echo 1 > C:\g6w\stderr.on
echo 1 > C:\g6w\zink.on
rem the new DWM's UMD trace (C:\g6u\out\umd-dwm.exe-<pid>.log), its zero-copy lines go to the serial below
if exist C:\g6w\dwmtrace.on echo 1 > C:\g6u\umdlog.on
echo G6H-STEP dwm restart onto zink (zink.on) > %L%\steps.txt
%LOG% %L%\steps.txt G6H
taskkill /f /im dwm.exe > nul 2>&1
ping -n 61 127.0.0.1 > nul
wevtutil qe Application /c:3 /rd:true /f:text /q:"*[System[(Level=1 or Level=2)]]" > %L%\apperr.txt 2>&1
findstr /c:"Date:" /c:"Faulting application name" /c:"Faulting module name" /c:"Exception code" /c:"Fault offset" %L%\apperr.txt > %L%\apperrs.txt
%LOG% %L%\apperrs.txt G6H-APPERR
rem the stderr of the newest DWMs (UMD with C:\g6w\stderr.on: Mesa messages, assert text)
set ERRN=0
for /f "delims=" %%f in ('dir /b /o-d C:\g6u\out\stderr-dwm*.txt 2^>nul') do (
  set /a ERRN+=1
  if !ERRN! LEQ 2 %LOG% "C:\g6u\out\%%f" G6H-DWMERR
)
rem the trace stays on, so a restarted DWM is profiled too
set ERRN=0
for /f "delims=" %%f in ('dir /b /o-d C:\g6u\out\umd-dwm*.log 2^>nul') do (
  set /a ERRN+=1
  if !ERRN! LEQ 1 (
    findstr /c:"zc" /c:"LockCb" "C:\g6u\out\%%f" > %L%\dwm-zc.txt 2>&1
    %LOG% %L%\dwm-zc.txt G6H-DWM-ZC slow
    findstr /c:"PresentCb" /c:"UmdBlt" /c:"UmdFlip" /c:"primary:" /c:"OpenResource" /c:"SetDisplayMode" "C:\g6u\out\%%f" > %L%\dwm-pr.txt 2>&1
    %LOG% %L%\dwm-pr.txt G6H-DWM-PR
  )
)
tasklist /fi "imagename eq dwm.exe" > %L%\dwm.txt 2>&1
%LOG% %L%\dwm.txt G6H-DWM
:watch
rem g6anim's per-second DWM composition timing (C:\g6w\log\anim.txt) goes to the serial as it grows:
rem every 30 s the lines added since the last pass (at most 30), with the session process list every 4th pass
set ANIMN=0
set PERFN=0
set CSN=0
set HKN=0
set DWMN0=
for /l %%i in (1,1,60) do (
  rem a DWM restart (a new stderr-dwm file) turns the UMD's async flips off for the next DWM
  set DWMN=0
  for /f %%c in ('dir /b C:\g6u\out\stderr-dwm*.txt 2^>nul ^| find /c /v ""') do set DWMN=%%c
  if not defined DWMN0 set DWMN0=!DWMN!
  if !DWMN! GTR !DWMN0! if not exist C:\g6u\asyncflip.off (
    echo 1 > C:\g6u\asyncflip.off
    echo G6H-STEP dwm restarted: asyncflip.off for the next DWM > %L%\steps.txt
    %LOG% %L%\steps.txt G6H
  )
  rem an A/B inside the run: from pass 20 (about 10 min after DWM moved onto zink) RotateResourceIdentities is a
  rem no-op when C:\g6w\rotate.ab exists (C:\g6w\rotate.noop, read by the UMD at every call)
  if %%i==20 if exist C:\g6w\rotate.ab (
    echo 1 > C:\g6w\rotate.noop
    echo G6H-STEP rotate.noop on from pass 20 > %L%\steps.txt
    %LOG% %L%\steps.txt G6H
  )
  set HKF=
  for /f "delims=" %%f in ('dir /b /o-d C:\g6u\out\hkanat-*.txt 2^>nul') do if not defined HKF set HKF=%%f
  if defined HKF (
    set HC=0
    for /f %%c in ('find /c /v "" ^< "C:\g6u\out\!HKF!"') do set HC=%%c
    if !HC! LSS !HKN! set HKN=0
    set /a HS=!HC!-40
    if !HS! LSS !HKN! set HS=!HKN!
    more +!HS! "C:\g6u\out\!HKF!" > %L%\hka-new.txt
    %LOG% %L%\hka-new.txt G6H-HKA all
    set HKN=!HC!
  )
  rem the newest DWM UMD trace's perf lines (per-frame profile, Perf.h) and hk's render-node call stats from
  rem its stderr (C:\g6w\callstats.on), the lines added since the last pass
  set DWMLOG=
  for /f "delims=" %%f in ('dir /b /o-d C:\g6u\out\umd-dwm*.log 2^>nul') do if not defined DWMLOG set DWMLOG=%%f
  if defined DWMLOG (
    findstr /c:"perf:" /c:"zc: perf" /c:"zc: pq stat" /c:"rotate:" "C:\g6u\out\!DWMLOG!" > %L%\perf-all.txt 2>nul
    set PC=0
    for /f %%c in ('find /c /v "" ^< %L%\perf-all.txt') do set PC=%%c
    if !PC! LSS !PERFN! set PERFN=0
    set /a PS=!PC!-150
    if !PS! LSS !PERFN! set PS=!PERFN!
    more +!PS! %L%\perf-all.txt > %L%\perf-new.txt
    %LOG% %L%\perf-new.txt G6H-PERF all
    set PERFN=!PC!
  )
  set DWMERR=
  for /f "delims=" %%f in ('dir /b /o-d C:\g6u\out\stderr-dwm*.txt 2^>nul') do if not defined DWMERR set DWMERR=%%f
  if defined DWMERR (
    findstr /c:"callstats" "C:\g6u\out\!DWMERR!" > %L%\cs-all.txt 2>nul
    set CC=0
    for /f %%c in ('find /c /v "" ^< %L%\cs-all.txt') do set CC=%%c
    if !CC! LSS !CSN! set CSN=0
    set /a CS=!CC!-12
    if !CS! LSS !CSN! set CS=!CSN!
    more +!CS! %L%\cs-all.txt > %L%\cs-new.txt
    %LOG% %L%\cs-new.txt G6H-CS all
    set CSN=!CC!
  )
  set /a SESSI=%%i %% 4
  if !SESSI!==1 (
    tasklist /nh /fi "session ge 1" > %L%\sess.txt 2>&1
    %LOG% %L%\sess.txt G6H-SESS
    wevtutil qe Application /c:2 /rd:true /f:text /q:"*[System[(Level=1 or Level=2) and TimeCreated[timediff(@SystemTime) <= 130000]]]" > %L%\apperr2.txt 2>&1
    findstr /c:"Date:" /c:"Faulting application name" /c:"Faulting module name" /c:"Exception code" /c:"Fault offset" %L%\apperr2.txt > %L%\apperrs2.txt
    %LOG% %L%\apperrs2.txt G6H-APPERR2
    dir /b /o-d C:\g6u\out\stderr-dwm*.txt C:\g6u\out\umd-dwm*.log > %L%\dwmfiles.txt 2>&1
    %LOG% %L%\dwmfiles.txt G6H-DWMFILES
    set ERRN=0
    for /f "delims=" %%f in ('dir /b /o-d C:\g6u\out\stderr-dwm*.txt 2^>nul') do (
      set /a ERRN+=1
      if !ERRN! LEQ 3 (
        findstr /i /c:"assert" /c:"error" /c:"fail" /c:"abort" /c:"lost" "C:\g6u\out\%%f" > %L%\dwmerr2.txt 2>nul
        %LOG% %L%\dwmerr2.txt G6H-DWMERR2
      )
    )
  )
  rem g6win's events (window activity, the final pose for the panel check)
  if exist %L%\win.txt (
    set WINC=0
    for /f %%c in ('find /c /v "" ^< %L%\win.txt') do set WINC=%%c
    if not defined WINN set WINN=0
    set /a WINS=!WINC!-30
    if !WINS! LSS !WINN! set WINS=!WINN!
    more +!WINS! %L%\win.txt > %L%\win-new.txt
    %LOG% %L%\win-new.txt G6H-WIN all
    set WINN=!WINC!
  )
  if exist %L%\anim.txt (
    set ANIMC=0
    for /f %%c in ('find /c /v "" ^< %L%\anim.txt') do set ANIMC=%%c
    set /a ANIMS=!ANIMC!-30
    if !ANIMS! LSS !ANIMN! set ANIMS=!ANIMN!
    more +!ANIMS! %L%\anim.txt > %L%\anim-new.txt
    %LOG% %L%\anim-new.txt G6H-ANIM all
    set ANIMN=!ANIMC!
  )
  ping -n 31 127.0.0.1 > nul
)
