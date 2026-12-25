# Copyright (c) 2026 KSLengYu
# SPDX-License-Identifier: MIT

$ErrorActionPreference = 'Continue'

Write-Host '=== 1. Disable transparency and heavy animations (keep ClearType) ==='
if (-not (Test-Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize')) { New-Item -Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize' -Force | Out-Null }
Set-ItemProperty -Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize' -Name EnableTransparency -Type DWord -Value 0

if (-not (Test-Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\VisualEffects')) { New-Item -Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\VisualEffects' -Force | Out-Null }
Set-ItemProperty -Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\VisualEffects' -Name VisualFXSetting -Type DWord -Value 0

if (-not (Test-Path 'HKCU:\Control Panel\Desktop\WindowMetrics')) { New-Item -Path 'HKCU:\Control Panel\Desktop\WindowMetrics' -Force | Out-Null }
Set-ItemProperty -Path 'HKCU:\Control Panel\Desktop\WindowMetrics' -Name MinAnimate -Type String -Value '0'

if (-not (Test-Path 'HKCU:\Software\Microsoft\Windows\DWM')) { New-Item -Path 'HKCU:\Software\Microsoft\Windows\DWM' -Force | Out-Null }
Set-ItemProperty -Path 'HKCU:\Software\Microsoft\Windows\DWM' -Name EnableAeroPeek -Type DWord -Value 0
Set-ItemProperty -Path 'HKCU:\Software\Microsoft\Windows\DWM' -Name AlwaysHibernateThumbnails -Type DWord -Value 0

Set-ItemProperty -Path 'HKCU:\Control Panel\Desktop' -Name FontSmoothing -Type String -Value '2'
Set-ItemProperty -Path 'HKCU:\Control Panel\Desktop' -Name DragFullWindows -Type String -Value '1'
Set-ItemProperty -Path 'HKCU:\Control Panel\Desktop' -Name MenuShowDelay -Type String -Value '50'

Write-Host '=== 2. Power plan processor throttle floor ==='
& powercfg /setacvalueindex SCHEME_CURRENT SUB_PROCESSOR PROCTHROTTLEMIN 100
& powercfg /setdcvalueindex SCHEME_CURRENT SUB_PROCESSOR PROCTHROTTLEMIN 50
& powercfg /setactive SCHEME_CURRENT

Write-Host '=== 3. Check AppleDisplay oem13.inf removal ==='
$ad = & pnputil /enum-drivers | Select-String 'AppleDisplay|oem13\.inf'
if ($ad) {
    Write-Host 'STILL PRESENT:'
    $ad | ForEach-Object { Write-Host $_.Line }
} else {
    Write-Host 'OK: AppleDisplay / oem13.inf not present'
}
Get-PnpDevice -Class Display | Format-Table FriendlyName,InstanceId,Status -AutoSize

Write-Host '=== 4. Restart explorer cleanly ==='
Stop-Process -Name explorer -Force -ErrorAction SilentlyContinue
Start-Sleep -Seconds 3
Get-Process explorer,NotchGuard -ErrorAction SilentlyContinue | Format-Table Name,Id,SessionId -AutoSize
Write-Host '=== DONE ==='
