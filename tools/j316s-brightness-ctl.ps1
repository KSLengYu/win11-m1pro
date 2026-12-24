# SPDX-License-Identifier: MIT
<#
.SYNOPSIS
    Screen brightness control, runtime telemetry diagnostic, and ALS lux curve helper for J316s.

.DESCRIPTION
    Works over standard WMI (root/wmi WmiMonitorBrightness / WmiMonitorBrightnessMethods)
    and inspects AppleDisplay's runtime telemetry blob under ACPI\NTAS0024\0.
#>
[CmdletBinding(DefaultParameterSetName = 'Get')]
param(
    [Parameter(ParameterSetName = 'Get')]
    [switch]$Get,

    [Parameter(ParameterSetName = 'Set', Mandatory = $true)]
    [ValidateRange(0, 100)]
    [int]$Set,

    [Parameter(ParameterSetName = 'Step', Mandatory = $true)]
    [ValidateRange(-100, 100)]
    [int]$Step,

    [Parameter(ParameterSetName = 'Diag')]
    [switch]$Diag,

    [Parameter(ParameterSetName = 'Lux', Mandatory = $true)]
    [ValidateRange(0, 200000)]
    [double]$LuxToPercent
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Get-AlsPercent([double]$lux) {
    # Pure log-lux curve: 2..10000 lux -> 8..100%
    if ($lux -le 2.0) { return 8 }
    if ($lux -ge 10000.0) { return 100 }
    $logMin = [Math]::Log10(2.0)
    $logMax = [Math]::Log10(10000.0)
    $t = ([Math]::Log10($lux) - $logMin) / ($logMax - $logMin)
    $pct = [int][Math]::Round(8.0 + $t * 92.0)
    if ($pct -lt 8) { $pct = 8 }
    if ($pct -gt 100) { $pct = 100 }
    return $pct
}

function Set-MonitorBrightness([int]$level) {
    if ($level -lt 0) { $level = 0 }
    if ($level -gt 100) { $level = 100 }
    $methods = Get-CimInstance -Namespace root/wmi -ClassName WmiMonitorBrightnessMethods
    if (-not $methods) {
        throw 'WmiMonitorBrightnessMethods unavailable (check ACPI\NTAS0024 status).'
    }
    foreach ($m in $methods) {
        Invoke-CimMethod -InputObject $m -MethodName WmiSetBrightness -Arguments @{ Timeout = [uint32]1; Brightness = [byte]$level } | Out-Null
    }
    Write-Output "Brightness set to $level%"
}

switch ($PSCmdlet.ParameterSetName) {
    'Get' {
        $b = Get-CimInstance -Namespace root/wmi -ClassName WmiMonitorBrightness
        if (-not $b) {
            throw 'WmiMonitorBrightness unavailable (check ACPI\NTAS0024 status).'
        }
        foreach ($item in $b) {
            Write-Output ("Instance={0} Current={1}% Levels={2}" -f $item.InstanceName, $item.CurrentBrightness, $item.Levels)
        }
    }
    'Set' {
        Set-MonitorBrightness -level $Set
    }
    'Step' {
        $b = Get-CimInstance -Namespace root/wmi -ClassName WmiMonitorBrightness | Select-Object -First 1
        if (-not $b) {
            throw 'WmiMonitorBrightness unavailable (check ACPI\NTAS0024 status).'
        }
        $target = [int]$b.CurrentBrightness + $Step
        Set-MonitorBrightness -level $target
    }
    'Lux' {
        Write-Output (Get-AlsPercent -lux $LuxToPercent)
    }
    'Diag' {
        $sw = (Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\NTAS0024\0' -ErrorAction SilentlyContinue).Driver
        if ($sw) {
            $cls = Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Control\Class\$sw" -ErrorAction SilentlyContinue
            $par = Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Control\Class\$sw\Parameters" -ErrorAction SilentlyContinue
            Write-Output ("DriverVersion={0}" -f $cls.DriverVersion)
            Write-Output ("AppleDisplayDcpClientMode={0}" -f $cls.AppleDisplayDcpClientMode)
            Write-Output ("EnableBrightnessV1={0}" -f $par.EnableBrightnessV1)
            Write-Output ("EnableDcpTakeover={0}" -f $par.EnableDcpTakeover)
        }
        $dp = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\NTAS0024\0\Device Parameters' -ErrorAction SilentlyContinue
        $raw = $dp.AppleDisplayRuntimeTelemetryV1
        if (-not $raw -or $raw.Length -lt 416) {
            Write-Warning ("AppleDisplayRuntimeTelemetryV1 missing or short (len={0})" -f ($(if ($raw) { $raw.Length } else { 0 })))
            return
        }
        $sig = [System.Text.Encoding]::ASCII.GetString($raw, 0, 4)
        $ver = [BitConverter]::ToUInt32($raw, 4)
        $sz = [BitConverter]::ToUInt32($raw, 8)
        # Exact offsetof() fields from apple_display_runtime_telemetry_v1 (v5, 424 bytes)
        $queries      = [BitConverter]::ToUInt32($raw, 364)
        $rejections   = [BitConverter]::ToUInt32($raw, 368)
        $getPossible  = [BitConverter]::ToUInt32($raw, 372)
        $getCalls     = [BitConverter]::ToUInt32($raw, 376)
        $setCalls     = [BitConverter]::ToUInt32($raw, 380)
        $setFailures  = [BitConverter]::ToUInt32($raw, 384)
        $lastStatus   = [BitConverter]::ToUInt32($raw, 388)
        $desiredPct   = [BitConverter]::ToUInt32($raw, 392)
        $desiredNits  = [BitConverter]::ToUInt32($raw, 396)
        $desiredDac   = [BitConverter]::ToUInt32($raw, 400)
        $appliedPct   = [BitConverter]::ToUInt32($raw, 404)
        $appliedNits  = [BitConverter]::ToUInt32($raw, 408)
        $appliedDac   = [BitConverter]::ToUInt32($raw, 412)
        $pending      = if ($raw.Length -ge 420) { [BitConverter]::ToUInt32($raw, 416) } else { $null }
        $applyCount   = if ($raw.Length -ge 424) { [BitConverter]::ToUInt32($raw, 420) } else { $null }
        Write-Output ("ADRT v{0} sig={1} size={2} len={3}" -f $ver, $sig, $sz, $raw.Length)
        Write-Output ("queries={0} rejections={1} get_possible={2} get={3} set={4} set_fail={5} last_status=0x{6:X8}" -f $queries, $rejections, $getPossible, $getCalls, $setCalls, $setFailures, $lastStatus)
        Write-Output ("desired: {0}% / {1} nits / DAC=0x{2:X8}" -f $desiredPct, $desiredNits, $desiredDac)
        Write-Output ("applied: {0}% / {1} nits / DAC=0x{2:X8} pending={3} apply_count={4}" -f $appliedPct, $appliedNits, $appliedDac, $pending, $applyCount)
    }
}
