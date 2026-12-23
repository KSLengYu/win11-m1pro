@echo off
setlocal EnableExtensions EnableDelayedExpansion

rem J414s/T6020 hardware is SART v3: the live ADT reports sart-version 3
rem (Mu UART: "AppleANS: ... legacy=0 sartv3"), matching Asahi's
rem apple,t6020-sart -> apple,t6000-sart (v3) mapping.  Mu's runtime SSDT
rem therefore publishes ACPI\NTAS2003 and Windows must bind the boot-start
rem AppleNvmeSart3 service.  NTAS2002/AppleNvmeSart2 is the SARTv2 contract
rem and only appears on t8103-class parts and the QEMU harness.

set "MEDIA=%~1"
if "%MEDIA%"=="" set "MEDIA=%~d0\"
set "OUT=%MEDIA%results\hardware"
if not exist "%OUT%" mkdir "%OUT%"

call :collect >"%OUT%\summary.log" 2>&1
set "RESULT=!ERRORLEVEL!"
echo !RESULT!>"%OUT%\validation.result"
type "%OUT%\summary.log"
exit /b !RESULT!

:collect
echo NT-for-ASi Apple ANS/NVMe M2 Pro hardware validation
echo This command performs discovery and read-only queries only.
ver
echo.

echo === ACPI controller PDO ===
pnputil.exe /enum-devices /instanceid "ACPI\NTAS2003\0" /drivers /properties
if errorlevel 1 exit /b 30

echo.
echo === AppleNvmeSart3 boot service ===
sc.exe qc AppleNvmeSart3
if errorlevel 1 exit /b 31
sc.exe queryex AppleNvmeSart3
if errorlevel 1 exit /b 32

echo.
echo === Driver and disk inventory ===
driverquery.exe /v /fo list
powershell.exe -NoLogo -NoProfile -ExecutionPolicy Bypass -Command ^
  "$ErrorActionPreference='Stop'; $p=Get-PnpDevice -InstanceId 'ACPI\NTAS2003\0'; $p | Format-List *; if($p.Status -ne 'OK'){exit 33}; $s=Get-CimInstance Win32_SystemDriver -Filter 'Name=''AppleNvmeSart3'''; $s | Format-List Name,State,StartMode,PathName; if($null -eq $s -or $s.State -ne 'Running' -or $s.StartMode -ne 'Boot'){exit 34}; $d=Get-Disk; $d | Sort-Object Number | Format-List Number,FriendlyName,SerialNumber,BusType,OperationalStatus,HealthStatus,Size,PartitionStyle,IsBoot,IsSystem,IsOffline,IsReadOnly; if($null -eq ($d | Where-Object FriendlyName -Match 'ANS')){exit 35}; Get-PhysicalDisk | Format-List FriendlyName,SerialNumber,BusType,MediaType,HealthStatus,OperationalStatus,Size"
if errorlevel 1 exit /b !ERRORLEVEL!

reg.exe query HKLM\SYSTEM\CurrentControlSet\Services\AppleNvmeSart3 /s >"%OUT%\AppleNvmeSart3-registry.txt" 2>&1
copy /y "%SystemRoot%\inf\setupapi.dev.log" "%OUT%\setupapi.dev.log" >nul
findstr.exe /i /c:"NTAS2003" /c:"NTAS2002" /c:"AppleNvme" "%SystemRoot%\inf\setupapi.dev.log" >"%OUT%\setupapi-apple-nvme.txt" 2>&1
pnputil.exe /enum-devices /class DiskDrive /drivers /properties >"%OUT%\disk-pnp.txt" 2>&1
wevtutil.exe qe System /q:"*[System[(Level=1 or Level=2 or Level=3)]]" /rd:true /f:text /c:200 >"%OUT%\system-errors.txt" 2>&1

echo.
echo PASS: NTAS2003 is present, AppleNvmeSart3 is registered, and PnP reports OK.
echo Review the disk inventory before permitting any write to the internal SSD.
exit /b 0
