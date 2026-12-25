# Copyright (c) 2026 KSLengYu
# SPDX-License-Identifier: MIT

param(
    [string]$UserName = $env:USERNAME
)
$ErrorActionPreference = 'Continue'

Write-Host '=== 1. Verify Microsoft YaHei UI font file ==='
$msyh = Test-Path 'C:\Windows\Fonts\msyh.ttc'
Write-Host ("msyh.ttc exists = " + $msyh)
if (-not $msyh) {
    throw 'C:\Windows\Fonts\msyh.ttc not found'
}

function New-LogFontBytes {
    param(
        [int]$Height,
        [int]$Weight = 400,
        [byte]$CharSet = 134,
        [byte]$Quality = 5,
        [byte]$PitchAndFamily = 0x22,
        [string]$FaceName = 'Microsoft YaHei UI'
    )
    $b = New-Object byte[] 92
    [BitConverter]::GetBytes([int32]$Height).CopyTo($b, 0)
    [BitConverter]::GetBytes([int32]$Weight).CopyTo($b, 16)
    $b[23] = $CharSet
    $b[26] = $Quality
    $b[27] = $PitchAndFamily
    $nameBytes = [System.Text.Encoding]::Unicode.GetBytes($FaceName)
    if ($nameBytes.Length -gt 62) { throw 'FaceName too long for LOGFONTW' }
    [Array]::Copy($nameBytes, 0, $b, 28, $nameBytes.Length)
    return ,$b
}

Write-Host '=== 2. Restore WindowMetrics registry defaults (96 DPI baseline) ==='
$wmPath = 'HKCU:\Control Panel\Desktop\WindowMetrics'
if (-not (Test-Path $wmPath)) {
    New-Item -Path $wmPath -Force | Out-Null
}

$lf96 = New-LogFontBytes -Height -12 -Weight 400 -CharSet 134 -Quality 5 -PitchAndFamily 0x22 -FaceName 'Microsoft YaHei UI'
foreach ($k in 'CaptionFont','IconFont','MenuFont','MessageFont','SmCaptionFont','StatusFont') {
    Set-ItemProperty -Path $wmPath -Name $k -Type Binary -Value $lf96
}

Set-ItemProperty -Path $wmPath -Name AppliedDPI -Type DWord -Value 96
Set-ItemProperty -Path $wmPath -Name CaptionHeight -Type String -Value '-330'
Set-ItemProperty -Path $wmPath -Name CaptionWidth -Type String -Value '-330'
Set-ItemProperty -Path $wmPath -Name SmCaptionHeight -Type String -Value '-330'
Set-ItemProperty -Path $wmPath -Name SmCaptionWidth -Type String -Value '-330'
Set-ItemProperty -Path $wmPath -Name MenuHeight -Type String -Value '-285'
Set-ItemProperty -Path $wmPath -Name MenuWidth -Type String -Value '-285'
Set-ItemProperty -Path $wmPath -Name ScrollHeight -Type String -Value '-255'
Set-ItemProperty -Path $wmPath -Name ScrollWidth -Type String -Value '-255'
Set-ItemProperty -Path $wmPath -Name BorderWidth -Type String -Value '-15'
Set-ItemProperty -Path $wmPath -Name PaddedBorderWidth -Type String -Value '-60'
Set-ItemProperty -Path $wmPath -Name IconSpacing -Type String -Value '-1125'
Set-ItemProperty -Path $wmPath -Name IconVerticalSpacing -Type String -Value '-1125'
Set-ItemProperty -Path $wmPath -Name IconTitleWrap -Type String -Value '1'
Set-ItemProperty -Path $wmPath -Name MinAnimate -Type String -Value '0'

Write-Host '=== 3. Restore Windows 11 transparency, shadows, and ClearType ==='
$persPath = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize'
if (-not (Test-Path $persPath)) { New-Item -Path $persPath -Force | Out-Null }
Set-ItemProperty -Path $persPath -Name AppsUseLightTheme -Type DWord -Value 1
Set-ItemProperty -Path $persPath -Name SystemUsesLightTheme -Type DWord -Value 1
Set-ItemProperty -Path $persPath -Name ColorPrevalence -Type DWord -Value 0
Set-ItemProperty -Path $persPath -Name EnableTransparency -Type DWord -Value 1

$vePath = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\VisualEffects'
if (-not (Test-Path $vePath)) { New-Item -Path $vePath -Force | Out-Null }
Set-ItemProperty -Path $vePath -Name VisualFXSetting -Type DWord -Value 0

$advPath = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\Advanced'
if (-not (Test-Path $advPath)) { New-Item -Path $advPath -Force | Out-Null }
Set-ItemProperty -Path $advPath -Name ListviewShadow -Type DWord -Value 1
Set-ItemProperty -Path $advPath -Name ListviewAlphaSelect -Type DWord -Value 1

$deskPath = 'HKCU:\Control Panel\Desktop'
Set-ItemProperty -Path $deskPath -Name FontSmoothing -Type String -Value '2'
Set-ItemProperty -Path $deskPath -Name FontSmoothingType -Type DWord -Value 2
Set-ItemProperty -Path $deskPath -Name FontSmoothingGamma -Type DWord -Value 1200
Set-ItemProperty -Path $deskPath -Name FontSmoothingOrientation -Type DWord -Value 1

$avalonPath = 'HKCU:\Software\Microsoft\Avalon.Graphics\DISPLAY1'
if (-not (Test-Path $avalonPath)) { New-Item -Path $avalonPath -Force | Out-Null }
Set-ItemProperty -Path $avalonPath -Name ClearTypeLevel -Type DWord -Value 100
Set-ItemProperty -Path $avalonPath -Name EnhancedContrastLevel -Type DWord -Value 50
Set-ItemProperty -Path $avalonPath -Name GammaLevel -Type DWord -Value 1200
Set-ItemProperty -Path $avalonPath -Name GrayscaleEnhancedContrastLevel -Type DWord -Value 100
Set-ItemProperty -Path $avalonPath -Name PixelStructure -Type DWord -Value 1
Set-ItemProperty -Path $avalonPath -Name TextContrastLevel -Type DWord -Value 1

Write-Host '=== 4. Apply DPI-scaled LOGFONTW & SPI_SETNONCLIENTMETRICS in Session 1 ==='
New-Item -ItemType Directory -Path 'C:\Aurora' -Force | Out-Null
$helperPath = 'C:\Aurora\apply-fonts-session1.ps1'
@'
$ErrorActionPreference = 'Continue'
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;

[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
public struct LOGFONTW {
    public int lfHeight;
    public int lfWidth;
    public int lfEscapement;
    public int lfOrientation;
    public int lfWeight;
    public byte lfItalic;
    public byte lfUnderline;
    public byte lfStrikeOut;
    public byte lfCharSet;
    public byte lfOutPrecision;
    public byte lfClipPrecision;
    public byte lfQuality;
    public byte lfPitchAndFamily;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)]
    public string lfFaceName;
}

[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
public struct NONCLIENTMETRICSW {
    public uint cbSize;
    public int iBorderWidth;
    public int iScrollWidth;
    public int iScrollHeight;
    public int iCaptionWidth;
    public int iCaptionHeight;
    public LOGFONTW lfCaptionFont;
    public int iSmCaptionWidth;
    public int iSmCaptionHeight;
    public LOGFONTW lfSmCaptionFont;
    public int iMenuWidth;
    public int iMenuHeight;
    public LOGFONTW lfMenuFont;
    public LOGFONTW lfStatusFont;
    public LOGFONTW lfMessageFont;
    public int iPaddedBorderWidth;
}

public static class WinFonts {
    [DllImport("user32.dll")]
    public static extern uint GetDpiForSystem();

    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern bool SystemParametersInfoW(uint uiAction, uint uiParam, ref NONCLIENTMETRICSW pvParam, uint fWinIni);

    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern bool SystemParametersInfoW(uint uiAction, uint uiParam, ref LOGFONTW pvParam, uint fWinIni);

    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern bool SystemParametersInfoW(uint uiAction, uint uiParam, IntPtr pvParam, uint fWinIni);

    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern IntPtr SendMessageTimeoutW(IntPtr hWnd, uint Msg, UIntPtr wParam, string lParam, uint fuFlags, uint uTimeout, out UIntPtr lpdwResult);
}
"@

$SPIF = 0x0001 -bor 0x0002
$dpi = [int][WinFonts]::GetDpiForSystem()
if ($dpi -le 0) { $dpi = 96 }
$lfH = -[int][Math]::Round(9.0 * $dpi / 72.0)

function MakeLf([int]$h) {
    $lf = New-Object LOGFONTW
    $lf.lfHeight = $h
    $lf.lfWidth = 0
    $lf.lfEscapement = 0
    $lf.lfOrientation = 0
    $lf.lfWeight = 400
    $lf.lfItalic = 0
    $lf.lfUnderline = 0
    $lf.lfStrikeOut = 0
    $lf.lfCharSet = 134
    $lf.lfOutPrecision = 0
    $lf.lfClipPrecision = 0
    $lf.lfQuality = 5
    $lf.lfPitchAndFamily = 0x22
    $lf.lfFaceName = 'Microsoft YaHei UI'
    return $lf
}

$ncm = New-Object NONCLIENTMETRICSW
$ncm.cbSize = [uint32][System.Runtime.InteropServices.Marshal]::SizeOf([type][NONCLIENTMETRICSW])
$okGet = [WinFonts]::SystemParametersInfoW(0x0029, $ncm.cbSize, [ref]$ncm, 0)
$lf = MakeLf $lfH
$ncm.lfCaptionFont = $lf
$ncm.lfSmCaptionFont = $lf
$ncm.lfMenuFont = $lf
$ncm.lfStatusFont = $lf
$ncm.lfMessageFont = $lf
$scale = [double]$dpi / 96.0
$ncm.iCaptionHeight = [int][Math]::Round(22 * $scale)
$ncm.iCaptionWidth = [int][Math]::Round(22 * $scale)
$ncm.iSmCaptionHeight = [int][Math]::Round(22 * $scale)
$ncm.iSmCaptionWidth = [int][Math]::Round(22 * $scale)
$ncm.iMenuHeight = [int][Math]::Round(19 * $scale)
$ncm.iMenuWidth = [int][Math]::Round(19 * $scale)
$ncm.iScrollHeight = [int][Math]::Round(17 * $scale)
$ncm.iScrollWidth = [int][Math]::Round(17 * $scale)
$ncm.iBorderWidth = 1
$ncm.iPaddedBorderWidth = [int][Math]::Round(4 * $scale)

$okNcm = [WinFonts]::SystemParametersInfoW(0x002A, $ncm.cbSize, [ref]$ncm, $SPIF)
$iconLf = MakeLf $lfH
$okIcon = [WinFonts]::SystemParametersInfoW(0x0022, [uint32][System.Runtime.InteropServices.Marshal]::SizeOf([type][LOGFONTW]), [ref]$iconLf, $SPIF)
$okShadow = [WinFonts]::SystemParametersInfoW(0x1025, 0, [IntPtr]1, $SPIF)
$okSmooth = [WinFonts]::SystemParametersInfoW(0x004B, 1, [IntPtr]::Zero, $SPIF)
$okType = [WinFonts]::SystemParametersInfoW(0x200B, 0, [IntPtr]2, $SPIF)
$okGamma = [WinFonts]::SystemParametersInfoW(0x200D, 0, [IntPtr]1200, $SPIF)
$okOrient = [WinFonts]::SystemParametersInfoW(0x2013, 0, [IntPtr]1, $SPIF)

$res = [UIntPtr]::Zero
[void][WinFonts]::SendMessageTimeoutW([IntPtr]0xffff, 0x001A, [UIntPtr]::Zero, 'WindowMetrics', 0x0002, 2000, [ref]$res)
[void][WinFonts]::SendMessageTimeoutW([IntPtr]0xffff, 0x001A, [UIntPtr]::Zero, 'ImmersiveColorSet', 0x0002, 2000, [ref]$res)

"DPI=$dpi lfH=$lfH cbSize=$($ncm.cbSize) okGet=$okGet okNcm=$okNcm okIcon=$okIcon okShadow=$okShadow okSmooth=$okSmooth okType=$okType okGamma=$okGamma okOrient=$okOrient" |
    Out-File -FilePath 'C:\Aurora\fix-fonts-session1.log' -Encoding ascii
'@ | Set-Content -Path $helperPath -Encoding ascii

Remove-Item 'C:\Aurora\fix-fonts-session1.log' -Force -ErrorAction SilentlyContinue
$taskName = 'AuroraFixFontsOnce'
Unregister-ScheduledTask -TaskName $taskName -Confirm:$false -ErrorAction SilentlyContinue
$action = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File `"$helperPath`""
$principal = New-ScheduledTaskPrincipal -UserId $UserName -LogonType Interactive
$settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
Register-ScheduledTask -TaskName $taskName -Action $action -Principal $principal -Settings $settings -Force | Out-Null
Start-ScheduledTask -TaskName $taskName
Start-Sleep -Seconds 5
Unregister-ScheduledTask -TaskName $taskName -Confirm:$false -ErrorAction SilentlyContinue
if (Test-Path 'C:\Aurora\fix-fonts-session1.log') {
    $rawLog = Get-Content 'C:\Aurora\fix-fonts-session1.log' -Raw
    Write-Host ("Session1 helper: " + ($(if ($rawLog) { $rawLog.Trim() } else { '<empty>' })))
} else {
    Write-Host 'Session1 helper: NO LOG (user may not be logged into Session 1; registry baseline applied)'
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
Write-Host ("AppliedDPI=$($vm.AppliedDPI) MenuHeight=$($vm.MenuHeight) CaptionHeight=$($vm.CaptionHeight)")
foreach ($k in 'CaptionFont','IconFont','MenuFont','MessageFont','SmCaptionFont','StatusFont') {
    $b = $vm.$k
    if ($b -is [byte[]] -and $b.Length -ge 92) {
        $h = [BitConverter]::ToInt32($b, 0)
        $w = [BitConverter]::ToInt32($b, 16)
        $cs = $b[23]
        $q = $b[26]
        $face = [System.Text.Encoding]::Unicode.GetString($b, 28, 64).TrimEnd([char]0)
        Write-Host "  $k : H=$h W=$w CS=$cs Q=$q Face='$face'"
    } else {
        Write-Host "  $k : <invalid>"
    }
}
Write-Host ("EnableTransparency=" + (Get-ItemProperty $persPath).EnableTransparency)
Write-Host ("FontSmoothingGamma=" + (Get-ItemProperty $deskPath).FontSmoothingGamma)
Get-Process explorer,NotchGuard -ErrorAction SilentlyContinue | Format-Table Name,Id,SessionId -AutoSize
Write-Host '=== DONE ==='
