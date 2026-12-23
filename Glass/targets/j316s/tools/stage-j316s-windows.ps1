# SPDX-License-Identifier: MIT
<#
.SYNOPSIS
    Stage test certificates, J316s baseline drivers, and vendor firmware on Windows 11 ARM64.

.DESCRIPTION
    Run as Administrator inside Windows 11 ARM64 on J316s (MacBook Pro 16" M1 Pro).
    Verifies Test Signing is enabled, optionally trusts a self-signed test certificate,
    installs driver .inf packages via pnputil, optionally invokes Glass's
    stage-aurora-vendorfw.ps1, and verifies the BCM4387/madagascar wireless manifest.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $false)]
    [string]$DriverRoot,

    [Parameter(Mandatory = $false)]
    [string]$CertPath,

    [Parameter(Mandatory = $false)]
    [string]$VendorFwDir,

    [Parameter(Mandatory = $false)]
    [string]$WirelessManifest = 'C:\NTASI\wireless\manifest.json',

    [switch]$CheckOnly
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = New-Object Security.Principal.WindowsPrincipal($identity)
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Run this script from an elevated (Administrator) PowerShell session.'
}

Write-Host '=== 1. Test Signing Check ==='
$bcd = & bcdedit /enum '{current}' 2>&1 | Out-String
if ($bcd -match 'testsigning\s+Yes') {
    Write-Host 'OK: testsigning is enabled on {current}.'
} else {
    Write-Warning 'testsigning is NOT enabled. Run: bcdedit /set testsigning on  (then reboot).'
}

if (-not $CheckOnly -and $CertPath) {
    Write-Host "=== 2. Import Test Certificate: $CertPath ==="
    if (-not (Test-Path -LiteralPath $CertPath)) {
        throw "Certificate not found: $CertPath"
    }
    Import-Certificate -FilePath $CertPath -CertStoreLocation 'Cert:\LocalMachine\Root' | Out-Null
    Import-Certificate -FilePath $CertPath -CertStoreLocation 'Cert:\LocalMachine\TrustedPublisher' | Out-Null
    Write-Host 'OK: Certificate imported into LocalMachine\Root and LocalMachine\TrustedPublisher.'
}

if (-not $CheckOnly -and $DriverRoot) {
    Write-Host "=== 3. Install J316s Baseline Drivers from $DriverRoot ==="
    if (-not (Test-Path -LiteralPath $DriverRoot)) {
        throw "DriverRoot not found: $DriverRoot"
    }
    $infs = Get-ChildItem -LiteralPath $DriverRoot -Filter '*.inf' -Recurse | Sort-Object FullName
    if ($infs.Count -eq 0) {
        Write-Warning "No .inf files found under $DriverRoot"
    }
    foreach ($inf in $infs) {
        Write-Host "Installing $($inf.FullName)..."
        & pnputil /add-driver $inf.FullName /install
        if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne 259 -and $LASTEXITCODE -ne 3010) {
            Write-Warning "pnputil exited $LASTEXITCODE for $($inf.Name)"
        }
    }
}

if (-not $CheckOnly -and $VendorFwDir) {
    Write-Host "=== 4. Stage Aurora vendorfw from $VendorFwDir ==="
    $stageScript = Join-Path (Split-Path (Split-Path (Split-Path $PSScriptRoot -Parent) -Parent) -Parent) 'tools\stage-aurora-vendorfw.ps1'
    if (Test-Path -LiteralPath $stageScript) {
        & $stageScript -VendorFwDir $VendorFwDir
    } else {
        Write-Warning "Could not locate $stageScript; run Glass\tools\stage-aurora-vendorfw.ps1 manually."
    }
}

Write-Host "=== 5. Check BCM4387 Wireless Manifest ($WirelessManifest) ==="
if (Test-Path -LiteralPath $WirelessManifest) {
    $raw = Get-Content -LiteralPath $WirelessManifest -Raw
    if ($raw -match '4387' -or $raw -match 'madagascar') {
        Write-Host 'OK: Wireless manifest references BCM4387 / madagascar.'
    } else {
        Write-Warning 'Wireless manifest exists but does not mention 4387 or madagascar.'
    }
} else {
    Write-Warning "Missing $WirelessManifest (required by AppleBcmWifi for BCM4387 firmware)."
}

Write-Host 'J316s Windows staging check complete.'
