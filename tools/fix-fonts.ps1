$ErrorActionPreference = 'Continue'

Write-Host '=== 1. Restore WindowMetrics from Default user hive ==='
$wmPath = 'HKCU:\Control Panel\Desktop\WindowMetrics'
if (-not (Test-Path $wmPath)) {
    New-Item -Path $wmPath -Force | Out-Null
}

& reg.exe load HKU\TmpDefault C:\Users\Default\NTUSER.DAT | Out-Host
try {
    $defWm = Get-Item -Path 'Registry::HKEY_USERS\TmpDefault\Control Panel\Desktop\WindowMetrics' -ErrorAction Stop
    foreach ($name in $defWm.GetValueNames()) {
        $val = $defWm.GetValue($name, $null, [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
        $kind = $defWm.GetValueKind($name)
        if ($val -is [string] -and $val.StartsWith('#USR:')) {
            Write-Host "  skipping placeholder $name = $val"
            continue
        }
        Set-ItemProperty -Path $wmPath -Name $name -Value $val -Type $kind
        Write-Host "  restored $name ($kind)"
    }
} finally {
    [GC]::Collect()
    Start-Sleep -Milliseconds 300
    & reg.exe unload HKU\TmpDefault | Out-Host
}

Set-ItemProperty -Path $wmPath -Name BorderWidth -Type String -Value '-15'
Set-ItemProperty -Path $wmPath -Name PaddedBorderWidth -Type String -Value '-60'
Set-ItemProperty -Path $wmPath -Name IconSpacing -Type String -Value '-1125'
Set-ItemProperty -Path $wmPath -Name IconVerticalSpacing -Type String -Value '-1125'
Set-ItemProperty -Path $wmPath -Name MinAnimate -Type String -Value '0'

Write-Host '=== 2. Restore Personalize and VisualEffects without wiping keys ==='
$persPath = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize'
if (-not (Test-Path $persPath)) { New-Item -Path $persPath -Force | Out-Null }
Set-ItemProperty -Path $persPath -Name AppsUseLightTheme -Type DWord -Value 1
Set-ItemProperty -Path $persPath -Name SystemUsesLightTheme -Type DWord -Value 1
Set-ItemProperty -Path $persPath -Name ColorPrevalence -Type DWord -Value 0
Set-ItemProperty -Path $persPath -Name EnableTransparency -Type DWord -Value 0

$vePath = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\VisualEffects'
if (-not (Test-Path $vePath)) { New-Item -Path $vePath -Force | Out-Null }
Set-ItemProperty -Path $vePath -Name VisualFXSetting -Type DWord -Value 0

Write-Host '=== 3. Configure ClearType and Avalon.Graphics ==='
$deskPath = 'HKCU:\Control Panel\Desktop'
Set-ItemProperty -Path $deskPath -Name FontSmoothing -Type String -Value '2'
Set-ItemProperty -Path $deskPath -Name FontSmoothingType -Type DWord -Value 2
Set-ItemProperty -Path $deskPath -Name FontSmoothingGamma -Type DWord -Value 1400
Set-ItemProperty -Path $deskPath -Name FontSmoothingOrientation -Type DWord -Value 1

$avalonPath = 'HKCU:\Software\Microsoft\Avalon.Graphics\DISPLAY1'
if (-not (Test-Path $avalonPath)) { New-Item -Path $avalonPath -Force | Out-Null }
Set-ItemProperty -Path $avalonPath -Name ClearTypeLevel -Type DWord -Value 100
Set-ItemProperty -Path $avalonPath -Name EnhancedContrastLevel -Type DWord -Value 100
Set-ItemProperty -Path $avalonPath -Name GammaLevel -Type DWord -Value 1400
Set-ItemProperty -Path $avalonPath -Name GrayscaleEnhancedContrastLevel -Type DWord -Value 100
Set-ItemProperty -Path $avalonPath -Name PixelStructure -Type DWord -Value 1
Set-ItemProperty -Path $avalonPath -Name TextContrastLevel -Type DWord -Value 1

Write-Host '=== 4. Apply SPI font & metric refresh inside interactive Session 1 ==='
$helperPath = 'C:\Aurora\apply-fonts-session1.ps1'
@'
$ErrorActionPreference = 'Continue'
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class FontRefresh {
    [DllImport("user32.dll", SetLastError = true)]
    public static extern bool SystemParametersInfo(uint uiAction, uint uiParam, IntPtr pvParam, uint fWinIni);
    [DllImport("user32.dll", SetLastError = true)]
    public static extern bool SystemParametersInfo(uint uiAction, uint uiParam, bool pvParam, uint fWinIni);
    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern IntPtr SendMessageTimeout(IntPtr hWnd, uint Msg, UIntPtr wParam, string lParam, uint fuFlags, uint uTimeout, out UIntPtr lpdwResult);
}
"@
$SPIF = 0x0001 -bor 0x0002
[void][FontRefresh]::SystemParametersInfo(0x004B, 1, [IntPtr]::Zero, $SPIF)
[void][FontRefresh]::SystemParametersInfo(0x200B, 0, [IntPtr]2, $SPIF)
[void][FontRefresh]::SystemParametersInfo(0x200D, 0, [IntPtr]1400, $SPIF)
[void][FontRefresh]::SystemParametersInfo(0x2013, 0, [IntPtr]1, $SPIF)

$wm = Get-ItemProperty 'HKCU:\Control Panel\Desktop\WindowMetrics'
if ($wm.IconFont -is [byte[]] -and $wm.IconFont.Length -eq 92) {
    $ptr = [System.Runtime.InteropServices.Marshal]::AllocHGlobal(92)
    try {
        [System.Runtime.InteropServices.Marshal]::Copy($wm.IconFont, 0, $ptr, 92)
        [void][FontRefresh]::SystemParametersInfo(0x0022, 92, $ptr, $SPIF)
    } finally {
        [System.Runtime.InteropServices.Marshal]::FreeHGlobal($ptr)
    }
}
$res = [UIntPtr]::Zero
[void][FontRefresh]::SendMessageTimeout([IntPtr]0xffff, 0x001A, [UIntPtr]::Zero, 'WindowMetrics', 0x0002, 2000, [ref]$res)
[void][FontRefresh]::SendMessageTimeout([IntPtr]0xffff, 0x001A, [UIntPtr]::Zero, 'ImmersiveColorSet', 0x0002, 2000, [ref]$res)
'OK' | Out-File -FilePath 'C:\Aurora\fix-fonts-session1.log' -Encoding ascii
'@ | Set-Content -Path $helperPath -Encoding ascii

$taskName = 'AuroraFixFontsOnce'
Unregister-ScheduledTask -TaskName $taskName -Confirm:$false -ErrorAction SilentlyContinue
$action = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File `"$helperPath`""
$principal = New-ScheduledTaskPrincipal -UserId 'Aurora' -LogonType Interactive
$settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
Register-ScheduledTask -TaskName $taskName -Action $action -Principal $principal -Settings $settings -Force | Out-Null
Start-ScheduledTask -TaskName $taskName
Start-Sleep -Seconds 4
Unregister-ScheduledTask -TaskName $taskName -Confirm:$false -ErrorAction SilentlyContinue
if (Test-Path 'C:\Aurora\fix-fonts-session1.log') {
    Write-Host ("Session1 helper: " + (Get-Content 'C:\Aurora\fix-fonts-session1.log' -Raw).Trim())
}

Write-Host '=== 5. Restart Explorer and ensure NotchGuard is running in Session 1 ==='
Stop-Process -Name explorer -Force -ErrorAction SilentlyContinue
Start-Sleep -Seconds 4
if (-not (Get-Process NotchGuard -ErrorAction SilentlyContinue)) {
    if (Test-Path 'C:\Aurora\NotchGuard.exe') {
        $ngTask = 'AuroraRestartNotchGuardOnce'
        Unregister-ScheduledTask -TaskName $ngTask -Confirm:$false -ErrorAction SilentlyContinue
        $ngAct = New-ScheduledTaskAction -Execute 'C:\Aurora\NotchGuard.exe'
        Register-ScheduledTask -TaskName $ngTask -Action $ngAct -Principal $principal -Settings $settings -Force | Out-Null
        Start-ScheduledTask -TaskName $ngTask
        Start-Sleep -Seconds 2
        Unregister-ScheduledTask -TaskName $ngTask -Confirm:$false -ErrorAction SilentlyContinue
    }
}

Write-Host '=== 6. Verification ==='
$vm = Get-ItemProperty 'HKCU:\Control Panel\Desktop\WindowMetrics'
foreach ($k in 'CaptionFont','IconFont','MenuFont','MessageFont','SmCaptionFont','StatusFont','MinAnimate') {
    $v = $vm.$k
    if ($v -is [byte[]]) { Write-Host "  WindowMetrics.$k = byte[$($v.Length)]" }
    else { Write-Host "  WindowMetrics.$k = $v" }
}
Get-ItemProperty $persPath | Select-Object AppsUseLightTheme,SystemUsesLightTheme,ColorPrevalence,EnableTransparency | Format-List
Get-ItemProperty $vePath | Select-Object VisualFXSetting | Format-List
Get-ItemProperty $deskPath | Select-Object FontSmoothing,FontSmoothingType,FontSmoothingGamma,FontSmoothingOrientation | Format-List
Get-Process explorer,NotchGuard -ErrorAction SilentlyContinue | Format-Table Name,Id,SessionId -AutoSize
Write-Host '=== DONE ==='
