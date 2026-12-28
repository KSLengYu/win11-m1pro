#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Guided macOS-side one-click installer CLI for J316s Windows 11 ARM64.

Stdlib-only (Python 3.9+ compatible). Subcommands:
  preflight          Inspect host model, macOS version, and APFS resize limits.
  plan               Compute and validate WINESP / WINDOWS / WINSRC partition layout.
  extract-firmware   Extract machine-specific BCM4387, ISP, and ALS blobs on macOS.
  verify-bundle      Check driver INF/SYS/CAT presence, SHA-256 manifest, and .pfx leaks.
  generate-postboot  Emit an idempotent two-phase Windows Administrator PowerShell script.
  stage-recovery     Validate/stage native AppKit 1TR recovery app + .IAPhysicalMedia.
  audit-windows      Audit a live Windows target over SSH or from a JSON snapshot.
  apply              Run full preflight + extract + verify + disk prep + recovery staging.
  uninstall          Safe uninstaller & lossless APFS reclaim (defaults to --dry-run).
  wizard             Interactive Chinese guided installer menu.
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import math
import plistlib
import re
import subprocess
import sys
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

MIB = 1024 * 1024
GIB = 1024 * 1024 * 1024

SCRIPT_DIR = Path(__file__).resolve().parent
if str(SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(SCRIPT_DIR))

import firmware_extract  # noqa: E402
import recovery_stage  # noqa: E402
import uninstall  # noqa: E402

REPO_ROOT = SCRIPT_DIR.parent.parent
DEFAULT_MANIFEST = SCRIPT_DIR / "manifest.j316s.json"
DEFAULT_PREPARE_SCRIPT = REPO_ROOT / "Glass" / "targets" / "j316s" / "tools" / "prepare-disk-j316s.sh"
DEFAULT_ENROLL_SCRIPT = REPO_ROOT / "aura" / "tools" / "recovery" / "enroll-stage1.sh"
FORBIDDEN_KEY_EXTS = (".pfx", ".p12", ".key", ".pem")


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        while True:
            chunk = fh.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def load_manifest(path: Path = DEFAULT_MANIFEST) -> Dict[str, Any]:
    with path.open("r", encoding="utf-8") as fh:
        data = json.load(fh)
    if data.get("schema") != "aurora.installer.j316s.v1":
        raise ValueError(f"Unsupported manifest schema: {data.get('schema')!r}")
    return data


def detect_host() -> Dict[str, str]:
    def _run(cmd: List[str]) -> str:
        try:
            return subprocess.check_output(cmd, text=True, stderr=subprocess.DEVNULL).strip()
        except Exception:
            return "unknown"

    return {
        "model": _run(["sysctl", "-n", "hw.model"]),
        "macos_version": _run(["sw_vers", "-productVersion"]),
        "macos_build": _run(["sw_vers", "-buildVersion"]),
        "arch": _run(["uname", "-m"]),
    }


def probe_internal_disk() -> Dict[str, Any]:
    disk_plist = plistlib.loads(subprocess.check_output(["diskutil", "list", "-plist", "internal"]))
    whole_disks = disk_plist.get("WholeDisks", [])
    if not whole_disks:
        raise RuntimeError("No internal whole disks found")
    phys = whole_disks[0]
    phys_info = plistlib.loads(subprocess.check_output(["diskutil", "info", "-plist", phys]))
    all_disks = disk_plist.get("AllDisksAndPartitions", [])
    phys_entry = next((d for d in all_disks if d.get("DeviceIdentifier") == phys), None)
    if not phys_entry:
        raise RuntimeError(f"Partition list missing for {phys}")
    parts = phys_entry.get("Partitions", [])
    apfs_parts = [p for p in parts if p.get("Content") == "Apple_APFS"]
    if not apfs_parts:
        raise RuntimeError(f"No Apple_APFS container found on {phys}")
    main_apfs = max(apfs_parts, key=lambda p: int(p.get("Size", 0)))
    limits_out = subprocess.check_output(
        ["diskutil", "apfs", "resizeContainer", main_apfs["DeviceIdentifier"], "limits"],
        text=True,
    )

    def _parse_limit(label: str) -> int:
        m = re.search(rf"{re.escape(label)}.*?\((\d+)\s+Bytes\)", limits_out)
        return int(m.group(1)) if m else 0

    return {
        "phys_disk": phys,
        "total_bytes": int(phys_info["TotalSize"]),
        "main_apfs_id": main_apfs["DeviceIdentifier"],
        "main_apfs_bytes": int(main_apfs["Size"]),
        "min_bytes": _parse_limit("Minimum (constrained"),
        "rec_min_bytes": _parse_limit("Recommended minimum"),
        "partitions": [
            {
                "id": p.get("DeviceIdentifier", ""),
                "content": p.get("Content", ""),
                "name": p.get("VolumeName", ""),
                "size": int(p.get("Size", 0)),
            }
            for p in parts
        ],
    }


def compute_partition_plan(
    disk: Dict[str, Any],
    manifest: Dict[str, Any],
    model: str,
    windows_total_mb: Optional[int] = None,
    esp_mib: Optional[int] = None,
    src_mib: Optional[int] = None,
    force_model: bool = False,
    standalone_winpe: bool = False,
    boot_wim_bytes: int = 0,
) -> Tuple[Optional[Dict[str, Any]], List[str]]:
    errors: List[str] = []
    target_model = manifest["target"]["model"]
    if model != target_model and not force_model:
        errors.append(f"Host model {model!r} != target {target_model!r} (pass --force-model to override)")

    cfg = manifest["disk"]
    total_mb = windows_total_mb if windows_total_mb is not None else int(cfg["default_windows_total_mb"])
    if esp_mib is not None:
        esp = esp_mib
    elif standalone_winpe:
        winpe_base = int(cfg.get("winpe_esp_mib", 1024))
        dynamic = math.ceil(boot_wim_bytes / MIB) + 192 if boot_wim_bytes > 0 else 0
        esp = max(winpe_base, dynamic)
    else:
        esp = int(cfg["esp_mib"])
    src = src_mib if src_mib is not None else int(cfg["src_mib"])
    min_win_gib = int(cfg["min_windows_gib"])
    margin_gib = int(cfg["apfs_safety_margin_gib"])

    if esp < 256:
        errors.append(f"WINESP size {esp} MiB is too small (minimum 256 MiB)")
    if src < 4096:
        errors.append(f"WINSRC size {src} MiB is too small (minimum 4096 MiB)")

    main_apfs_bytes = int(disk["main_apfs_bytes"])
    total_bytes = int(disk["total_bytes"])
    min_bytes = int(disk.get("min_bytes") or 0)
    rec_min_bytes = int(disk.get("rec_min_bytes") or 0)

    carve_bytes = total_mb * MIB
    target_apfs_bytes = ((main_apfs_bytes - carve_bytes) // MIB) * MIB
    esp_bytes = esp * MIB
    src_bytes = src * MIB
    windows_bytes = ((main_apfs_bytes - target_apfs_bytes - esp_bytes - src_bytes) // MIB) * MIB

    if target_apfs_bytes <= 0:
        errors.append("Computed macOS APFS size is non-positive")
    if windows_bytes < min_win_gib * GIB:
        errors.append(
            f"Computed WINDOWS partition ({windows_bytes / GIB:.2f} GiB) is below {min_win_gib} GiB minimum"
        )
    if rec_min_bytes > 0 and target_apfs_bytes < rec_min_bytes:
        errors.append(
            f"Target macOS APFS ({target_apfs_bytes / GIB:.2f} GiB) is below Apple recommended min ({rec_min_bytes / GIB:.2f} GiB)"
        )
    if min_bytes > 0 and target_apfs_bytes < min_bytes + margin_gib * GIB:
        errors.append(
            f"Target macOS APFS ({target_apfs_bytes / GIB:.2f} GiB) violates hard min + {margin_gib} GiB margin ({(min_bytes + margin_gib * GIB) / GIB:.2f} GiB)"
        )

    plan = {
        "phys_disk": disk["phys_disk"],
        "total_bytes": total_bytes,
        "main_apfs_id": disk["main_apfs_id"],
        "old_apfs_bytes": main_apfs_bytes,
        "new_apfs_bytes": target_apfs_bytes,
        "carved_bytes": main_apfs_bytes - target_apfs_bytes,
        "winesp_mib": esp,
        "windows_bytes": windows_bytes,
        "winsrc_mib": src,
        "standalone_winpe": bool(standalone_winpe),
        "untouched_content_types": cfg["forbidden_content_types"],
    }
    return (None, errors) if errors else (plan, [])


def verify_driver_bundle(
    drivers_dir: Path,
    manifest: Dict[str, Any],
    aura_dir: Optional[Path] = None,
    iso_path: Optional[Path] = None,
) -> Dict[str, Any]:
    errors: List[str] = []
    warnings: List[str] = []
    found_rows: List[Dict[str, Any]] = []

    if not drivers_dir.is_dir():
        return {"ok": False, "errors": [f"drivers_dir does not exist: {drivers_dir}"], "warnings": [], "drivers": []}

    all_files = [p for p in drivers_dir.rglob("*") if p.is_file()]
    pfx_files = [str(p.relative_to(drivers_dir)) for p in all_files if p.suffix.lower() in FORBIDDEN_KEY_EXTS]
    if pfx_files:
        errors.append(f"Private key/certificate files found in driver bundle (refused): {', '.join(sorted(pfx_files))}")

    by_lower: Dict[str, List[Path]] = {}
    for p in all_files:
        by_lower.setdefault(p.name.lower(), []).append(p)

    sys_only = set(manifest.get("sys_only_drivers", ["HalExtAppleInterruptController", "AppleTso", "AppleCpuFreqPep"]))
    for tier in manifest["tiers"]:
        is_optional = bool(tier.get("optional", False))
        for drv in tier["drivers"]:
            stem = drv.lower()
            has_inf = f"{stem}.inf" in by_lower
            has_sys_or_dll = (f"{stem}.sys" in by_lower) or (f"{stem}.dll" in by_lower)
            has_cat = f"{stem}.cat" in by_lower
            ok = has_inf and has_sys_or_dll and has_cat
            if drv in sys_only:
                ok = has_sys_or_dll
            elif drv == "AppleAopMicApo":
                # AppleAopMicApo.dll may ship inside AppleAopAudio package (co-installed by AppleAopAudio.inf).
                if not ok and ("appleaopmicapo.dll" in by_lower and "appleaopaudio.inf" in by_lower):
                    ok = True
                    has_inf = True
                    has_cat = "appleaopaudio.cat" in by_lower
            row = {
                "tier": tier["name"],
                "driver": drv,
                "optional": is_optional,
                "inf": has_inf,
                "binary": has_sys_or_dll,
                "cat": has_cat,
                "ok": ok,
            }
            found_rows.append(row)
            if not ok:
                msg = f"Missing/incomplete {tier['name']} driver {drv} (inf={has_inf}, bin={has_sys_or_dll}, cat={has_cat})"
                if is_optional:
                    warnings.append(msg)
                else:
                    errors.append(msg)

    if aura_dir is not None:
        if not aura_dir.is_dir():
            errors.append(f"aura_dir does not exist: {aura_dir}")
        else:
            for req_name in ("aura-stage1-boot.macho", "aura-stage1.bin"):
                if not (aura_dir / req_name).is_file():
                    errors.append(f"Missing aura artifact: {aura_dir / req_name}")

    if iso_path is not None and not iso_path.exists():
        errors.append(f"ISO/WIM path does not exist: {iso_path}")

    return {"ok": len(errors) == 0, "errors": errors, "warnings": warnings, "drivers": found_rows}


def verify_offline_bundle(bundle_dir: Path, manifest: Dict[str, Any]) -> Dict[str, Any]:
    """Verify an assembled offline bundle directory: no key leaks, SHA-256 manifest, driver/aura/mu checks."""
    errors: List[str] = []
    warnings: List[str] = []

    if not bundle_dir.is_dir():
        return {"ok": False, "errors": [f"bundle_dir does not exist: {bundle_dir}"], "warnings": [], "drivers": []}

    all_files = [p for p in bundle_dir.rglob("*") if p.is_file()]
    leaked = [str(p.relative_to(bundle_dir)) for p in all_files if p.suffix.lower() in FORBIDDEN_KEY_EXTS]
    if leaked:
        errors.append(f"Private key/certificate files leaked in bundle (refused): {', '.join(sorted(leaked))}")

    bm_path = bundle_dir / "bundle-manifest.json"
    if not bm_path.is_file():
        errors.append(f"Missing bundle-manifest.json in {bundle_dir}")
    else:
        try:
            bm = json.loads(bm_path.read_text(encoding="utf-8"))
        except Exception as exc:
            errors.append(f"Malformed bundle-manifest.json: {exc}")
            bm = None
        if isinstance(bm, dict):
            if bm.get("schema") != "aurora.bundle.j316s.v1":
                errors.append(f"Unsupported bundle-manifest schema: {bm.get('schema')!r}")
            files_list = bm.get("files", [])
            if not isinstance(files_list, list) or not files_list:
                errors.append("bundle-manifest.json has no file entries")
            else:
                for entry in files_list:
                    rel = entry.get("path", "")
                    exp_sha = str(entry.get("sha256", "")).lower()
                    exp_size = int(entry.get("size", -1))
                    if not rel or rel.startswith("/") or ".." in Path(rel).parts:
                        errors.append(f"Unsafe relative path in bundle-manifest.json: {rel!r}")
                        continue
                    fp = bundle_dir / rel
                    if not fp.is_file():
                        errors.append(f"Manifest file missing from bundle: {rel}")
                        continue
                    actual_size = fp.stat().st_size
                    if exp_size >= 0 and actual_size != exp_size:
                        errors.append(f"Size mismatch for {rel}: expected {exp_size}, got {actual_size}")
                        continue
                    actual_sha = _sha256_file(fp)
                    if actual_sha != exp_sha:
                        errors.append(f"SHA-256 mismatch for {rel}: expected {exp_sha}, got {actual_sha}")

    drv_dir = bundle_dir / "drivers"
    aura_dir = bundle_dir / "aura"
    mu_dir = bundle_dir / "mu"
    drv_res = verify_driver_bundle(drv_dir, manifest, aura_dir=aura_dir)
    errors.extend(drv_res["errors"])
    warnings.extend(drv_res["warnings"])

    if not (aura_dir / "aura-windows-esp-stage2.bin").is_file():
        errors.append(f"Missing aura Stage 2 base image: {aura_dir / 'aura-windows-esp-stage2.bin'}")
    if not (mu_dir / "MACBOOKPRO16LATE2021_EFI.fd").is_file():
        errors.append(f"Missing Mu FD: {mu_dir / 'MACBOOKPRO16LATE2021_EFI.fd'}")

    return {
        "ok": len(errors) == 0,
        "errors": errors,
        "warnings": warnings,
        "drivers": drv_res["drivers"],
        "bundle_dir": str(bundle_dir),
    }


def render_postboot_ps1(manifest: Dict[str, Any]) -> str:
    """Emit idempotent two-phase Windows Administrator first-boot finishing script."""
    lines = [
        "# SPDX-License-Identifier: MIT",
        "# Generated by tools/j316s-installer/j316s-install.py for J316s (MacBookPro18,1 / T6000).",
        "# Run as Administrator on Windows 11 ARM64.",
        "# PROTECTED (never deleted by this script):",
        "#   - C:\\Windows\\ServiceState\\AppleMesaBio\\",
        "#   - C:\\ProgramData\\Aurora\\AppleNvram\\",
        "#   - oem20.inf (rollback package)",
        "[CmdletBinding()]",
        "param(",
        "    [Parameter(Mandatory = $false)]",
        "    [string]$DriverRoot = 'C:\\Aurora\\stage\\drivers',",
        "    [Parameter(Mandatory = $false)]",
        "    [string]$StageRoot = 'C:\\Aurora\\stage',",
        "    [ValidateSet('All', 'SetupComplete', 'FirstLogon')]",
        "    [string]$Phase = 'All',",
        "    [switch]$IncludeOptional,",
        "    [switch]$InstallRootPdos",
        ")",
        "",
        "Set-StrictMode -Version Latest",
        "$ErrorActionPreference = 'Stop'",
        "",
        "$id = [Security.Principal.WindowsIdentity]::GetCurrent()",
        "$pr = New-Object Security.Principal.WindowsPrincipal($id)",
        "if (-not $pr.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {",
        "    throw 'Run from an elevated (Administrator) PowerShell session.'",
        "}",
        "",
        "$AuroraDir = 'C:\\Aurora'",
        "$ToolsDir = 'C:\\Program Files\\Aurora'",
        "$FwAppleDir = 'C:\\Windows\\System32\\drivers\\aurora-firmware\\apple'",
        "$WirelessDir = 'C:\\NTASI\\wireless'",
        "New-Item -ItemType Directory -Path $AuroraDir -Force | Out-Null",
        "New-Item -ItemType Directory -Path $ToolsDir -Force | Out-Null",
        "",
        "function Test-IsProtectedPath([string]$p) {",
        "    $norm = $p.ToLowerInvariant()",
        "    return ($norm -like '*servicestate\\applemesabio*') -or ($norm -like '*programdata\\aurora\\applenvram*')",
        "}",
        "",
        "function Install-DriverByName([string]$name) {",
        "    if (-not (Test-Path -LiteralPath $DriverRoot)) { return }",
        "    $inf = Get-ChildItem -LiteralPath $DriverRoot -Filter \"$name.inf\" -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1",
        "    if (-not $inf) {",
        "        Write-Warning \"Driver INF not found: $name.inf\"",
        "        return",
        "    }",
        "    Write-Host \"Installing $($inf.FullName)...\"",
        "    & pnputil /add-driver $inf.FullName /install",
        "    if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne 259 -and $LASTEXITCODE -ne 3010) {",
        "        throw \"pnputil failed ($LASTEXITCODE) for $($inf.Name)\"",
        "    }",
        "}",
        "",
        "function Add-ToSystemPath([string]$dir) {",
        "    $cur = [Environment]::GetEnvironmentVariable('Path', 'Machine')",
        "    if (-not $cur) { $cur = '' }",
        "    $parts = $cur.Split(';', [StringSplitOptions]::RemoveEmptyEntries)",
        "    if ($parts -notcontains $dir) {",
        "        [Environment]::SetEnvironmentVariable('Path', (($parts + $dir) -join ';'), 'Machine')",
        "        Write-Host \"Added to system PATH: $dir\"",
        "    }",
        "}",
        "",
        "function Find-StagedTool([string]$name) {",
        "    foreach ($root in @((Join-Path $StageRoot 'tools'), $ToolsDir, $DriverRoot, $AuroraDir)) {",
        "        if (-not (Test-Path -LiteralPath $root)) { continue }",
        "        $hit = Get-ChildItem -LiteralPath $root -Filter $name -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1",
        "        if ($hit) { return $hit.FullName }",
        "    }",
        "    return $null",
        "}",
        "",
        "if ($Phase -eq 'All' -or $Phase -eq 'SetupComplete') {",
        "    Write-Host '=== 1. Test Signing & Certificate Check ==='",
        "    $bcd = & bcdedit /enum '{current}' 2>&1 | Out-String",
        "    if ($bcd -notmatch 'testsigning\\s+Yes') {",
        "        Write-Warning 'testsigning is NOT enabled. Run: bcdedit /set testsigning on'",
        "    }",
        "    if (Test-Path -LiteralPath 'C:\\Aurora\\certs') {",
        "        Get-ChildItem -LiteralPath 'C:\\Aurora\\certs' -Filter '*.cer' -ErrorAction SilentlyContinue | ForEach-Object {",
        "            if ($_.Name -like '*Intermediate*') {",
        "                & certutil.exe -addstore -f CA $_.FullName | Out-Null",
        "            } else {",
        "                & certutil.exe -addstore -f Root $_.FullName | Out-Null",
        "                & certutil.exe -addstore -f TrustedPublisher $_.FullName | Out-Null",
        "            }",
        "        }",
        "    }",
        "",
        "    Write-Host '=== 2. Stage Machine-Specific Firmware & Calibration ==='",
        "    $stagedWl = Join-Path $StageRoot 'wireless'",
        "    if (Test-Path -LiteralPath (Join-Path $stagedWl 'manifest.json')) {",
        "        New-Item -ItemType Directory -Path $WirelessDir -Force | Out-Null",
        "        Copy-Item -Path (Join-Path $stagedWl '*') -Destination $WirelessDir -Force",
        "        Write-Host \"Staged BCM4387 wireless firmware -> $WirelessDir\"",
        "    }",
        "    $stagedFwApple = Join-Path $StageRoot 'firmware\\apple'",
        "    if (Test-Path -LiteralPath $stagedFwApple) {",
        "        New-Item -ItemType Directory -Path $FwAppleDir -Force | Out-Null",
        "        Get-ChildItem -LiteralPath $stagedFwApple -File | ForEach-Object {",
        "            Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $FwAppleDir $_.Name) -Force",
        "        }",
        "        Write-Host \"Staged calibration blobs -> $FwAppleDir\"",
        "    }",
        "",
    ]

    sys_only = set(manifest.get("sys_only_drivers", ["HalExtAppleInterruptController", "AppleTso", "AppleCpuFreqPep"]))
    for tier in manifest["tiers"]:
        tier_name = tier["name"]
        optional = bool(tier.get("optional", False))
        lines.append(f"    Write-Host '=== Tier: {tier_name} ==='")
        if optional:
            lines.append("    if ($IncludeOptional) {")
        for drv in tier["drivers"]:
            if drv in sys_only or drv == "AppleAopMicApo":
                continue
            indent = "        " if optional else "    "
            lines.append(f"{indent}Install-DriverByName '{drv}'")
        if optional:
            lines.append("    }")
        lines.append("")

    lines.extend([
        "    Write-Host '=== Install Aurora Tools to C:\\Program Files\\Aurora ==='",
        "    $toolNames = @(",
        "        'speakerguardd-j316s.exe', 'mic-dsp-ctl.exe', 'aurora-bless.exe',",
        "        'aurora-auto-light.exe', 'avd-test.exe', 'ave-test.exe',",
        "        'mft-probe.exe', 'mft-encode-test.exe', 'mft-camera-mp4-test.exe',",
        "        'AuroraVideoEncMft.dll', 'AuroraVideoDecMft.dll', 'obs-aurora-ave.dll',",
        "        'avd-h264-dec.exe', 'avd-hevc-dec.exe', 'avd-vp9-dec.exe', 'mft-decode-test.exe',",
        "        'dispext_ctl.exe', 'dpaudio_ctl.exe',",
        "        'smc-fan-ctl.exe', 'isp-capture.exe', 'ane-test.exe',",
        "        'aop-sensors-ctl.exe', 'usb4-status.exe', 'j316s-brightness-ctl.ps1',",
        "        'NotchGuard.cs', 'NotchGuard.exe', 'fix-fonts.ps1', 'fix-notch-and-power.ps1'",
        "    )",
        "    foreach ($tn in $toolNames) {",
        "        $src = Find-StagedTool $tn",
        "        if ($src) {",
        "            Copy-Item -LiteralPath $src -Destination (Join-Path $ToolsDir $tn) -Force",
        "        }",
        "    }",
        "    Add-ToSystemPath $ToolsDir",
        "",
        "    Write-Host '=== Apply Required J316s Registry Settings ==='",
    ])
    for reg in manifest["registry_settings"]:
        path = reg["path"]
        name = reg["name"]
        rtype = reg["type"]
        val = reg["value"]
        if str(rtype).lower() == "string":
            val_expr = "'" + str(val).replace("'", "''") + "'"
        else:
            val_expr = str(val)
        lines.append(f"    # {reg['reason']}")
        lines.append(f"    if (-not (Test-Path -LiteralPath '{path}')) {{ New-Item -Path '{path}' -Force | Out-Null }}")
        if reg.get("noclobber"):
            lines.append(f"    $curReg = (Get-ItemProperty -LiteralPath '{path}' -Name '{name}' -ErrorAction SilentlyContinue).'{name}'")
            lines.append(f"    if ([string]::IsNullOrWhiteSpace([string]$curReg)) {{")
            lines.append(f"        New-ItemProperty -Path '{path}' -Name '{name}' -PropertyType {rtype} -Value {val_expr} -Force | Out-Null")
            lines.append("    }")
        else:
            lines.append(f"    New-ItemProperty -Path '{path}' -Name '{name}' -PropertyType {rtype} -Value {val_expr} -Force | Out-Null")

    lines.extend([
        "    # Also apply EnableBrightnessV1 and default AgxwFirstDrawAllowList dynamically to ACPI\\NTAS0024\\0 actual class key.",
        "    $dispDrv = (Get-ItemProperty -LiteralPath 'HKLM:\\SYSTEM\\CurrentControlSet\\Enum\\ACPI\\NTAS0024\\0' -ErrorAction SilentlyContinue).Driver",
        "    if ($dispDrv) {",
        "        $dispKey = \"HKLM:\\SYSTEM\\CurrentControlSet\\Control\\Class\\$dispDrv\"",
        "        $dispParam = \"$dispKey\\Parameters\"",
        "        if (-not (Test-Path -LiteralPath $dispParam)) { New-Item -Path $dispParam -Force | Out-Null }",
        "        New-ItemProperty -Path $dispParam -Name 'EnableBrightnessV1' -PropertyType DWord -Value 1 -Force | Out-Null",
        "        $curAllow = (Get-ItemProperty -LiteralPath $dispKey -Name 'AgxwFirstDrawAllowList' -ErrorAction SilentlyContinue).AgxwFirstDrawAllowList",
        "        if ([string]::IsNullOrWhiteSpace([string]$curAllow)) {",
        "            New-ItemProperty -Path $dispKey -Name 'AgxwFirstDrawAllowList' -PropertyType String -Value 'obs64.exe;explorer.exe' -Force | Out-Null",
        "        }",
        "    }",
        "",
        "    Write-Host '=== Optional Root PDOs ==='",
        "    if ($InstallRootPdos) {",
        "        # ROOT\\AURORA_ISP",
        "        $cam = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like 'ROOT\\CAMERA*' -or $_.InstanceId -like 'ROOT\\AURORA_ISP*' }",
        "        if (-not $cam) {",
        "            $ispCap = Find-StagedTool 'isp-capture.exe'",
        "            $ispInf = Get-ChildItem -LiteralPath $DriverRoot -Filter 'AppleIsp.inf' -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1",
        "            if ($ispCap -and $ispInf) { & $ispCap --install-root $ispInf.FullName }",
        "            else { Write-Warning 'isp-capture.exe or AppleIsp.inf not found' }",
        "        }",
        "        # ROOT\\AURORA_NVRAM",
        "        $nvram = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.HardwareID -contains 'ROOT\\AURORA_NVRAM' }",
        "        if (-not $nvram) {",
        "            $bless = Find-StagedTool 'aurora-bless.exe'",
        "            $nvInf = Get-ChildItem -LiteralPath $DriverRoot -Filter 'AppleNvram.inf' -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1",
        "            if ($bless -and $nvInf) { & $bless --install-root $nvInf.FullName }",
        "            else { Write-Warning 'aurora-bless.exe or AppleNvram.inf not found' }",
        "        }",
        "        # ROOT\\APPLEANE",
        "        $ane = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.HardwareID -contains 'ROOT\\APPLEANE' -or $_.InstanceId -like 'ROOT\\COMPUTEACCELERATOR*' }",
        "        if (-not $ane) {",
        "            $aneTool = Find-StagedTool 'ane-test.exe'",
        "            if ($aneTool) { & $aneTool --install-root; Install-DriverByName 'AppleAne' }",
        "            else { Write-Warning 'ane-test.exe not found' }",
        "        }",
        "        # ROOT\\AURA8156",
        "        $aops = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.HardwareID -contains 'ROOT\\AURA8156' }",
        "        if (-not $aops) {",
        "            $aopTool = Find-StagedTool 'aop-sensors-ctl.exe'",
        "            $aopInf = Get-ChildItem -LiteralPath $DriverRoot -Filter 'AppleAopSensors.inf' -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1",
        "            if ($aopTool -and $aopInf) { & $aopTool install-root $aopInf.FullName }",
        "        }",
        "        # ROOT\\AURA6009",
        "        $usb4 = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.HardwareID -contains 'ROOT\\AURA6009' }",
        "        if (-not $usb4) {",
        "            $u4Tool = Find-StagedTool 'usb4-status.exe'",
        "            $u4Inf = Get-ChildItem -LiteralPath $DriverRoot -Filter 'AppleUsb4.inf' -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1",
        "            if ($u4Tool -and $u4Inf) { & $u4Tool install-root $u4Inf.FullName }",
        "        }",
        "    }",
        "",
        "    Write-Host '=== SpeakerGuardJ316s Service (fail-closed) ==='",
        "    $sgExe = Join-Path $ToolsDir 'speakerguardd-j316s.exe'",
        "    $mcaParam = 'HKLM:\\SYSTEM\\CurrentControlSet\\Enum\\ACPI\\NTAS0080\\0\\Device Parameters'",
        "    if (Test-Path -LiteralPath $sgExe) {",
        "        if (-not (Get-Service -Name 'SpeakerGuardJ316s' -ErrorAction SilentlyContinue)) {",
        "            & sc.exe create SpeakerGuardJ316s binPath= \"\\\"$sgExe\\\" --service\" start= auto DisplayName= \"Aurora SpeakerGuard J316s\" | Out-Null",
        "            & sc.exe failure SpeakerGuardJ316s reset= 86400 actions= restart/2000/restart/2000/restart/5000 | Out-Null",
        "        }",
        "        Start-Service -Name 'SpeakerGuardJ316s' -ErrorAction SilentlyContinue",
        "        Start-Sleep -Seconds 1",
        "        $svcObj = Get-Service -Name 'SpeakerGuardJ316s' -ErrorAction SilentlyContinue",
        "        if ($svcObj -and $svcObj.Status -eq 'Running') {",
        "            # Only enable audible speaker rendering while SpeakerGuardJ316s lease daemon is Running.",
        "            if (-not (Test-Path -LiteralPath $mcaParam)) { New-Item -Path $mcaParam -Force | Out-Null }",
        "            New-ItemProperty -Path $mcaParam -Name 'AllowSpeakerRender' -PropertyType DWord -Value 1 -Force | Out-Null",
        "            New-ItemProperty -Path $mcaParam -Name 'SpeakerAudible' -PropertyType DWord -Value 1 -Force | Out-Null",
        "            Write-Host 'SpeakerGuardJ316s Running -> enabled protected speaker rendering.'",
        "        } else {",
        "            Write-Warning 'SpeakerGuardJ316s NOT running; keeping AllowSpeakerRender/SpeakerAudible untouched (fail-closed).'",
        "        }",
        "    } else {",
        "        Write-Warning 'speakerguardd-j316s.exe not found; speakers remain fail-closed.'",
        "    }",
        "",
        "    Write-Host '=== Non-PnP Kernel Services (AppleAvd / AppleAve) ==='",
        "    $kSvcNames = @(" + ", ".join(f"'{s}'" for s in manifest.get("non_pnp_kernel_services", [])) + ")",
        "    foreach ($ks in $kSvcNames) {",
        "        $sysFile = Get-ChildItem -LiteralPath $DriverRoot -Filter \"$ks.sys\" -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1",
        "        if ($sysFile) {",
        "            $dstSys = Join-Path 'C:\\Windows\\System32\\drivers' \"$ks.sys\"",
        "            Copy-Item -LiteralPath $sysFile.FullName -Destination $dstSys -Force",
        "            if (-not (Get-Service -Name $ks -ErrorAction SilentlyContinue)) {",
        "                & sc.exe create $ks type= kernel start= auto binPath= \"System32\\drivers\\$ks.sys\" | Out-Null",
        "            } else {",
        "                & sc.exe config $ks type= kernel start= auto binPath= \"System32\\drivers\\$ks.sys\" | Out-Null",
        "            }",
        "            & sc.exe start $ks | Out-Null",
        "        }",
        "    }",
        "",
        "    Write-Host '=== Register Media Foundation MFT DLLs ==='",
        "    $mftPaths = @(" + ", ".join(f"'{m['path']}'" for m in manifest.get("mft_dlls", [])) + ")",
        "    foreach ($mp in $mftPaths) {",
        "        if (Test-Path -LiteralPath $mp) {",
        "            & regsvr32.exe /s \"$mp\" | Out-Null",
        "        }",
        "    }",
        "",
        "    Write-Host '=== AuroraAutoLight Service ==='",
        "    $alExe = Join-Path $ToolsDir 'aurora-auto-light.exe'",
        "    if (Test-Path -LiteralPath $alExe) {",
        "        if (-not (Get-Service -Name 'AuroraAutoLight' -ErrorAction SilentlyContinue)) {",
        "            & sc.exe create AuroraAutoLight binPath= \"\\\"$alExe\\\" --service\" start= auto DisplayName= \"Aurora Auto Light\" | Out-Null",
        "        }",
        "        Start-Service -Name 'AuroraAutoLight' -ErrorAction SilentlyContinue",
        "    }",
        "",
        "    Write-Host '=== Configure Mic APO Mode (balanced) ==='",
        "    $micCtl = Join-Path $ToolsDir 'mic-dsp-ctl.exe'",
        "    if (Test-Path -LiteralPath $micCtl) {",
        "        try { Start-Service -Name 'Audiosrv' -ErrorAction SilentlyContinue; & $micCtl set-mode balanced | Out-Null }",
        "        catch { Write-Warning \"mic-dsp-ctl failed (non-fatal): $_\" }",
        "    }",
        "",
        "    if ($Phase -eq 'SetupComplete') {",
        "        Write-Host '=== Register One-Shot FirstLogon Desktop Finishing Task ==='",
        "        $selfPath = $PSCommandPath",
        "        if ($selfPath -and (Test-Path -LiteralPath $selfPath)) {",
        "            $taskName = 'AuroraFirstLogonFinish'",
        "            $act = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument \"-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File `\"$selfPath`\" -Phase FirstLogon -StageRoot `\"$StageRoot`\" -DriverRoot `\"$DriverRoot`\"\"",
        "            $trg = New-ScheduledTaskTrigger -AtLogOn",
        "            $prc = New-ScheduledTaskPrincipal -GroupId 'BUILTIN\\Administrators' -RunLevel Highest",
        "            $set = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries",
        "            Register-ScheduledTask -TaskName $taskName -Action $act -Trigger $trg -Principal $prc -Settings $set -Force | Out-Null",
        "        }",
        "    }",
        "}",
        "",
        "if ($Phase -eq 'All' -or $Phase -eq 'FirstLogon') {",
        "    Write-Host '=== FirstLogon: NotchGuard ==='",
        "    $ngCs = Join-Path $ToolsDir 'NotchGuard.cs'",
        "    $ngExe = Join-Path $ToolsDir 'NotchGuard.exe'",
        "    if (-not (Test-Path -LiteralPath $ngExe) -and (Test-Path -LiteralPath $ngCs)) {",
        "        $csc = Get-ChildItem -Path 'C:\\Windows\\Microsoft.NET\\Framework*\\v4*\\csc.exe' -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty FullName",
        "        if ($csc) {",
        "            & $csc /nologo /target:winexe /optimize+ \"/out:$ngExe\" /r:System.Windows.Forms.dll /r:System.Drawing.dll $ngCs",
        "        }",
        "    }",
        "    if (Test-Path -LiteralPath $ngExe) {",
        "        $ngDst = Join-Path $AuroraDir 'NotchGuard.exe'",
        "        Copy-Item -LiteralPath $ngExe -Destination $ngDst -Force",
        "        $ngAct = New-ScheduledTaskAction -Execute $ngDst",
        "        $ngTrg = New-ScheduledTaskTrigger -AtLogOn",
        "        $ngSet = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries",
        "        Register-ScheduledTask -TaskName 'AuroraNotchGuard' -Action $ngAct -Trigger $ngTrg -Settings $ngSet -Force | Out-Null",
        "        Start-ScheduledTask -TaskName 'AuroraNotchGuard' -ErrorAction SilentlyContinue",
        "    }",
        "",
        "    Write-Host '=== FirstLogon: fix-fonts.ps1 ==='",
        "    $ff = Join-Path $ToolsDir 'fix-fonts.ps1'",
        "    if (Test-Path -LiteralPath $ff) {",
        "        try { & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $ff } catch { Write-Warning \"fix-fonts.ps1 warning: $_\" }",
        "    }",
        "",
        "    Write-Host '=== FirstLogon: Desktop Switch-to-macOS Shortcut ==='",
        "    $bless = Join-Path $ToolsDir 'aurora-bless.exe'",
        "    if (Test-Path -LiteralPath $bless) {",
        "        $cmdPath = 'C:\\Users\\Public\\Desktop\\切换回 macOS.cmd'",
        "        $cmdBody = \"@echo off`r`nnet session >nul 2>&1 || (powershell -NoProfile -Command `\"Start-Process -Verb RunAs -FilePath '%~f0'`\" & exit /b)`r`n`\"$bless`\" reboot-macos`r`npause`r`n\"",
        "        [System.IO.File]::WriteAllText($cmdPath, $cmdBody, [System.Text.Encoding]::Default)",
        "    }",
        "",
        "    Write-Host '=== Post-Install Health Check & Summary ==='",
        "    $bad = @(Get-PnpDevice -PresentOnly | Where-Object { $_.Status -ne 'OK' })",
        "    if ($bad.Count -gt 0) {",
        "        $bad | Format-Table Status, InstanceId, FriendlyName -AutoSize",
        "    } else {",
        "        Write-Host 'OK: All present PnP devices report Status=OK.'",
        "    }",
        "    $drvList = @()",
        "    Get-PnpDevice -PresentOnly | ForEach-Object {",
        "        $svc = (Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName 'DEVPKEY_Device_Service' -ErrorAction SilentlyContinue).Data",
        "        $ver = (Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName 'DEVPKEY_Device_DriverVersion' -ErrorAction SilentlyContinue).Data",
        "        if ($svc -like 'Apple*') { $drvList += [PSCustomObject]@{ Service=$svc; Version=$ver; Status=$_.Status; InstanceId=$_.InstanceId } }",
        "    }",
        "    $drvList | Sort-Object Service | Format-Table -AutoSize",
        "    $summary = @{",
        "        timestamp = (Get-Date -Format 'o')",
        "        non_ok_count = $bad.Count",
        "        apple_drivers = $drvList",
        "        mesa_state_exists = (Test-Path -LiteralPath 'C:\\Windows\\ServiceState\\AppleMesaBio')",
        "        nvram_backup_exists = (Test-Path -LiteralPath 'C:\\ProgramData\\Aurora\\AppleNvram')",
        "        wireless_manifest_exists = (Test-Path -LiteralPath 'C:\\NTASI\\wireless\\manifest.json')",
        "    }",
        "    $summary | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath 'C:\\Aurora\\firstboot-summary.json' -Encoding UTF8",
    ])

    cal_files = manifest.get("optional_calibration_files", [])
    if cal_files:
        lines.append("    Write-Host '=== Optional macOS Calibration Files ==='")
        for cf in cal_files:
            lines.append(f"    if (Test-Path -LiteralPath '{cf}') {{ Write-Host 'PRESENT: {cf}' }} else {{ Write-Host 'INFO (optional, missing): {cf}' }}")

    lines.extend([
        "    if ($Phase -eq 'FirstLogon') {",
        "        Unregister-ScheduledTask -TaskName 'AuroraFirstLogonFinish' -Confirm:$false -ErrorAction SilentlyContinue",
        "    }",
        "}",
        "",
    ])
    return "\n".join(lines)


def _parse_version_tuple(ver: str) -> Tuple[int, ...]:
    parts: List[int] = []
    for tok in ver.strip().split("."):
        if not tok.isdigit():
            return ()
        parts.append(int(tok))
    return tuple(parts)


def audit_windows_snapshot(snapshot: Dict[str, Any], manifest: Dict[str, Any]) -> Dict[str, Any]:
    errors: List[str] = []
    warnings: List[str] = []
    notes: List[str] = []

    if not snapshot.get("testsigning", False):
        errors.append("testsigning is not enabled on Windows")

    non_ok = snapshot.get("non_ok_devices", [])
    if non_ok:
        names = ", ".join(f"{d.get('instance_id', '?')}:{d.get('status', '?')}" for d in non_ok)
        errors.append(f"Non-OK present PnP devices: {names}")

    installed_raw = snapshot.get("drivers", {})
    installed: Dict[str, str] = {k.lower(): str(v) for k, v in installed_raw.items()}
    for drv, expected in manifest.get("expected_versions", {}).items():
        actual = installed.get(drv.lower())
        if not actual:
            errors.append(f"Expected driver not found on target: {drv} (want >= {expected})")
            continue
        act_t = _parse_version_tuple(actual)
        exp_t = _parse_version_tuple(expected)
        if not act_t or not exp_t:
            errors.append(f"Unparseable version for {drv}: actual={actual!r}, expected={expected!r}")
        elif act_t < exp_t:
            errors.append(f"Driver {drv} version {actual} < expected {expected}")
        elif act_t > exp_t:
            notes.append(f"Driver {drv} version {actual} > expected {expected}")

    reg_actual = snapshot.get("registry", {})
    reg_actual_ci = {k.lower(): v for k, v in reg_actual.items()}
    for reg in manifest.get("registry_settings", []):
        key = f"{reg['path']}\\{reg['name']}"
        if key.lower() not in reg_actual_ci or reg_actual_ci[key.lower()] is None:
            if reg.get("optional"):
                notes.append(f"Optional registry value absent (driver default {reg['value']}): {key}")
            else:
                warnings.append(f"Registry value missing (optional/defaulted?): {key} (expected {reg['value']})")
            continue
        got = reg_actual_ci[key.lower()]
        if str(reg.get("type", "DWord")).lower() == "string":
            if reg.get("match") == "superset_semicolon":
                got_set = {x.strip().lower() for x in str(got).split(";") if x.strip()}
                want_set = {x.strip().lower() for x in str(reg["value"]).split(";") if x.strip()}
                forbid_set = {x.strip().lower() for x in reg.get("forbid", []) if x.strip()}
                forbidden_hit = sorted(got_set & forbid_set)
                missing = sorted(want_set - got_set)
                if forbidden_hit:
                    errors.append(f"Registry forbidden entry {key}: {forbidden_hit} in {got!r}")
                elif missing:
                    errors.append(f"Registry missing required entries {key}: {missing} in {got!r}")
            elif str(got).strip().lower() != str(reg["value"]).strip().lower():
                errors.append(f"Registry mismatch {key}: got {got!r}, expected {reg['value']!r}")
        elif int(got) != int(reg["value"]):
            errors.append(f"Registry mismatch {key}: got {got}, expected {reg['value']}")

    cal_map = snapshot.get("calibration_files", {})
    cal_map_ci = {k.lower(): bool(v) for k, v in cal_map.items()}
    for cf in manifest.get("optional_calibration_files", []):
        if not cal_map_ci.get(cf.lower(), False):
            notes.append(f"Optional calibration file absent: {cf}")

    ksvcs_raw = snapshot.get("kernel_services", {})
    ksvcs_ci = {k.lower(): v for k, v in ksvcs_raw.items()}
    for svc in manifest.get("non_pnp_kernel_services", []):
        info = ksvcs_ci.get(svc.lower())
        if not info or not info.get("exists"):
            errors.append(f"Expected non-PnP kernel service not found on target: {svc}")
        elif str(info.get("status", "")).lower() != "running":
            errors.append(f"Non-PnP kernel service {svc} status={info.get('status')!r} (want Running)")

    mfts_raw = snapshot.get("mft_dlls", {})
    mfts_ci = {k.lower(): v for k, v in mfts_raw.items()}
    for mft in manifest.get("mft_dlls", []):
        name = mft["name"]
        info = mfts_ci.get(name.lower())
        if not info:
            errors.append(f"Expected MFT DLL status missing from snapshot: {name}")
        elif not info.get("exists"):
            errors.append(f"Expected MFT DLL not found on target: {mft['path']}")
        elif not info.get("registered"):
            errors.append(f"Expected MFT DLL CLSIDs not registered: {name}")

    if snapshot.get("mesa_state_exists") is False:
        warnings.append("C:\\Windows\\ServiceState\\AppleMesaBio is absent")

    return {"ok": len(errors) == 0, "errors": errors, "warnings": warnings, "notes": notes}


def fetch_windows_snapshot_ssh(target: str, manifest: Dict[str, Any]) -> Dict[str, Any]:
    reg_pairs = []
    for reg in manifest.get("registry_settings", []):
        p = reg["path"].replace("'", "''")
        n = reg["name"].replace("'", "''")
        reg_pairs.append(f"@{{ key='{p}\\{n}'; path='{p}'; name='{n}' }}")
    cal_items = [f"'{cf.replace(chr(39), chr(39)*2)}'" for cf in manifest.get("optional_calibration_files", [])]
    ksvc_items = [f"'{s.replace(chr(39), chr(39)*2)}'" for s in manifest.get("non_pnp_kernel_services", [])]
    mft_specs = []
    for m in manifest.get("mft_dlls", []):
        mn = m["name"].replace("'", "''")
        mp = m["path"].replace("'", "''")
        clsid_list = ", ".join(f"'{c.replace(chr(39), chr(39)*2)}'" for c in m.get("clsids", []))
        mft_specs.append(f"@{{ name='{mn}'; path='{mp}'; clsids=@({clsid_list}) }}")

    ps = (
        "$ProgressPreference='SilentlyContinue'; "
        "$ErrorActionPreference='SilentlyContinue'; "
        "$bcd = (& bcdedit /enum '{current}' 2>&1 | Out-String); "
        "$ts = ($bcd -match 'testsigning\\s+Yes'); "
        "$bad = @(Get-PnpDevice -PresentOnly | Where-Object { $_.Status -ne 'OK' } | ForEach-Object { @{ instance_id=$_.InstanceId; status=[string]$_.Status } }); "
        "$drvs = @{}; "
        "$vmap = @{}; "
        "Get-CimInstance Win32_PnPSignedDriver -Property DeviceID,DriverVersion -ErrorAction SilentlyContinue | ForEach-Object { "
        "  if ($_.DeviceID -and $_.DriverVersion) { $vmap[$_.DeviceID.ToUpperInvariant()] = [string]$_.DriverVersion } "
        "}; "
        "Get-CimInstance Win32_PnPEntity -Property DeviceID,Service,HardwareID -ErrorAction SilentlyContinue | ForEach-Object { "
        "  if ($_.DeviceID) { "
        "    $k = $_.DeviceID.ToUpperInvariant(); "
        "    if ($_.Service -and $vmap.ContainsKey($k)) { "
        "      $svc = [string]$_.Service; "
        "      if (-not $drvs.ContainsKey($svc)) { $drvs[$svc] = $vmap[$k] } "
        "    }; "
        "    if ($_.HardwareID -and $vmap.ContainsKey($k) -and -not $drvs.ContainsKey('AppleDisplayExtIdd')) { "
        "      foreach ($hid in $_.HardwareID) { "
        "        if ([string]$hid -ieq 'ROOT\\AppleDisplayExtIdd') { $drvs['AppleDisplayExtIdd'] = $vmap[$k]; break } "
        "      } "
        "    } "
        "  } "
        "}; "
        "$regs = @{}; "
        f"$regSpecs = @({', '.join(reg_pairs)}); "
        "foreach ($r in $regSpecs) { "
        "  $it = Get-ItemProperty -LiteralPath $r.path -Name $r.name; "
        "  if ($null -ne $it) { $regs[$r.key] = $it.($r.name) } "
        "}; "
        "$cals = @{}; "
        f"foreach ($cf in @({', '.join(cal_items)})) {{ $cals[$cf] = [bool](Test-Path -LiteralPath $cf) }}; "
        "$ksvcs = @{}; "
        f"foreach ($ks in @({', '.join(ksvc_items)})) {{ "
        "  $s = Get-Service -Name $ks -ErrorAction SilentlyContinue; "
        "  if ($null -ne $s) { $ksvcs[$ks] = @{ exists=$true; status=[string]$s.Status; start_type=[string]$s.StartType } } "
        "  else { $ksvcs[$ks] = @{ exists=$false; status=''; start_type='' } } "
        "}; "
        "$mfts = @{}; "
        f"$mftSpecs = @({', '.join(mft_specs)}); "
        "foreach ($m in $mftSpecs) { "
        "  $ex = [bool](Test-Path -LiteralPath $m.path); "
        "  $regOk = ($m.clsids.Count -gt 0); "
        "  foreach ($c in $m.clsids) { "
        "    if (-not (Test-Path -LiteralPath (\"HKLM:\\SOFTWARE\\Classes\\CLSID\\\" + $c))) { $regOk = $false } "
        "  }; "
        "  $mfts[$m.name] = @{ exists=$ex; registered=[bool]$regOk } "
        "}; "
        "$out = @{ testsigning=[bool]$ts; non_ok_devices=$bad; drivers=$drvs; registry=$regs; calibration_files=$cals; kernel_services=$ksvcs; mft_dlls=$mfts; mesa_state_exists=[bool](Test-Path -LiteralPath 'C:\\Windows\\ServiceState\\AppleMesaBio') }; "
        "$out | ConvertTo-Json -Depth 5 -Compress"
    )
    raw = subprocess.check_output(
        ["ssh", "-o", "ConnectTimeout=5", target, "powershell -NoProfile -NonInteractive -Command -"],
        input=ps + "\n",
        text=True,
    )
    return json.loads(raw.strip())


def _print_json(data: Any) -> None:
    print(json.dumps(data, indent=2, ensure_ascii=False))


def _cmd_preflight(args: argparse.Namespace) -> int:
    manifest = load_manifest(args.manifest)
    host = detect_host()
    try:
        disk = json.loads(args.disk_json.read_text(encoding="utf-8")) if args.disk_json else probe_internal_disk()
    except Exception as exc:
        if args.json:
            _print_json({"ok": False, "error": str(exc), "host": host})
        else:
            print(f"ERROR probing disk: {exc}", file=sys.stderr)
        return 1
    model_ok = host["model"] == manifest["target"]["model"] or args.force_model
    if args.json:
        _print_json({"ok": model_ok, "host": host, "target": manifest["target"], "disk": disk})
        return 0
    print(f"Model: {host['model']}  macOS: {host['macos_version']}  Arch: {host['arch']}")
    if not model_ok:
        print(f"WARNING: expected {manifest['target']['model']}, found {host['model']}")
    print(f"Internal disk: {disk['phys_disk']} ({disk['total_bytes'] / GIB:.2f} GiB)")
    print(f"Main APFS:     {disk['main_apfs_id']} ({disk['main_apfs_bytes'] / GIB:.2f} GiB)")
    print(f"APFS hard min: {disk.get('min_bytes', 0) / GIB:.2f} GiB")
    print(f"APFS rec min:  {disk.get('rec_min_bytes', 0) / GIB:.2f} GiB")
    return 0


def _cmd_plan(args: argparse.Namespace) -> int:
    manifest = load_manifest(args.manifest)
    host = {"model": args.model} if args.model else detect_host()
    disk = json.loads(args.disk_json.read_text(encoding="utf-8")) if args.disk_json else probe_internal_disk()
    plan, errors = compute_partition_plan(
        disk,
        manifest,
        host["model"],
        windows_total_mb=args.windows_total_mb,
        esp_mib=args.esp_mib,
        src_mib=args.src_mib,
        force_model=args.force_model,
        standalone_winpe=args.standalone_winpe,
        boot_wim_bytes=args.boot_wim_bytes,
    )
    if errors:
        if args.json:
            _print_json({"ok": False, "errors": errors, "plan": None})
        else:
            for e in errors:
                print(f"ERROR: {e}", file=sys.stderr)
        return 2
    assert plan is not None
    if args.json:
        _print_json({"ok": True, "errors": [], "plan": plan})
    else:
        print(json.dumps(plan, indent=2))
    return 0


def _cmd_extract_firmware(args: argparse.Namespace) -> int:
    try:
        summary = firmware_extract.extract_all_firmware(
            args.out,
            firmware_root=args.firmware_root,
            camerad_path=args.camerad,
            factory_dir=args.factory_dir,
        )
    except Exception as exc:
        if args.json:
            _print_json({"ok": False, "error": str(exc)})
        else:
            print(f"ERROR extracting firmware: {exc}", file=sys.stderr)
        return 2
    if args.json:
        _print_json({"ok": True, **summary})
    else:
        wl = summary["wireless"]
        isp = summary["isp_calibration"]
        als = summary["als_calibration"]
        print(f"OK: 提取完成 -> {args.out}")
        print(f"  Wi-Fi/BT ({wl['board']}): {wl['file_count']} 个文件, manifest={wl['manifest']}")
        print(f"  ISP 标定: {isp['name']} ({isp['size']} B, sha256={isp['sha256'][:16]}...)")
        print(f"  ALS 标定: {als['name']} ({als['size']} B, sha256={als['sha256'][:16]}...)")
        print(f"  汇总清单: {summary['extract_manifest']}")
    return 0


def _cmd_verify(args: argparse.Namespace) -> int:
    manifest = load_manifest(args.manifest)
    if args.bundle_dir:
        result = verify_offline_bundle(args.bundle_dir, manifest)
    elif args.drivers_dir:
        result = verify_driver_bundle(args.drivers_dir, manifest, aura_dir=args.aura_dir, iso_path=args.iso)
    else:
        print("ERROR: pass either --bundle-dir or --drivers-dir", file=sys.stderr)
        return 2
    if args.json:
        _print_json(result)
        return 0 if result["ok"] else 2
    for row in result.get("drivers", []):
        mark = "OK" if row["ok"] else ("OPT-MISS" if row["optional"] else "MISSING")
        print(f"  [{mark:8s}] {row['tier']:14s} {row['driver']} (inf={int(row['inf'])} bin={int(row['binary'])} cat={int(row['cat'])})")
    for w in result["warnings"]:
        print(f"WARNING: {w}")
    for e in result["errors"]:
        print(f"ERROR: {e}", file=sys.stderr)
    return 0 if result["ok"] else 2


def _cmd_postboot(args: argparse.Namespace) -> int:
    manifest = load_manifest(args.manifest)
    content = render_postboot_ps1(manifest)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(content, encoding="utf-8")
    print(f"Wrote post-boot script: {args.out}")
    return 0


def _cmd_stage_recovery(args: argparse.Namespace) -> int:
    try:
        plan = recovery_stage.stage_recovery_bundle(
            args.stub_volume,
            args.recovery_app,
            args.stage1_macho,
            args.esp_uuid,
            apply=args.apply,
            set_boot=args.set_boot,
        )
    except Exception as exc:
        if args.json:
            _print_json({"ok": False, "error": str(exc)})
        else:
            print(f"ERROR staging recovery app: {exc}", file=sys.stderr)
        return 2
    if args.json:
        _print_json({"ok": True, **plan})
    else:
        mode = "APPLIED" if args.apply else "DRY-RUN"
        print(f"[{mode}] 1TR 原生引导写入计划：")
        print(f"  App 目标:    {plan['app_dest']}")
        print(f"  配置文件:    {plan['config_dest']}")
        print(f"  Stage 1:     {plan['stage1_dest']} (sha256={plan['stage1_sha256'][:16]}...)")
        print(f"  自动拉起:    {plan['marker_dest']}")
    return 0


def _cmd_audit_windows(args: argparse.Namespace) -> int:
    manifest = load_manifest(args.manifest)
    if args.snapshot_json:
        snapshot = json.loads(args.snapshot_json.read_text(encoding="utf-8"))
    elif args.ssh:
        try:
            snapshot = fetch_windows_snapshot_ssh(args.ssh, manifest)
        except Exception as exc:
            print(f"ERROR collecting snapshot from {args.ssh}: {exc}", file=sys.stderr)
            return 1
    else:
        print("ERROR: pass either --ssh <user@host> or --snapshot-json <path>", file=sys.stderr)
        return 2
    res = audit_windows_snapshot(snapshot, manifest)
    for n in res["notes"]:
        print(f"INFO: {n}")
    for w in res["warnings"]:
        print(f"WARNING: {w}")
    for e in res["errors"]:
        print(f"ERROR: {e}", file=sys.stderr)
    if res["ok"]:
        print(
            f"PASS: windows audit passed ({len(manifest.get('expected_versions', {}))} expected drivers, "
            f"{len(manifest.get('non_pnp_kernel_services', []))} kernel services, "
            f"{len(manifest.get('mft_dlls', []))} MFTs checked)"
        )
        return 0
    return 2


def _cmd_apply(args: argparse.Namespace) -> int:
    if not args.yes_i_understand:
        print("REFUSING: --apply modifies disk partitions; pass --yes-i-understand to proceed.", file=sys.stderr)
        return 2
    manifest = load_manifest(args.manifest)
    host = detect_host()
    disk = probe_internal_disk()
    _, plan_errors = compute_partition_plan(
        disk,
        manifest,
        host["model"],
        windows_total_mb=args.windows_total_mb,
        force_model=args.force_model,
        standalone_winpe=bool(args.bundle_dir or args.winpe_dir),
    )
    if args.bundle_dir:
        bundle = verify_offline_bundle(args.bundle_dir, manifest)
    else:
        if not args.drivers_dir or not args.aura_dir:
            print("ERROR: pass --bundle-dir OR both --drivers-dir and --aura-dir", file=sys.stderr)
            return 2
        bundle = verify_driver_bundle(args.drivers_dir, manifest, aura_dir=args.aura_dir, iso_path=args.iso)
    all_errors = plan_errors + bundle["errors"]
    if all_errors:
        for e in all_errors:
            print(f"ERROR: {e}", file=sys.stderr)
        return 2
    if not DEFAULT_PREPARE_SCRIPT.is_file():
        print(f"ERROR: missing prepare script: {DEFAULT_PREPARE_SCRIPT}", file=sys.stderr)
        return 2

    cmd: List[str] = [str(DEFAULT_PREPARE_SCRIPT), "--apply", "--iso", str(args.iso)]
    if args.bundle_dir:
        cmd.extend(["--bundle-dir", str(args.bundle_dir)])
    else:
        cmd.extend(["--drivers-dir", str(args.drivers_dir), "--aura-dir", str(args.aura_dir)])
        if args.enroll_script:
            cmd.extend(["--enroll-script", str(args.enroll_script)])
        elif DEFAULT_ENROLL_SCRIPT.is_file():
            cmd.extend(["--enroll-script", str(DEFAULT_ENROLL_SCRIPT)])
    if args.windows_total_mb:
        cmd.extend(["--windows-total-mb", str(args.windows_total_mb)])
    if args.winpe_dir:
        cmd.extend(["--winpe-dir", str(args.winpe_dir)])
    if args.recovery_app:
        cmd.extend(["--recovery-app", str(args.recovery_app)])
    if args.stub_volume:
        cmd.extend(["--stub-volume", str(args.stub_volume)])
    if args.force_model:
        cmd.append("--force-model")
    print("Delegating to:", " ".join(cmd))
    rc = subprocess.call(cmd)
    if rc == 0:
        print("下一步：关机后长按电源键进入 1TR Recovery 选项，按引导界面输一次密码即可自动完成。")
    return rc


def _cmd_uninstall(args: argparse.Namespace) -> int:
    try:
        inv = json.loads(args.disk_json.read_text(encoding="utf-8")) if args.disk_json else uninstall.probe_uninstall_inventory()
    except Exception as exc:
        if args.json:
            _print_json({"ok": False, "error": str(exc)})
        else:
            print(f"ERROR probing disk for uninstall: {exc}", file=sys.stderr)
        return 1

    plan, errors = uninstall.build_uninstall_plan(inv)
    if errors:
        if args.json:
            _print_json({"ok": False, "errors": errors, "plan": None})
        else:
            for e in errors:
                print(f"REFUSED: {e}", file=sys.stderr)
        return 2
    assert plan is not None

    if args.json and not args.apply:
        _print_json({"ok": True, "dry_run": True, "plan": plan})
        return 0

    print(uninstall.format_plan_zh(plan))
    print("")
    rc, logs = uninstall.execute_uninstall_plan(
        plan,
        apply=args.apply,
        yes_i_understand=args.yes_i_understand,
        confirm_phrase=args.confirm_phrase,
    )
    if args.json:
        _print_json({"ok": rc == 0, "rc": rc, "logs": logs, "plan": plan})
    else:
        for line in logs:
            print(line)
    return rc


def _cmd_wizard(args: argparse.Namespace) -> int:
    manifest = load_manifest(args.manifest)
    while True:
        print("")
        print("==================================================")
        print("  Aurora J316s Windows 11 ARM64 傻瓜安装向导")
        print("==================================================")
        print("  1) 本机体检（机型 / macOS / APFS 缩容安全边界）")
        print("  2) 一键提取本机固件与标定（Wi-Fi/BT/摄像头/ALS）")
        print("  3) 预览分区规划（Dry-Run，不修改磁盘）")
        print("  4) 校验离线安装包（SHA-256 与私钥泄漏检查）")
        print("  5) 一键准备安装并写入 1TR 原生引导（需 root）")
        print("  6) 审核已安装的 Windows 11 驱动状态（SSH）")
        print("  7) 一键无损卸载并回收空间回 macOS（默认 dry-run）")
        print("  0) 退出")
        choice = input("请选择 [0-7]: ").strip()
        if choice == "0":
            return 0
        if choice == "1":
            ns = argparse.Namespace(manifest=args.manifest, disk_json=None, force_model=False, json=False)
            _cmd_preflight(ns)
        elif choice == "2":
            out_s = input("输出目录 [./j316s-fw]: ").strip() or "./j316s-fw"
            ns = argparse.Namespace(
                out=Path(out_s),
                firmware_root=firmware_extract.DEFAULT_FIRMWARE_ROOT,
                camerad=None,
                factory_dir=firmware_extract.FACTORY_DIR,
                json=False,
            )
            _cmd_extract_firmware(ns)
        elif choice == "3":
            gb_s = input("Windows 预留总容量 GiB [默认 49 ≈ 49592 MiB]: ").strip()
            total_mb = int(float(gb_s) * 1024) if gb_s else None
            ns = argparse.Namespace(
                manifest=args.manifest,
                disk_json=None,
                model=None,
                windows_total_mb=total_mb,
                esp_mib=None,
                src_mib=None,
                force_model=False,
                standalone_winpe=True,
                boot_wim_bytes=0,
                json=False,
            )
            _cmd_plan(ns)
        elif choice == "4":
            b_s = input("离线 Bundle 目录路径: ").strip()
            if b_s:
                ns = argparse.Namespace(
                    manifest=args.manifest,
                    bundle_dir=Path(b_s),
                    drivers_dir=None,
                    aura_dir=None,
                    iso=None,
                    json=False,
                )
                _cmd_verify(ns)
        elif choice == "5":
            b_s = input("离线 Bundle 目录路径: ").strip()
            iso_s = input("Windows 11 ARM64 ISO 或 install.wim 路径: ").strip()
            stub_s = input("可选：已创建的 stub 卷挂载点（留空跳过）: ").strip()
            if not b_s or not iso_s:
                print("已取消：路径不能为空。")
                continue
            confirm = input("确认要修改本机分区并写入 Windows 安装环境？输入 YES 继续: ").strip()
            if confirm != "YES":
                print("已取消。")
                continue
            ns = argparse.Namespace(
                manifest=args.manifest,
                bundle_dir=Path(b_s),
                drivers_dir=None,
                aura_dir=None,
                enroll_script=None,
                iso=Path(iso_s),
                windows_total_mb=None,
                winpe_dir=None,
                recovery_app=None,
                stub_volume=Path(stub_s) if stub_s else None,
                force_model=False,
                yes_i_understand=True,
            )
            _cmd_apply(ns)
        elif choice == "6":
            host_s = input("SSH 目标 [例如 mbp-win]: ").strip()
            if host_s:
                ns = argparse.Namespace(manifest=args.manifest, ssh=host_s, snapshot_json=None)
                _cmd_audit_windows(ns)
        elif choice == "7":
            ns = argparse.Namespace(
                disk_json=None,
                apply=False,
                yes_i_understand=False,
                confirm_phrase="",
                json=False,
            )
            rc = _cmd_uninstall(ns)
            if rc == 0:
                phrase = input(f"如需真实执行卸载，请输入确认短语「{uninstall.CONFIRM_PHRASE}」（留空仅保留预览）: ").strip()
                if phrase == uninstall.CONFIRM_PHRASE:
                    ns.apply = True
                    ns.yes_i_understand = True
                    ns.confirm_phrase = phrase
                    _cmd_uninstall(ns)
        else:
            print("无效选项，请输入 0-7。")


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description="J316s Windows 11 ARM64 guided installer")
    p.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    sub = p.add_subparsers(dest="command", required=True)

    sp = sub.add_parser("preflight")
    sp.add_argument("--disk-json", type=Path)
    sp.add_argument("--force-model", action="store_true")
    sp.add_argument("--json", action="store_true")
    sp.set_defaults(func=_cmd_preflight)

    sp = sub.add_parser("plan")
    sp.add_argument("--disk-json", type=Path)
    sp.add_argument("--model")
    sp.add_argument("--windows-total-mb", type=int)
    sp.add_argument("--esp-mib", type=int)
    sp.add_argument("--src-mib", type=int)
    sp.add_argument("--standalone-winpe", action="store_true")
    sp.add_argument("--boot-wim-bytes", type=int, default=0)
    sp.add_argument("--force-model", action="store_true")
    sp.add_argument("--json", action="store_true")
    sp.set_defaults(func=_cmd_plan)

    sp = sub.add_parser("extract-firmware")
    sp.add_argument("--out", type=Path, required=True)
    sp.add_argument("--firmware-root", type=Path, default=firmware_extract.DEFAULT_FIRMWARE_ROOT)
    sp.add_argument("--camerad", type=Path)
    sp.add_argument("--factory-dir", type=Path, default=firmware_extract.FACTORY_DIR)
    sp.add_argument("--json", action="store_true")
    sp.set_defaults(func=_cmd_extract_firmware)

    sp = sub.add_parser("verify-bundle")
    sp.add_argument("--bundle-dir", type=Path)
    sp.add_argument("--drivers-dir", type=Path)
    sp.add_argument("--aura-dir", type=Path)
    sp.add_argument("--iso", type=Path)
    sp.add_argument("--json", action="store_true")
    sp.set_defaults(func=_cmd_verify)

    sp = sub.add_parser("generate-postboot")
    sp.add_argument("--out", type=Path, required=True)
    sp.set_defaults(func=_cmd_postboot)

    sp = sub.add_parser("stage-recovery")
    sp.add_argument("--stub-volume", type=Path, required=True)
    sp.add_argument("--recovery-app", type=Path, required=True)
    sp.add_argument("--stage1-macho", type=Path, required=True)
    sp.add_argument("--esp-uuid", required=True)
    sp.add_argument("--apply", action="store_true")
    sp.add_argument("--dry-run", action="store_true")
    sp.add_argument("--set-boot", action="store_true")
    sp.add_argument("--json", action="store_true")
    sp.set_defaults(func=_cmd_stage_recovery)

    sp = sub.add_parser("audit-windows")
    sp.add_argument("--ssh")
    sp.add_argument("--snapshot-json", type=Path)
    sp.set_defaults(func=_cmd_audit_windows)

    sp = sub.add_parser("apply")
    sp.add_argument("--bundle-dir", type=Path)
    sp.add_argument("--drivers-dir", type=Path)
    sp.add_argument("--aura-dir", type=Path)
    sp.add_argument("--enroll-script", type=Path)
    sp.add_argument("--iso", type=Path, required=True)
    sp.add_argument("--windows-total-mb", type=int)
    sp.add_argument("--winpe-dir", type=Path)
    sp.add_argument("--recovery-app", type=Path)
    sp.add_argument("--stub-volume", type=Path)
    sp.add_argument("--force-model", action="store_true")
    sp.add_argument("--yes-i-understand", action="store_true")
    sp.set_defaults(func=_cmd_apply)

    sp = sub.add_parser("uninstall")
    sp.add_argument("--disk-json", type=Path)
    sp.add_argument("--dry-run", action="store_true")
    sp.add_argument("--apply", action="store_true")
    sp.add_argument("--yes-i-understand", action="store_true")
    sp.add_argument("--confirm-phrase", default="")
    sp.add_argument("--json", action="store_true")
    sp.set_defaults(func=_cmd_uninstall)

    sp = sub.add_parser("wizard")
    sp.set_defaults(func=_cmd_wizard)

    return p


def main(argv: Optional[List[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    return int(args.func(args))


if __name__ == "__main__":
    raise SystemExit(main())
