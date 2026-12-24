#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Stage the Aurora J316s native AppKit 1TR recovery app onto a stub System volume.

Writes:
  <stub>/Aurora J316s 引导安装器.app/                      (signed app copy, signature untouched)
  <stub>/Aurora/Recovery/InstallData/install-config.json   (external config, schema aurora.j316s.recovery.v1)
  <stub>/Aurora/Recovery/InstallData/aura-stage1-boot.macho
  <stub>/.IAPhysicalMedia                                  (XML plist for 1TR auto-launch)
  <stub>/Finish Installation.app/Contents/Resources/step2.sh (optional relative chain launcher)

Python 3.9+ stdlib only.
"""

from __future__ import annotations

import hashlib
import json
import os
import plistlib
import shutil
import struct
import subprocess
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

RECOVERY_APP_NAME = "Aurora J316s 引导安装器.app"
RECOVERY_CONFIG_REL = "Aurora/Recovery/InstallData/install-config.json"
RECOVERY_STAGE1_REL = "Aurora/Recovery/InstallData/aura-stage1-boot.macho"
RECOVERY_EXECUTABLE_REL = "Contents/MacOS/AuroraJ316sRecovery"

MH_MAGIC_64 = 0xFEEDFACF
MH_FILESET = 12
LC_SEGMENT_64 = 0x19


class RecoveryStageError(RuntimeError):
    """Raised when staging inputs fail validation."""


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        while True:
            chunk = fh.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def validate_stage1_macho(path: Path) -> Dict[str, Any]:
    """Validate that path is a 64-bit ARM Mach-O fileset boot object without __TEXT_BOOT_EXEC."""
    if not path.is_file():
        raise RecoveryStageError(f"Stage 1 Mach-O not found: {path}")
    data = path.read_bytes()
    if len(data) < 32:
        raise RecoveryStageError(f"Stage 1 Mach-O truncated: {path}")
    magic, _cputype, _cpusub, filetype, ncmds, sizeofcmds, _flags, _res = struct.unpack_from("<8I", data, 0)
    if magic != MH_MAGIC_64:
        raise RecoveryStageError(f"Not a 64-bit Mach-O file: {path}")
    if filetype != MH_FILESET:
        raise RecoveryStageError(f"Expected MH_FILESET (12) boot object, got filetype={filetype}")
    if 32 + sizeofcmds > len(data):
        raise RecoveryStageError("Mach-O load commands exceed file length")

    offset = 32
    has_text_exec = False
    for _ in range(ncmds):
        if offset + 8 > 32 + sizeofcmds:
            raise RecoveryStageError("Truncated Mach-O load command")
        cmd, cmdsize = struct.unpack_from("<2I", data, offset)
        if cmdsize < 8 or cmdsize % 8 != 0 or offset + cmdsize > 32 + sizeofcmds:
            raise RecoveryStageError("Malformed Mach-O load command")
        if cmd == LC_SEGMENT_64 and cmdsize >= 72:
            segname = data[offset + 8 : offset + 24].split(b"\x00", 1)[0].decode("ascii", errors="replace")
            _vmaddr, vmsize, _fileoff, filesize = struct.unpack_from("<4Q", data, offset + 24)
            if segname == "__TEXT_BOOT_EXEC" and (vmsize != 0 or filesize != 0):
                raise RecoveryStageError("Stage 1 Mach-O has non-empty __TEXT_BOOT_EXEC (would enter SPTM)")
            if segname == "__TEXT_EXEC" and vmsize > 0:
                has_text_exec = True
        offset += cmdsize
    if not has_text_exec:
        raise RecoveryStageError("Stage 1 Mach-O missing non-empty __TEXT_EXEC segment")

    return {
        "path": str(path),
        "size": len(data),
        "sha256": hashlib.sha256(data).hexdigest(),
    }


def _diskutil_plist(args: List[str]) -> Dict[str, Any]:
    raw = subprocess.check_output(["diskutil"] + args, stderr=subprocess.DEVNULL)
    return plistlib.loads(raw)


def probe_stub_and_source_identities(stub_volume: Path, source_volume: Path = Path("/")) -> Dict[str, Any]:
    """Read APFS UUIDs and authorized source VolumeOwner UUIDs for install-config.json."""
    stub_info = _diskutil_plist(["info", "-plist", str(stub_volume)])
    src_info = _diskutil_plist(["info", "-plist", str(source_volume)])

    stub_group = (stub_info.get("APFSVolumeGroupID") or "").upper()
    stub_system_uuid = (stub_info.get("VolumeUUID") or "").upper()
    stub_container = stub_info.get("APFSContainerReference", "")
    if not stub_group or not stub_system_uuid or not stub_container:
        raise RecoveryStageError(f"Could not read APFS identity for stub volume: {stub_volume}")

    preboot_uuid = ""
    apfs_list = _diskutil_plist(["apfs", "list", "-plist", stub_container])
    for cont in apfs_list.get("Containers", []):
        for vol in cont.get("Volumes", []):
            roles = list(vol.get("Roles", []))
            if "Preboot" in roles:
                preboot_uuid = (vol.get("VolumeUUID") or "").upper()
                break
    if not preboot_uuid:
        raise RecoveryStageError(f"Could not locate Preboot volume inside container {stub_container}")

    src_group = (src_info.get("APFSVolumeGroupID") or "").upper()
    src_system_uuid = (src_info.get("VolumeUUID") or "").upper()
    src_dev = src_info.get("DeviceIdentifier", "")
    if not src_group or not src_system_uuid or not src_dev:
        raise RecoveryStageError(f"Could not read APFS identity for source volume: {source_volume}")

    owner_uuids: List[str] = []
    try:
        users_plist = _diskutil_plist(["apfs", "listUsers", src_dev, "-plist"])
        for u in users_plist.get("Users", []):
            if u.get("VolumeOwner") is True:
                uid = (u.get("APFSCryptoUserUUID") or "").upper()
                if uid and uid != "00000000-0000-0000-0000-000000000000" and uid not in owner_uuids:
                    owner_uuids.append(uid)
    except Exception:
        pass

    return {
        "volumeName": stub_info.get("VolumeName") or stub_volume.name,
        "systemUUID": stub_system_uuid,
        "groupUUID": stub_group,
        "prebootUUID": preboot_uuid,
        "bootstrap": {
            "mode": "source-volume-owner",
            "sourceSystemUUID": src_system_uuid,
            "sourceGroupUUID": src_group,
            "ownerUUIDs": owner_uuids,
        },
    }


def build_install_config(
    identities: Dict[str, Any],
    esp_uuid: str,
    stage1_sha256: str,
    stage2_rel_path: str = "aurora/stage2.bin",
    boot_mode: str = "macho-standard",
) -> Dict[str, Any]:
    return {
        "schema": "aurora.j316s.recovery.v1",
        "volumeName": identities["volumeName"],
        "systemUUID": identities["systemUUID"].upper(),
        "groupUUID": identities["groupUUID"].upper(),
        "prebootUUID": identities["prebootUUID"].upper(),
        "espUUID": esp_uuid.upper(),
        "bootMode": boot_mode,
        "stage1RelPath": RECOVERY_STAGE1_REL,
        "stage1SHA256": stage1_sha256.lower(),
        "stage2RelPath": stage2_rel_path,
        "bootstrap": identities["bootstrap"],
    }


def build_iaphysical_media_plist(app_name: str = RECOVERY_APP_NAME) -> bytes:
    payload = {
        "AppName": app_name,
        "ProductBuildVersion": "00A191",
        "ProductVersion": "12.1",
    }
    return plistlib.dumps(payload, fmt=plistlib.FMT_XML, sort_keys=True)


def build_step2_launcher(app_name: str = RECOVERY_APP_NAME) -> str:
    return (
        "#!/bin/sh\n"
        "set -eu\n"
        'resources=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)\n'
        f'exec "$resources/../../../{app_name}/{RECOVERY_EXECUTABLE_REL}" "$@"\n'
    )


def stage_recovery_bundle(
    stub_volume: Path,
    recovery_app: Path,
    stage1_macho: Path,
    esp_uuid: str,
    *,
    identities: Optional[Dict[str, Any]] = None,
    apply: bool = False,
    set_boot: bool = False,
) -> Dict[str, Any]:
    """Validate and optionally write the 1TR native AppKit recovery app + .IAPhysicalMedia."""
    if not recovery_app.is_dir() or not recovery_app.name.endswith(".app"):
        raise RecoveryStageError(f"Invalid recovery app bundle: {recovery_app}")
    stage1_info = validate_stage1_macho(stage1_macho)
    if identities is None:
        identities = probe_stub_and_source_identities(stub_volume)

    app_name = recovery_app.name
    config = build_install_config(identities, esp_uuid, stage1_info["sha256"])
    marker_bytes = build_iaphysical_media_plist(app_name)

    dst_app = stub_volume / app_name
    dst_data_dir = stub_volume / "Aurora" / "Recovery" / "InstallData"
    dst_config = stub_volume / RECOVERY_CONFIG_REL
    dst_stage1 = stub_volume / RECOVERY_STAGE1_REL
    dst_marker = stub_volume / ".IAPhysicalMedia"
    dst_step2 = stub_volume / "Finish Installation.app" / "Contents" / "Resources" / "step2.sh"

    plan = {
        "apply": apply,
        "stub_volume": str(stub_volume),
        "app_dest": str(dst_app),
        "config_dest": str(dst_config),
        "stage1_dest": str(dst_stage1),
        "marker_dest": str(dst_marker),
        "stage1_sha256": stage1_info["sha256"],
        "config": config,
        "step2_shim_updated": False,
        "boot_selected": False,
    }

    if not apply:
        return plan

    if not stub_volume.is_dir():
        raise RecoveryStageError(f"Stub volume directory not mounted: {stub_volume}")

    # Copy signed app unchanged (preserve symlinks/permissions/code signature).
    if dst_app.exists():
        shutil.rmtree(dst_app)
    subprocess.check_call(["ditto", str(recovery_app), str(dst_app)])

    dst_data_dir.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(stage1_macho, dst_stage1)
    if _sha256_file(dst_stage1) != stage1_info["sha256"]:
        raise RecoveryStageError("Copied stage1 Mach-O SHA-256 verification failed")
    dst_config.write_text(json.dumps(config, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    # Write .IAPhysicalMedia XML plist for automatic 1TR launch.
    dst_marker.write_bytes(marker_bytes)

    # Update legacy Finish Installation.app launcher if present.
    if dst_step2.parent.is_dir():
        dst_step2.write_text(build_step2_launcher(app_name), encoding="utf-8")
        os.chmod(dst_step2, 0o755)
        plan["step2_shim_updated"] = True

    if set_boot:
        subprocess.check_call(["bless", "--setBoot", "--mount", str(stub_volume)])
        plan["boot_selected"] = True

    return plan
