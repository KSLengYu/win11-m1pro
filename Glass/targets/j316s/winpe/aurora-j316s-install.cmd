@echo off
rem SPDX-License-Identifier: MIT
rem Aurora Silicon J316s (MacBook Pro 16" M1 Pro / T6000) Unattended WinPE Installer.
rem Uses ONLY Setup WinPE built-ins (no findstr, no PowerShell, no timeout.exe).
rem Diskpart offset matching uses bare decimal byte offsets for locale independence (zh-CN/en-US).
setlocal EnableExtensions EnableDelayedExpansion

set "XLOG=X:\aurora-install.log"
set "SRC="
set "INSTALL_IMG="
set "RESDIR="
set "ESP_DRV=S:"
set "WIN_DRV=W:"
set "TARGET_DISK="
set "ESP_PART="
set "WIN_PART="
set "WIM_INDEX=3"
set "FORMAT_ESP=1"
set "STAGE2_PROD_SWITCH=0"
set "POST_INSTALL_ACTION=shutdown"
set "ERR=0"

echo ============================================================ >"%XLOG%"
echo Aurora Silicon J316s Automated Windows 11 ARM64 Installer >>"%XLOG%"
echo ============================================================ >>"%XLOG%"
type "%XLOG%"

call :main >>"%XLOG%" 2>&1
set "ERR=!ERRORLEVEL!"

if not "%RESDIR%"=="" (
    copy /y "%XLOG%" "%RESDIR%\install.log" >nul 2>&1
    echo !ERR!>"%RESDIR%\install.result"
)

echo.
echo ============================================================
if "!ERR!"=="0" (
    if /I "!POST_INSTALL_ACTION!"=="reboot" (
        echo [AURORA] INSTALL SUCCEEDED ^(exit 0^). Rebooting into Windows 11...
    ) else (
        echo [AURORA] INSTALL SUCCEEDED ^(exit 0^). Shutting down...
    )
) else (
    echo [AURORA] INSTALL FAILED ^(exit !ERR!^). Log tail:
    type "%XLOG%"
    echo [AURORA] Waiting 20 seconds before shutdown...
    ping -n 21 127.0.0.1 >nul
)
echo ============================================================
if "!ERR!"=="0" (
    if /I "!POST_INSTALL_ACTION!"=="reboot" (
        wpeutil reboot
    ) else (
        wpeutil shutdown
    )
) else (
    wpeutil shutdown
)
exit /b !ERR!

:log
echo [AURORA] %*
echo [AURORA] %* >con
exit /b 0

:main
call :log Starting WinPE initialization ^(wpeinit^)...
wpeinit
echo wpeinit exit=!ERRORLEVEL!

rem Import Aurora test-signing certificate into WinPE trust stores if certutil is present.
if exist "X:\Windows\System32\certutil.exe" (
    if exist "X:\aurora\certs\aurora-j316s-test.cer" (
        call :log Importing aurora-j316s-test.cer into WinPE Root and TrustedPublisher...
        X:\Windows\System32\certutil.exe -addstore -f Root "X:\aurora\certs\aurora-j316s-test.cer"
        echo certutil Root exit=!ERRORLEVEL!
        X:\Windows\System32\certutil.exe -addstore -f TrustedPublisher "X:\aurora\certs\aurora-j316s-test.cer"
        echo certutil TrustedPublisher exit=!ERRORLEVEL!
    )
)

rem Load internal-boot AppleNvme driver if staged inside WinPE RAMdisk.
if exist "X:\aurora\drivers\AppleNvme\AppleNvme.inf" (
    call :log Loading AppleNvme driver via drvload...
    drvload.exe "X:\aurora\drivers\AppleNvme\AppleNvme.inf"
    echo drvload AppleNvme exit=!ERRORLEVEL!
)

rem Wait up to 20 seconds for WINSRC volume carrying \aurora\config.cmd + install.wim/install.esd.
call :log Searching for WINSRC staging volume...
for /L %%T in (1,1,10) do (
    if "!SRC!"=="" (
        for %%D in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do (
            if "!SRC!"=="" (
                if exist "%%D:\aurora\config.cmd" (
                    if exist "%%D:\aurora\install.wim" (
                        set "SRC=%%D:"
                        set "INSTALL_IMG=%%D:\aurora\install.wim"
                    ) else if exist "%%D:\aurora\install.esd" (
                        set "SRC=%%D:"
                        set "INSTALL_IMG=%%D:\aurora\install.esd"
                    )
                )
            )
        )
        if "!SRC!"=="" (
            echo Waiting for WINSRC volume ^(attempt %%T/10^)...
            ping -n 3 127.0.0.1 >nul
        )
    )
)

if "!SRC!"=="" (
    call :log ERROR: Could not locate WINSRC volume with \aurora\config.cmd and install.wim/install.esd
    echo list volume | diskpart.exe
    exit /b 10
)

call :log Found WINSRC on !SRC! ^(image=!INSTALL_IMG!^)
set "RESDIR=!SRC!\aurora\results"
if not exist "!RESDIR!" mkdir "!RESDIR!"

rem Avoid drive letter collision with WINSRC.
if /I "!SRC!"=="!ESP_DRV!" set "ESP_DRV=Q:"
if /I "!SRC!"=="!WIN_DRV!" set "WIN_DRV=V:"

call "!SRC!\aurora\config.cmd"
if "!DISK_GUID!"=="" (
    call :log ERROR: DISK_GUID missing in !SRC!\aurora\config.cmd
    exit /b 11
)
if "!ESP_OFFSET_BYTES!"=="" (
    call :log ERROR: ESP_OFFSET_BYTES missing in !SRC!\aurora\config.cmd
    exit /b 12
)
if "!WINDOWS_OFFSET_BYTES!"=="" (
    call :log ERROR: WINDOWS_OFFSET_BYTES missing in !SRC!\aurora\config.cmd
    exit /b 13
)

call :log Target DISK_GUID=!DISK_GUID!
call :log Target ESP_GUID=!ESP_GUID! ^(offset=!ESP_OFFSET_BYTES!^)
call :log Target WINDOWS_GUID=!WINDOWS_GUID! ^(offset=!WINDOWS_OFFSET_BYTES!^)
call :log WIM_INDEX=!WIM_INDEX! FORMAT_ESP=!FORMAT_ESP! STAGE2_PROD_SWITCH=!STAGE2_PROD_SWITCH! POST_INSTALL_ACTION=!POST_INSTALL_ACTION!

rem Step 1: Resolve exact disk index matching DISK_GUID.
call :log Probing GPT disks for DISK_GUID=!DISK_GUID!...
for /L %%K in (0,1,7) do (
    if "!TARGET_DISK!"=="" (
        (
            echo select disk %%K
            echo detail disk
        ) >"X:\dp-disk.txt"
        diskpart.exe /s "X:\dp-disk.txt" >"X:\dp-disk-out.txt" 2>&1
        find.exe /I "!DISK_GUID!" "X:\dp-disk-out.txt" >nul 2>&1
        if not errorlevel 1 (
            set "TARGET_DISK=%%K"
        )
    )
)

if "!TARGET_DISK!"=="" (
    call :log ERROR: No disk matched DISK_GUID=!DISK_GUID!
    echo list disk | diskpart.exe
    exit /b 14
)
call :log Matched DISK_GUID on Disk !TARGET_DISK!

rem Step 2: Resolve exact partition numbers by exact GPT byte offset on Disk !TARGET_DISK!.
call :log Probing partitions on Disk !TARGET_DISK! by byte offset...
for /L %%P in (1,1,16) do (
    (
        echo select disk !TARGET_DISK!
        echo select partition %%P
        echo detail partition
    ) >"X:\dp-part.txt"
    diskpart.exe /s "X:\dp-part.txt" >"X:\dp-part-out.txt" 2>&1
    if "!ESP_PART!"=="" (
        find.exe "!ESP_OFFSET_BYTES!" "X:\dp-part-out.txt" >nul 2>&1
        if not errorlevel 1 set "ESP_PART=%%P"
    )
    if "!WIN_PART!"=="" (
        find.exe "!WINDOWS_OFFSET_BYTES!" "X:\dp-part-out.txt" >nul 2>&1
        if not errorlevel 1 set "WIN_PART=%%P"
    )
)

if "!ESP_PART!"=="" (
    call :log ERROR: Partition at offset !ESP_OFFSET_BYTES! ^(WINESP^) not found on Disk !TARGET_DISK!
    exit /b 15
)
if "!WIN_PART!"=="" (
    call :log ERROR: Partition at offset !WINDOWS_OFFSET_BYTES! ^(WINDOWS^) not found on Disk !TARGET_DISK!
    exit /b 16
)
if "!ESP_PART!"=="!WIN_PART!" (
    call :log ERROR: ESP_PART and WIN_PART resolved to the same partition !ESP_PART!
    exit /b 17
)
call :log Matched ESP_PART=!ESP_PART! ^(!ESP_DRV!^) and WIN_PART=!WIN_PART! ^(!WIN_DRV!^)

rem Step 3: Preserve or format ESP, and format WINDOWS partition.
set "ESP_LTR=!ESP_DRV:~0,1!"
set "WIN_LTR=!WIN_DRV:~0,1!"
if "!FORMAT_ESP!"=="0" (
    call :log Preserving existing ESP on Disk !TARGET_DISK! Partition !ESP_PART! ^(assign -> !ESP_DRV!^) and formatting Partition !WIN_PART! ^(NTFS WINDOWS -> !WIN_DRV!^)...
    (
        echo select disk !TARGET_DISK!
        echo select partition !ESP_PART!
        echo assign letter=!ESP_LTR!
        echo select partition !WIN_PART!
        echo format fs=ntfs quick label="WINDOWS"
        echo assign letter=!WIN_LTR!
    ) >"X:\dp-format.txt"
) else (
    call :log Formatting Disk !TARGET_DISK! Partition !ESP_PART! ^(FAT32 WINESP -> !ESP_DRV!^) and Partition !WIN_PART! ^(NTFS WINDOWS -> !WIN_DRV!^)...
    (
        echo select disk !TARGET_DISK!
        echo select partition !ESP_PART!
        echo set id=c12a7328-f81f-11d2-ba4b-00a0c93ec93b override
        echo format fs=fat32 quick label="WINESP"
        echo assign letter=!ESP_LTR!
        echo select partition !WIN_PART!
        echo format fs=ntfs quick label="WINDOWS"
        echo assign letter=!WIN_LTR!
    ) >"X:\dp-format.txt"
)
diskpart.exe /s "X:\dp-format.txt"
if errorlevel 1 (
    call :log ERROR: diskpart format/assign failed
    exit /b 20
)

if not exist "!ESP_DRV!\" (
    call :log ERROR: !ESP_DRV! did not mount after format
    exit /b 21
)
if not exist "!WIN_DRV!\" (
    call :log ERROR: !WIN_DRV! did not mount after format
    exit /b 22
)

rem Step 4: Apply Windows 11 ARM64 image.
call :log Applying !INSTALL_IMG! ^(Index !WIM_INDEX!^) to !WIN_DRV!\ ...
dism.exe /Apply-Image /ImageFile:"!INSTALL_IMG!" /Index:!WIM_INDEX! /ApplyDir:!WIN_DRV!\
if errorlevel 1 (
    call :log ERROR: dism /Apply-Image failed
    exit /b 30
)

if not exist "!WIN_DRV!\Windows\System32\winload.efi" (
    call :log ERROR: winload.efi missing after Apply-Image
    exit /b 31
)

rem Step 5: Inject AppleNvme internal-boot SART3 driver offline into DriverStore.
call :log Injecting AppleNvme internal-boot driver offline...
dism.exe /Image:!WIN_DRV!\ /Add-Driver /Driver:"!SRC!\aurora\drivers\AppleNvme\AppleNvme.inf" /ForceUnsigned
if errorlevel 1 (
    call :log ERROR: Failed to inject AppleNvme offline
    exit /b 40
)

rem Step 6: Inject all offline PnP drivers.
if exist "!SRC!\aurora\drivers\pnp" (
    call :log Injecting offline PnP drivers...
    dism.exe /Image:!WIN_DRV!\ /Add-Driver /Driver:"!SRC!\aurora\drivers\pnp" /Recurse /ForceUnsigned
    if errorlevel 1 (
        call :log ERROR: Failed to inject offline PnP drivers
        exit /b 41
    )
)

rem Step 7: Install signed AicHal extension and AppleTso kernel service.
call :log Installing HalExtAppleInterruptController.dll...
set "AICHAL_SRC="
if exist "!SRC!\aurora\drivers\AicHal\HalExtAppleInterruptController.dll" (
    set "AICHAL_SRC=!SRC!\aurora\drivers\AicHal\HalExtAppleInterruptController.dll"
) else if exist "!SRC!\aurora\drivers\aic-hal\HalExtAppleInterruptController.dll" (
    set "AICHAL_SRC=!SRC!\aurora\drivers\aic-hal\HalExtAppleInterruptController.dll"
)
if "!AICHAL_SRC!"=="" (
    call :log ERROR: HalExtAppleInterruptController.dll missing under !SRC!\aurora\drivers\
    exit /b 42
)
copy /b /y "!AICHAL_SRC!" "!WIN_DRV!\Windows\System32\HalExtAppleInterruptController.dll"
if errorlevel 1 (
    call :log ERROR: Failed to copy HalExtAppleInterruptController.dll
    exit /b 42
)

if exist "!SRC!\aurora\drivers\AppleTso\AppleTso.sys" (
    call :log Installing AppleTso.sys...
    copy /b /y "!SRC!\aurora\drivers\AppleTso\AppleTso.sys" "!WIN_DRV!\Windows\System32\drivers\AppleTso.sys"
    if errorlevel 1 (
        call :log ERROR: Failed to copy AppleTso.sys
        exit /b 43
    )
)

rem Step 8: Patch offline SYSTEM hive (AicHal OSEDB, AppleNvmeSart3 Start=0, AppleTso, AppleSdHost, AppleKbdBacklight).
call :log Patching offline SYSTEM hive...
reg.exe load HKLM\OFFSYS "!WIN_DRV!\Windows\System32\config\SYSTEM"
if errorlevel 1 (
    call :log ERROR: reg load OFFSYS failed
    exit /b 44
)

reg.exe add "HKLM\OFFSYS\ControlSet001\Control\OSExtensionDatabase\VEN_APPL&DEV_0008" /v HALExtension /t REG_SZ /d HalExtAppleInterruptController.dll /f
if errorlevel 1 (
    reg.exe unload HKLM\OFFSYS >nul 2>&1
    call :log ERROR: Failed to bind VEN_APPL&DEV_0008 HALExtension
    exit /b 45
)

reg.exe add "HKLM\OFFSYS\ControlSet001\Services\AppleNvmeSart3" /v Start /t REG_DWORD /d 0 /f
if errorlevel 1 (
    reg.exe unload HKLM\OFFSYS >nul 2>&1
    call :log ERROR: Failed to enforce AppleNvmeSart3 Start=0
    exit /b 46
)
reg.exe query "HKLM\OFFSYS\ControlSet001\Services\AppleNvmeSart3" /v Start >"!RESDIR!\applenvme-start.txt" 2>&1
find.exe /I "0x0" "!RESDIR!\applenvme-start.txt" >nul 2>&1
if errorlevel 1 (
    reg.exe unload HKLM\OFFSYS >nul 2>&1
    call :log ERROR: AppleNvmeSart3 Start readback is not 0x0
    exit /b 47
)

if exist "!WIN_DRV!\Windows\System32\drivers\AppleTso.sys" (
    reg.exe add "HKLM\OFFSYS\ControlSet001\Services\AppleTso" /v Type /t REG_DWORD /d 1 /f
    reg.exe add "HKLM\OFFSYS\ControlSet001\Services\AppleTso" /v Start /t REG_DWORD /d 2 /f
    reg.exe add "HKLM\OFFSYS\ControlSet001\Services\AppleTso" /v ErrorControl /t REG_DWORD /d 1 /f
    reg.exe add "HKLM\OFFSYS\ControlSet001\Services\AppleTso" /v ImagePath /t REG_EXPAND_SZ /d "\SystemRoot\System32\drivers\AppleTso.sys" /f
    reg.exe add "HKLM\OFFSYS\ControlSet001\Services\AppleTso" /v DisplayName /t REG_SZ /d "Apple Silicon Hardware TSO Control" /f
)

rem Required J316s offline service defaults (GL9755 PIO mode + keyboard backlight).
reg.exe add "HKLM\OFFSYS\ControlSet001\Services\AppleSdHost\Parameters" /v NtasiSdHostDartMode /t REG_DWORD /d 2 /f
reg.exe add "HKLM\OFFSYS\ControlSet001\Services\AppleKbdBacklight\Parameters" /v DefaultBrightness /t REG_DWORD /d 160 /f
reg.exe add "HKLM\OFFSYS\ControlSet001\Services\AppleKbdBacklight\Parameters" /v IdleOffSeconds /t REG_DWORD /d 0 /f

reg.exe query "HKLM\OFFSYS\ControlSet001\Control\OSExtensionDatabase\VEN_APPL&DEV_0008" /v HALExtension >"!RESDIR!\aichal-osedb.txt" 2>&1
reg.exe unload HKLM\OFFSYS
if errorlevel 1 (
    call :log ERROR: reg unload OFFSYS failed
    exit /b 48
)

rem Step 8b: Pre-trust test-signing and WDK HAL certs in offline Windows SOFTWARE hive.
if exist "!SRC!\aurora\certs\aurora-certs.reg" (
    call :log Pre-importing test certificates into offline Windows SOFTWARE hive...
    reg.exe load HKLM\OFFSW "!WIN_DRV!\Windows\System32\config\SOFTWARE"
    if not errorlevel 1 (
        reg.exe import "!SRC!\aurora\certs\aurora-certs.reg"
        echo reg import aurora-certs.reg exit=!ERRORLEVEL!
        reg.exe unload HKLM\OFFSW
    )
)

rem Step 9: Stage extracted wireless firmware, calibration blobs, post-boot drivers, tools, unattend.xml, SetupComplete.cmd.
if exist "!SRC!\aurora\wireless\manifest.json" (
    call :log Staging BCM4387 wireless firmware to !WIN_DRV!\NTASI\wireless\ ...
    if not exist "!WIN_DRV!\NTASI\wireless" mkdir "!WIN_DRV!\NTASI\wireless"
    xcopy /e /y /i "!SRC!\aurora\wireless\*" "!WIN_DRV!\NTASI\wireless\"
)
if exist "!SRC!\aurora\firmware\apple" (
    call :log Staging ISP and ALS calibration blobs to !WIN_DRV!\Windows\System32\drivers\aurora-firmware\apple\ ...
    if not exist "!WIN_DRV!\Windows\System32\drivers\aurora-firmware\apple" mkdir "!WIN_DRV!\Windows\System32\drivers\aurora-firmware\apple"
    xcopy /e /y /i "!SRC!\aurora\firmware\apple\*" "!WIN_DRV!\Windows\System32\drivers\aurora-firmware\apple\"
)

if not exist "!WIN_DRV!\Aurora\stage\drivers" mkdir "!WIN_DRV!\Aurora\stage\drivers"
if exist "!SRC!\aurora\drivers\post-boot" (
    xcopy /e /y /i "!SRC!\aurora\drivers\post-boot\*" "!WIN_DRV!\Aurora\stage\drivers\"
)
if exist "!SRC!\aurora\drivers\optional" (
    xcopy /e /y /i "!SRC!\aurora\drivers\optional\*" "!WIN_DRV!\Aurora\stage\drivers\"
)
if exist "!SRC!\aurora\wireless" (
    if not exist "!WIN_DRV!\Aurora\stage\wireless" mkdir "!WIN_DRV!\Aurora\stage\wireless"
    xcopy /e /y /i "!SRC!\aurora\wireless\*" "!WIN_DRV!\Aurora\stage\wireless\"
)
if exist "!SRC!\aurora\firmware\apple" (
    if not exist "!WIN_DRV!\Aurora\stage\firmware\apple" mkdir "!WIN_DRV!\Aurora\stage\firmware\apple"
    xcopy /e /y /i "!SRC!\aurora\firmware\apple\*" "!WIN_DRV!\Aurora\stage\firmware\apple\"
)
if exist "!SRC!\aurora\tools" (
    if not exist "!WIN_DRV!\Aurora\stage\tools" mkdir "!WIN_DRV!\Aurora\stage\tools"
    xcopy /e /y /i "!SRC!\aurora\tools\*" "!WIN_DRV!\Aurora\stage\tools\"
    if not exist "!WIN_DRV!\Program Files\Aurora" mkdir "!WIN_DRV!\Program Files\Aurora"
    xcopy /e /y /i "!SRC!\aurora\tools\*" "!WIN_DRV!\Program Files\Aurora\"
)
if exist "!SRC!\aurora\post-boot\j316s-firstboot.ps1" (
    copy /b /y "!SRC!\aurora\post-boot\j316s-firstboot.ps1" "!WIN_DRV!\Aurora\j316s-firstboot.ps1"
)

call :log Staging unattend.xml, SetupComplete.cmd, and test certificates...
if not exist "!WIN_DRV!\Windows\Panther" mkdir "!WIN_DRV!\Windows\Panther"
if exist "!SRC!\aurora\unattend.xml" (
    copy /b /y "!SRC!\aurora\unattend.xml" "!WIN_DRV!\Windows\Panther\unattend.xml"
)
if not exist "!WIN_DRV!\Windows\Setup\Scripts" mkdir "!WIN_DRV!\Windows\Setup\Scripts"
if exist "!SRC!\aurora\SetupComplete.cmd" (
    copy /b /y "!SRC!\aurora\SetupComplete.cmd" "!WIN_DRV!\Windows\Setup\Scripts\SetupComplete.cmd"
)
if not exist "!WIN_DRV!\Aurora\certs" mkdir "!WIN_DRV!\Aurora\certs"
if exist "!SRC!\aurora\certs" (
    copy /b /y "!SRC!\aurora\certs\*.cer" "!WIN_DRV!\Aurora\certs\" >nul 2>&1
)

rem Step 10: Export installed DriverStore copies for host-side hash verification.
copy /b /y "!WIN_DRV!\Windows\System32\HalExtAppleInterruptController.dll" "!RESDIR!\installed-HalExtAppleInterruptController.dll" >nul 2>&1
for /d %%R in ("!WIN_DRV!\Windows\System32\DriverStore\FileRepository\applenvme.inf_arm64_*") do (
    if exist "%%~fR\AppleNvme.sys" copy /b /y "%%~fR\AppleNvme.sys" "!RESDIR!\installed-AppleNvme.sys" >nul 2>&1
    if exist "%%~fR\AppleNvme.inf" copy /b /y "%%~fR\AppleNvme.inf" "!RESDIR!\installed-AppleNvme.inf" >nul 2>&1
)

rem Step 11: Configure UEFI boot files and BCD on WINESP.
call :log Running bcdboot !WIN_DRV!\Windows /s !ESP_DRV! /f UEFI...
bcdboot.exe "!WIN_DRV!\Windows" /s !ESP_DRV! /f UEFI
if errorlevel 1 (
    call :log ERROR: bcdboot failed
    exit /b 50
)

set "BCD=!ESP_DRV!\EFI\Microsoft\Boot\BCD"
call :log Enabling testsigning and nointegritychecks in !BCD!...
bcdedit.exe /store "!BCD!" /set {default} testsigning on
if errorlevel 1 exit /b 51
bcdedit.exe /store "!BCD!" /set {default} nointegritychecks on
if errorlevel 1 exit /b 52
bcdedit.exe /store "!BCD!" /set {default} bootstatuspolicy ignoreallfailures
bcdedit.exe /store "!BCD!" /set {default} recoveryenabled no

rem Step 12: Atomically switch WINESP stage2.bin from install image to production image.
if "!STAGE2_PROD_SWITCH!"=="1" (
    if exist "!ESP_DRV!\aurora\stage2-prod.bin" (
        call :log Switching !ESP_DRV!\aurora\stage2.bin to production stage2-prod.bin...
        set "PROD_SZ=0"
        set "ACT_SZ=0"
        for %%A in ("!ESP_DRV!\aurora\stage2-prod.bin") do set "PROD_SZ=%%~zA"
        if "!PROD_SZ!"=="0" (
            call :log ERROR: stage2-prod.bin is empty
            exit /b 53
        )
        if exist "!ESP_DRV!\aurora\stage2.bin" (
            copy /b /y "!ESP_DRV!\aurora\stage2.bin" "!ESP_DRV!\aurora\stage2-install.bak" >nul 2>&1
        )
        copy /b /y "!ESP_DRV!\aurora\stage2-prod.bin" "!ESP_DRV!\aurora\stage2.bin"
        if errorlevel 1 (
            call :log ERROR: failed to copy stage2-prod.bin to stage2.bin
            exit /b 54
        )
        if exist "!ESP_DRV!\aurora\stage2-prod.bin.json" (
            copy /b /y "!ESP_DRV!\aurora\stage2-prod.bin.json" "!ESP_DRV!\aurora\stage2.bin.json" >nul 2>&1
        )
        for %%A in ("!ESP_DRV!\aurora\stage2.bin") do set "ACT_SZ=%%~zA"
        if not "!ACT_SZ!"=="!PROD_SZ!" (
            call :log ERROR: stage2.bin size mismatch after switch ^(expected !PROD_SZ!, got !ACT_SZ!^)
            exit /b 55
        )
        call :log OK: stage2.bin switched to production ^(!ACT_SZ! bytes^)
        if exist "!ESP_DRV!\sources\boot.wim" del /f /q "!ESP_DRV!\sources\boot.wim" >nul 2>&1
        if exist "!ESP_DRV!\boot\boot.sdi" del /f /q "!ESP_DRV!\boot\boot.sdi" >nul 2>&1
    ) else (
        call :log WARNING: STAGE2_PROD_SWITCH=1 but !ESP_DRV!\aurora\stage2-prod.bin not found
    )
)

rem Record final evidence snapshots onto WINSRC.
bcdedit.exe /store "!BCD!" /enum all /v >"!RESDIR!\bcd-after.txt" 2>&1
dism.exe /Image:!WIN_DRV!\ /Get-Drivers >"!RESDIR!\drivers-after.txt" 2>&1

call :log All offline installation steps completed cleanly!
exit /b 0
