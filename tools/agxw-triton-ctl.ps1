<#
.SYNOPSIS
    Manage AppleAgxWddm Triton D3D11 admission (AgxwFirstDrawAllowList / AgxwFirstDrawAll).
    Refuses dwm.exe and full paths.
#>
param(
    [switch]$Status,
    [string]$Add,
    [string]$Remove,
    [switch]$EnableAll,
    [switch]$DisableAll,
    [switch]$Reset
)

$ErrorActionPreference = "Stop"
$ClassKey = "HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}\0000"

function Test-ValidExeName([string]$name) {
    if ([string]::IsNullOrWhiteSpace($name)) {
        throw "Empty executable name"
    }
    $n = $name.Trim()
    if ($n.Contains('\') -or $n.Contains('/') -or $n.Contains(';')) {
        throw "Use pure basename only (no slashes or semicolons): $n"
    }
    if ($n -ieq "dwm.exe") {
        throw "Refusing to add dwm.exe to AgxwFirstDrawAllowList"
    }
    return $n
}

function Get-AllowEntries {
    $p = Get-ItemProperty $ClassKey -EA Stop
    $raw = [string]$p.AgxwFirstDrawAllowList
    if ([string]::IsNullOrWhiteSpace($raw)) { return @() }
    return @($raw.Split(';') | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne "" })
}

function Set-AllowEntries([string[]]$entries) {
    $val = ($entries -join ';')
    Set-ItemProperty -Path $ClassKey -Name "AgxwFirstDrawAllowList" -Value $val -Type String
}

function Show-Status {
    $p = Get-ItemProperty $ClassKey -EA Stop
    $all = if ($null -ne $p.AgxwFirstDrawAll) { $p.AgxwFirstDrawAll } else { 0 }
    Write-Output "Key=$ClassKey"
    Write-Output "AgxwFirstDrawAll=$all"
    Write-Output "AgxwFirstDrawAllowList=$($p.AgxwFirstDrawAllowList)"
}

if ($Reset) {
    Set-ItemProperty -Path $ClassKey -Name "AgxwFirstDrawAll" -Value 0 -Type DWord
    Set-AllowEntries @("obs64.exe", "explorer.exe")
    Show-Status
} elseif ($EnableAll) {
    Set-ItemProperty -Path $ClassKey -Name "AgxwFirstDrawAll" -Value 1 -Type DWord
    Show-Status
} elseif ($DisableAll) {
    Set-ItemProperty -Path $ClassKey -Name "AgxwFirstDrawAll" -Value 0 -Type DWord
    Show-Status
} elseif ($Add) {
    $name = Test-ValidExeName $Add
    $entries = [System.Collections.Generic.List[string]]::new()
    foreach ($e in (Get-AllowEntries)) {
        if ($e -ine $name) { $entries.Add($e) }
    }
    $entries.Add($name)
    Set-AllowEntries $entries.ToArray()
    Show-Status
} elseif ($Remove) {
    $name = $Remove.Trim()
    $entries = @(Get-AllowEntries | Where-Object { $_ -ine $name })
    Set-AllowEntries $entries
    Show-Status
} else {
    Show-Status
}
