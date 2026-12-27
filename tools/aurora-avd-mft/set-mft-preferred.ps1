<#
.SYNOPSIS
    Toggle Apple Silicon hardware video decoders (AuroraVideoDecMft.dll) as default
    Windows Media Foundation Preferred decoders (with backup and one-command restore).
#>
param(
    [switch]$Status,
    [switch]$Enable,
    [switch]$Restore,
    [string[]]$Codecs = @("H264", "HEVC", "VP9")
)

$ErrorActionPreference = "Stop"
$PrefPath = "HKLM:\SOFTWARE\Classes\MediaFoundation\Transforms\Preferred"
$PrefSubKey = "SOFTWARE\Classes\MediaFoundation\Transforms\Preferred"
$BackupPath = "C:\ProgramData\Aurora\mft-preferred-backup.json"

$CodecMap = [ordered]@{
    "H264" = @(
        @{ Name = "MFVideoFormat_H264";    Subtype = "{34363248-0000-0010-8000-00AA00389B71}"; Clsid = "{A5D81420-4832-4634-8001-4155524F5241}" },
        @{ Name = "MFVideoFormat_H264_ES"; Subtype = "{3F40F4F0-5622-4FF8-B6D8-A17A584BEE5E}"; Clsid = "{A5D81420-4832-4634-8001-4155524F5241}" }
    )
    "HEVC" = @(
        @{ Name = "MFVideoFormat_HEVC";    Subtype = "{43564548-0000-0010-8000-00AA00389B71}"; Clsid = "{A5D81420-4845-5643-8002-4155524F5241}" }
    )
    "VP9" = @(
        @{ Name = "MFVideoFormat_VP90";    Subtype = "{30395056-0000-0010-8000-00AA00389B71}"; Clsid = "{A5D81420-5650-3930-8003-4155524F5241}" }
    )
}

function Enable-AdminWriteOnPreferred {
    Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class RegPriv {
    [DllImport("advapi32.dll", SetLastError = true)]
    static extern bool OpenProcessToken(IntPtr h, uint access, out IntPtr tok);
    [DllImport("advapi32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern bool LookupPrivilegeValue(string host, string name, out long luid);
    [StructLayout(LayoutKind.Sequential, Pack = 1)]
    struct TP { public int Count; public long Luid; public int Attr; }
    [DllImport("advapi32.dll", SetLastError = true)]
    static extern bool AdjustTokenPrivileges(IntPtr tok, bool disAll, ref TP tp, int len, IntPtr prev, IntPtr retLen);
    [DllImport("kernel32.dll")]
    static extern IntPtr GetCurrentProcess();
    [DllImport("kernel32.dll")]
    static extern bool CloseHandle(IntPtr h);
    public static void Enable(string priv) {
        IntPtr tok;
        if (!OpenProcessToken(GetCurrentProcess(), 0x28, out tok))
            throw new System.ComponentModel.Win32Exception();
        try {
            TP tp; tp.Count = 1; tp.Attr = 2;
            if (!LookupPrivilegeValue(null, priv, out tp.Luid))
                throw new System.ComponentModel.Win32Exception();
            if (!AdjustTokenPrivileges(tok, false, ref tp, 0, IntPtr.Zero, IntPtr.Zero))
                throw new System.ComponentModel.Win32Exception();
        } finally { CloseHandle(tok); }
    }
}
"@ -EA SilentlyContinue
    [RegPriv]::Enable("SeTakeOwnershipPrivilege")
    [RegPriv]::Enable("SeRestorePrivilege")

    $admins = New-Object System.Security.Principal.SecurityIdentifier("S-1-5-32-544")
    $base = [Microsoft.Win32.Registry]::LocalMachine
    $key = $base.OpenSubKey($PrefSubKey,
        [Microsoft.Win32.RegistryKeyPermissionCheck]::ReadWriteSubTree,
        [System.Security.AccessControl.RegistryRights]::TakeOwnership)
    if ($null -eq $key) {
        throw "Cannot open $PrefSubKey for TakeOwnership"
    }
    try {
        $acl = $key.GetAccessControl([System.Security.AccessControl.AccessControlSections]::Owner)
        $acl.SetOwner($admins)
        $key.SetAccessControl($acl)
    } finally {
        $key.Close()
    }
    $key = $base.OpenSubKey($PrefSubKey,
        [Microsoft.Win32.RegistryKeyPermissionCheck]::ReadWriteSubTree,
        [System.Security.AccessControl.RegistryRights]::ChangePermissions)
    try {
        $acl = $key.GetAccessControl()
        $rule = New-Object System.Security.AccessControl.RegistryAccessRule(
            $admins,
            [System.Security.AccessControl.RegistryRights]::FullControl,
            [System.Security.AccessControl.InheritanceFlags]::None,
            [System.Security.AccessControl.PropagationFlags]::None,
            [System.Security.AccessControl.AccessControlType]::Allow)
        $acl.SetAccessRule($rule)
        $key.SetAccessControl($acl)
    } finally {
        $key.Close()
    }
}

function Show-Status {
    $props = Get-ItemProperty $PrefPath -EA Stop
    Write-Output "Key: $PrefPath"
    Write-Output ("Backup: " + ($(if (Test-Path $BackupPath) { "EXISTS ($BackupPath)" } else { "NONE" })))
    foreach ($c in $CodecMap.Keys) {
        foreach ($e in $CodecMap[$c]) {
            $p = $props.PSObject.Properties[$e.Subtype]
            $cur = if ($null -ne $p) { $p.Value } else { "<absent>" }
            $mark = if ($cur -ieq $e.Clsid) { "[AURORA_HW]" } else { "[SYSTEM]" }
            Write-Output ("  {0,-22} {1} = {2} {3}" -f $e.Name, $e.Subtype, $cur, $mark)
        }
    }
}

function Ensure-Backup {
    if (Test-Path $BackupPath) {
        return
    }
    $dir = Split-Path -Parent $BackupPath
    if (-not (Test-Path $dir)) {
        New-Item -ItemType Directory -Path $dir -Force | Out-Null
    }
    $props = Get-ItemProperty $PrefPath -EA Stop
    $bak = [ordered]@{}
    foreach ($c in $CodecMap.Keys) {
        foreach ($e in $CodecMap[$c]) {
            $p = $props.PSObject.Properties[$e.Subtype]
            $bak[$e.Subtype] = if ($null -ne $p) { [string]$p.Value } else { $null }
        }
    }
    $bak | ConvertTo-Json | Set-Content -Path $BackupPath -Encoding UTF8
    Write-Output "Saved backup to $BackupPath"
}

if ($Enable) {
    Ensure-Backup
    try {
        $k = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey($PrefSubKey, $true)
        if ($null -eq $k) { throw "No write access" }
        $k.Close()
    } catch {
        Enable-AdminWriteOnPreferred
    }
    $k = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey($PrefSubKey, $true)
    try {
        foreach ($c in $Codecs) {
            $cu = $c.ToUpperInvariant()
            if (-not $CodecMap.Contains($cu)) {
                throw "Unknown codec: $c (expected H264, HEVC, VP9)"
            }
            foreach ($e in $CodecMap[$cu]) {
                $k.SetValue($e.Subtype, $e.Clsid, [Microsoft.Win32.RegistryValueKind]::String)
                Write-Output "SET $($e.Name) $($e.Subtype) => $($e.Clsid)"
            }
        }
    } finally {
        $k.Close()
    }
    Show-Status
} elseif ($Restore) {
    if (-not (Test-Path $BackupPath)) {
        throw "Backup not found: $BackupPath"
    }
    try {
        $k = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey($PrefSubKey, $true)
        if ($null -eq $k) { throw "No write access" }
        $k.Close()
    } catch {
        Enable-AdminWriteOnPreferred
    }
    $bak = Get-Content -Path $BackupPath -Raw | ConvertFrom-Json
    $k = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey($PrefSubKey, $true)
    try {
        foreach ($c in $Codecs) {
            $cu = $c.ToUpperInvariant()
            if (-not $CodecMap.Contains($cu)) {
                throw "Unknown codec: $c (expected H264, HEVC, VP9)"
            }
            foreach ($e in $CodecMap[$cu]) {
                $prop = $bak.PSObject.Properties[$e.Subtype]
                if ($null -eq $prop -or $null -eq $prop.Value) {
                    $k.DeleteValue($e.Subtype, $false)
                    Write-Output "DEL $($e.Name) $($e.Subtype)"
                } else {
                    $k.SetValue($e.Subtype, [string]$prop.Value, [Microsoft.Win32.RegistryValueKind]::String)
                    Write-Output "RESTORE $($e.Name) $($e.Subtype) => $($prop.Value)"
                }
            }
        }
    } finally {
        $k.Close()
    }
    Show-Status
} else {
    Show-Status
}
