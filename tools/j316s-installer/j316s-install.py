#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Guided macOS-side one-click installer CLI foundation for J316s Windows 11 ARM64.

Stdlib-only. Subcommands:
  preflight          Inspect host model, macOS version, and APFS resize limits.
  plan               Compute and validate WINESP / WINDOWS / WINSRC partition layout.
  verify-bundle      Check driver INF/SYS/CAT presence and reject leaked .pfx files.
  generate-postboot  Emit an idempotent Windows Administrator PowerShell setup script.
  apply              Run preflight + verify-bundle + plan, then delegate to prepare-disk-j316s.sh.
"""

from __future__ import annotations

import argparse
import json
import os
import plistlib
import re
import subprocess
import sys
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

MIB = 1024 * 1024
GIB = 1024 * 1024 * 1024

SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parent.parent
DEFAULT_MANIFEST = SCRIPT_DIR / "manifest.j316s.json"
DEFAULT_PREPARE_SCRIPT = REPO_ROOT / "Glass" / "targets" / "j316s" / "tools" / "prepare-disk-j316s.sh"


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
            {"id": p.get("DeviceIdentifier", ""), "content": p.get("Content", ""), "name": p.get("VolumeName", "")}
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
) -> Tuple[Optional[Dict[str, Any]], List[str]]:
    errors: List[str] = []
    target_model = manifest["target"]["model"]
    if model != target_model and not force_model:
        errors.append(f"Host model {model!r} != target {target_model!r} (pass --force-model to override)")

    cfg = manifest["disk"]
    total_mb = windows_total_mb if windows_total_mb is not None else int(cfg["default_windows_total_mb"])
    esp = esp_mib if esp_mib is not None else int(cfg["esp_mib"])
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
    pfx_files = [str(p.relative_to(drivers_dir)) for p in all_files if p.suffix.lower() in (".pfx", ".p12", ".key")]
    if pfx_files:
        errors.append(f"Private key/certificate files found in driver bundle (refused): {', '.join(sorted(pfx_files))}")

    by_lower: Dict[str, List[Path]] = {}
    for p in all_files:
        by_lower.setdefault(p.name.lower(), []).append(p)

    for tier in manifest["tiers"]:
        is_optional = bool(tier.get("optional", False))
        for drv in tier["drivers"]:
            stem = drv.lower()
            has_inf = f"{stem}.inf" in by_lower
            has_sys_or_dll = (f"{stem}.sys" in by_lower) or (f"{stem}.dll" in by_lower)
            has_cat = f"{stem}.cat" in by_lower
            # Special case: HalExtAppleInterruptController is a .dll with optional inf/cat
            ok = has_inf and has_sys_or_dll and has_cat
            if drv == "HalExtAppleInterruptController":
                ok = has_sys_or_dll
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


def render_postboot_ps1(manifest: Dict[str, Any]) -> str:
    lines = [
        "# SPDX-License-Identifier: MIT",
        "# Generated by tools/j316s-installer/j316s-install.py for J316s (MacBookPro18,1 / T6000).",
        "# Run as Administrator on Windows 11 ARM64.",
        "[CmdletBinding()]",
        "param(",
        "    [Parameter(Mandatory = $true)]",
        "    [string]$DriverRoot,",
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
        "Write-Host '=== 1. Test Signing Check ==='",
        "$bcd = & bcdedit /enum '{current}' 2>&1 | Out-String",
        "if ($bcd -notmatch 'testsigning\\s+Yes') {",
        "    Write-Warning 'testsigning is NOT enabled. Run: bcdedit /set testsigning on'",
        "}",
        "",
        "function Install-DriverByName([string]$name) {",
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
    ]

    for tier in manifest["tiers"]:
        tier_name = tier["name"]
        optional = bool(tier.get("optional", False))
        lines.append(f"Write-Host '=== Tier: {tier_name} ==='")
        if optional:
            lines.append("if ($IncludeOptional) {")
        for drv in tier["drivers"]:
            if drv == "HalExtAppleInterruptController":
                continue
            indent = "    " if optional else ""
            lines.append(f"{indent}Install-DriverByName '{drv}'")
        if optional:
            lines.append("}")
        lines.append("")

    lines.append("Write-Host '=== Apply Required J316s Registry Settings ==='")
    for reg in manifest["registry_settings"]:
        path = reg["path"]
        name = reg["name"]
        rtype = reg["type"]
        val = reg["value"]
        lines.append(f"# {reg['reason']}")
        lines.append(f"if (-not (Test-Path -LiteralPath '{path}')) {{ New-Item -Path '{path}' -Force | Out-Null }}")
        lines.append(f"New-ItemProperty -Path '{path}' -Name '{name}' -PropertyType {rtype} -Value {val} -Force | Out-Null")
    lines.append("")
    lines.append("Write-Host '=== Optional Root PDOs ==='")
    lines.append("if ($InstallRootPdos) {")
    lines.append("    $cam = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like 'ROOT\\CAMERA*' -or $_.InstanceId -like 'ROOT\\AURORA_ISP*' }")
    lines.append("    if (-not $cam) {")
    lines.append("        $ispCap = Get-ChildItem -LiteralPath $DriverRoot -Filter 'isp-capture.exe' -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1")
    lines.append("        $ispInf = Get-ChildItem -LiteralPath $DriverRoot -Filter 'AppleIsp.inf' -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1")
    lines.append("        if ($ispCap -and $ispInf) {")
    lines.append("            & $ispCap.FullName --install-root $ispInf.FullName")
    lines.append("        } else {")
    lines.append("            Write-Warning 'isp-capture.exe or AppleIsp.inf not found under DriverRoot'")
    lines.append("        }")
    lines.append("    }")
    lines.append("    $nvram = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.HardwareID -contains 'ROOT\\AURORA_NVRAM' }")
    lines.append("    if (-not $nvram) {")
    lines.append("        $bless = Get-ChildItem -LiteralPath $DriverRoot -Filter 'aurora-bless.exe' -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1")
    lines.append("        $nvInf = Get-ChildItem -LiteralPath $DriverRoot -Filter 'AppleNvram.inf' -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1")
    lines.append("        if ($bless -and $nvInf) {")
    lines.append("            & $bless.FullName --install-root $nvInf.FullName")
    lines.append("        } else {")
    lines.append("            Write-Warning 'aurora-bless.exe or AppleNvram.inf not found under DriverRoot'")
    lines.append("        }")
    lines.append("    }")
    lines.append("}")
    lines.append("")

    cal_files = manifest.get("optional_calibration_files", [])
    lines.extend([
        "Write-Host '=== Post-Install Health Check ==='",
        "$bad = Get-PnpDevice -PresentOnly | Where-Object { $_.Status -ne 'OK' }",
        "if ($bad) {",
        "    $bad | Format-Table Status, InstanceId, FriendlyName -AutoSize",
        "} else {",
        "    Write-Host 'OK: All present PnP devices report Status=OK.'",
        "}",
        "Write-Host '=== Installed Driver Versions ==='",
        "Get-PnpDevice -PresentOnly | ForEach-Object {",
        "    $svc = (Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName 'DEVPKEY_Device_Service' -ErrorAction SilentlyContinue).Data",
        "    $ver = (Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName 'DEVPKEY_Device_DriverVersion' -ErrorAction SilentlyContinue).Data",
        "    if ($svc -like 'Apple*') { [PSCustomObject]@{ Service=$svc; Version=$ver; Status=$_.Status; InstanceId=$_.InstanceId } }",
        "} | Sort-Object Service | Format-Table -AutoSize",
    ])
    if cal_files:
        lines.append("Write-Host '=== Optional macOS Calibration Files ==='")
        for cf in cal_files:
            lines.append(f"if (Test-Path -LiteralPath '{cf}') {{ Write-Host 'PRESENT: {cf}' }} else {{ Write-Host 'INFO (optional, missing): {cf}' }}")
    lines.append("")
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
            warnings.append(f"Registry value missing (optional/defaulted?): {key} (expected {reg['value']})")
            continue
        got = reg_actual_ci[key.lower()]
        if int(got) != int(reg["value"]):
            errors.append(f"Registry mismatch {key}: got {got}, expected {reg['value']}")

    cal_map = snapshot.get("calibration_files", {})
    cal_map_ci = {k.lower(): bool(v) for k, v in cal_map.items()}
    for cf in manifest.get("optional_calibration_files", []):
        if not cal_map_ci.get(cf.lower(), False):
            notes.append(f"Optional calibration file absent: {cf}")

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

    ps = (
        "$ProgressPreference='SilentlyContinue'; "
        "$ErrorActionPreference='SilentlyContinue'; "
        "$bcd = (& bcdedit /enum '{current}' 2>&1 | Out-String); "
        "$ts = ($bcd -match 'testsigning\\s+Yes'); "
        "$bad = @(Get-PnpDevice -PresentOnly | Where-Object { $_.Status -ne 'OK' } | ForEach-Object { @{ instance_id=$_.InstanceId; status=[string]$_.Status } }); "
        "$drvs = @{}; "
        "Get-PnpDevice -PresentOnly | ForEach-Object { "
        "  $svc = (Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName 'DEVPKEY_Device_Service').Data; "
        "  $ver = (Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName 'DEVPKEY_Device_DriverVersion').Data; "
        "  if ($svc -and $ver -and -not $drvs.ContainsKey([string]$svc)) { $drvs[[string]$svc] = [string]$ver } "
        "}; "
        "$regs = @{}; "
        f"$regSpecs = @({', '.join(reg_pairs)}); "
        "foreach ($r in $regSpecs) { "
        "  $it = Get-ItemProperty -LiteralPath $r.path -Name $r.name; "
        "  if ($null -ne $it) { $regs[$r.key] = $it.($r.name) } "
        "}; "
        "$cals = @{}; "
        f"foreach ($cf in @({', '.join(cal_items)})) {{ $cals[$cf] = [bool](Test-Path -LiteralPath $cf) }}; "
        "$out = @{ testsigning=[bool]$ts; non_ok_devices=$bad; drivers=$drvs; registry=$regs; calibration_files=$cals; mesa_state_exists=[bool](Test-Path -LiteralPath 'C:\\Windows\\ServiceState\\AppleMesaBio') }; "
        "$out | ConvertTo-Json -Depth 5 -Compress"
    )
    import base64
    encoded = base64.b64encode(ps.encode("utf-16-le")).decode("ascii")
    raw = subprocess.check_output(
        ["ssh", "-o", "ConnectTimeout=5", target, f"powershell -NoProfile -EncodedCommand {encoded}"],
        text=True,
    )
    return json.loads(raw.strip())


def _cmd_preflight(args: argparse.Namespace) -> int:
    manifest = load_manifest(args.manifest)
    host = detect_host()
    print(f"Model: {host['model']}  macOS: {host['macos_version']}  Arch: {host['arch']}")
    if host["model"] != manifest["target"]["model"] and not args.force_model:
        print(f"WARNING: expected {manifest['target']['model']}, found {host['model']}")
    try:
        disk = json.loads(args.disk_json.read_text(encoding="utf-8")) if args.disk_json else probe_internal_disk()
    except Exception as exc:
        print(f"ERROR probing disk: {exc}", file=sys.stderr)
        return 1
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
    )
    if errors:
        for e in errors:
            print(f"ERROR: {e}", file=sys.stderr)
        return 2
    assert plan is not None
    print(json.dumps(plan, indent=2))
    return 0


def _cmd_verify(args: argparse.Namespace) -> int:
    manifest = load_manifest(args.manifest)
    result = verify_driver_bundle(args.drivers_dir, manifest, aura_dir=args.aura_dir, iso_path=args.iso)
    for row in result["drivers"]:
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
        print(f"PASS: windows audit passed ({len(manifest.get('expected_versions', {}))} expected drivers checked)")
        return 0
    return 2


def _cmd_apply(args: argparse.Namespace) -> int:
    if not args.yes_i_understand:
        print("REFUSING: --apply modifies disk partitions; pass --yes-i-understand to proceed.", file=sys.stderr)
        return 2
    manifest = load_manifest(args.manifest)
    host = detect_host()
    disk = probe_internal_disk()
    _, plan_errors = compute_partition_plan(disk, manifest, host["model"], force_model=args.force_model)
    bundle = verify_driver_bundle(args.drivers_dir, manifest, aura_dir=args.aura_dir, iso_path=args.iso)
    all_errors = plan_errors + bundle["errors"]
    if all_errors:
        for e in all_errors:
            print(f"ERROR: {e}", file=sys.stderr)
        return 2
    if not DEFAULT_PREPARE_SCRIPT.is_file():
        print(f"ERROR: missing prepare script: {DEFAULT_PREPARE_SCRIPT}", file=sys.stderr)
        return 2
    cmd = [
        str(DEFAULT_PREPARE_SCRIPT),
        "--apply",
        "--iso", str(args.iso),
        "--drivers-dir", str(args.drivers_dir),
        "--aura-dir", str(args.aura_dir),
    ]
    if args.force_model:
        cmd.append("--force-model")
    print("Delegating to:", " ".join(cmd))
    rc = subprocess.call(cmd)
    if rc == 0:
        print("Next step: boot into 1TR Recovery and run aura/tools/recovery/enroll-stage1.sh.")
    return rc


def build_parser() -> argparse.ArgumentParser:
    p = argparse.ArgumentParser(description="J316s Windows 11 ARM64 guided installer foundation")
    p.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    sub = p.add_subparsers(dest="command", required=True)

    sp = sub.add_parser("preflight")
    sp.add_argument("--disk-json", type=Path)
    sp.add_argument("--force-model", action="store_true")
    sp.set_defaults(func=_cmd_preflight)

    sp = sub.add_parser("plan")
    sp.add_argument("--disk-json", type=Path)
    sp.add_argument("--model")
    sp.add_argument("--windows-total-mb", type=int)
    sp.add_argument("--esp-mib", type=int)
    sp.add_argument("--src-mib", type=int)
    sp.add_argument("--force-model", action="store_true")
    sp.set_defaults(func=_cmd_plan)

    sp = sub.add_parser("verify-bundle")
    sp.add_argument("--drivers-dir", type=Path, required=True)
    sp.add_argument("--aura-dir", type=Path)
    sp.add_argument("--iso", type=Path)
    sp.set_defaults(func=_cmd_verify)

    sp = sub.add_parser("generate-postboot")
    sp.add_argument("--out", type=Path, required=True)
    sp.set_defaults(func=_cmd_postboot)

    sp = sub.add_parser("audit-windows")
    sp.add_argument("--ssh")
    sp.add_argument("--snapshot-json", type=Path)
    sp.set_defaults(func=_cmd_audit_windows)

    sp = sub.add_parser("apply")
    sp.add_argument("--drivers-dir", type=Path, required=True)
    sp.add_argument("--aura-dir", type=Path, required=True)
    sp.add_argument("--iso", type=Path, required=True)
    sp.add_argument("--force-model", action="store_true")
    sp.add_argument("--yes-i-understand", action="store_true")
    sp.set_defaults(func=_cmd_apply)

    return p


def main(argv: Optional[List[str]] = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    return int(args.func(args))


if __name__ == "__main__":
    raise SystemExit(main())
