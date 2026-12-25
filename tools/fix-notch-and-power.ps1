# Copyright (c) 2026 KSLengYu
# SPDX-License-Identifier: MIT

$ErrorActionPreference = 'Continue'

Write-Host '=== 1. Recent System crash / sleep / shutdown events ==='
$ev = Get-WinEvent -FilterHashtable @{LogName='System'; Id=41,6008,1001,42,107,506,507} -MaxEvents 10 -ErrorAction SilentlyContinue
if ($ev) {
    $ev | Format-Table TimeCreated,ProviderName,Id,Message -Wrap
} else {
    Write-Host 'No matching events found.'
}

Write-Host '=== 2. Lock down AC/DC sleep, display-off, lid and buttons ==='
& powercfg /change monitor-timeout-ac 0
& powercfg /change monitor-timeout-dc 0
& powercfg /change standby-timeout-ac 0
& powercfg /change standby-timeout-dc 0
& powercfg /change hibernate-timeout-ac 0
& powercfg /change hibernate-timeout-dc 0
& powercfg /setacvalueindex SCHEME_CURRENT SUB_BUTTONS LIDACTION 0
& powercfg /setdcvalueindex SCHEME_CURRENT SUB_BUTTONS LIDACTION 0
& powercfg /setacvalueindex SCHEME_CURRENT SUB_BUTTONS SBUTTONACTION 0
& powercfg /setdcvalueindex SCHEME_CURRENT SUB_BUTTONS SBUTTONACTION 0
& powercfg /setacvalueindex SCHEME_CURRENT SUB_BUTTONS PBUTTONACTION 3
& powercfg /setdcvalueindex SCHEME_CURRENT SUB_BUTTONS PBUTTONACTION 3
& powercfg /setactive SCHEME_CURRENT
Write-Host 'Power policy updated.'

Write-Host '=== 3. Patch NotchGuard.cs to transparent click-through AppBar ==='
$csPath = 'C:\Aurora\NotchGuard.cs'
$exePath = 'C:\Aurora\NotchGuard.exe'
$src = Get-Content -LiteralPath $csPath -Raw

if ($src -notmatch 'WS_EX_TRANSPARENT') {
    $src = $src.Replace(
        'public const int WS_EX_NOACTIVATE = 0x08000000;',
        "public const int WS_EX_NOACTIVATE = 0x08000000;`r`n        public const int WS_EX_TRANSPARENT = 0x00000020;`r`n        public const int WS_EX_LAYERED = 0x00080000;"
    )
}
if ($src -notmatch 'Opacity = 0\.0;') {
    $src = $src.Replace(
        'BackColor = Color.Black;',
        "BackColor = Color.Black;`r`n            Opacity = 0.0;"
    )
}
if ($src -notmatch 'WS_EX_LAYERED \| Native\.WS_EX_TRANSPARENT') {
    $src = $src.Replace(
        'cp.ExStyle |= Native.WS_EX_TOOLWINDOW | Native.WS_EX_NOACTIVATE | Native.WS_EX_TOPMOST;',
        'cp.ExStyle |= Native.WS_EX_TOOLWINDOW | Native.WS_EX_NOACTIVATE | Native.WS_EX_TOPMOST | Native.WS_EX_LAYERED | Native.WS_EX_TRANSPARENT;'
    )
}
if ($src -notmatch 'transparent=1') {
    $src = $src.Replace(
        '" WorkingArea=(" + wa.Left + "," + wa.Top + "," + wa.Width + "," + wa.Height + ")"',
        '" WorkingArea=(" + wa.Left + "," + wa.Top + "," + wa.Width + "," + wa.Height + ") transparent=1"'
    )
}
Set-Content -LiteralPath $csPath -Value $src -Encoding UTF8

$ErrorActionPreference = 'Stop'
$csc = Get-ChildItem -Path 'C:\Windows\Microsoft.NET\Framework*\v4*\csc.exe' | Select-Object -First 1 -ExpandProperty FullName
if (-not $csc) { throw 'csc.exe not found' }
Write-Host "Using compiler: $csc"

Stop-Process -Name NotchGuard -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 600

$tmpExe = 'C:\Aurora\NotchGuard.new.exe'
& $csc /nologo /target:winexe /optimize+ "/out:$tmpExe" /r:System.Windows.Forms.dll /r:System.Drawing.dll $csPath
if ($LASTEXITCODE -ne 0) { throw "csc failed with exit $LASTEXITCODE" }
Move-Item -LiteralPath $tmpExe -Destination $exePath -Force

Start-ScheduledTask -TaskName 'AuroraNotchGuard'
Start-Sleep -Seconds 2

Write-Host '=== 4. Verify NotchGuard process and log ==='
Get-Process -Name NotchGuard -ErrorAction SilentlyContinue | Format-Table Name,Id,SessionId -AutoSize
Get-Content -LiteralPath 'C:\Aurora\NotchGuard.log' -Tail 6
Write-Host '=== ALL DONE ==='
