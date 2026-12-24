#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Safe uninstaller and lossless APFS space reclaimer for J316s Windows 11 ARM64.

Safety invariants:
  - Defaults to --dry-run (read-only plan; zero disk writes).
  - Never touches Apple_APFS_ISC, Apple_APFS_Recovery, or the booted macOS APFS container.
  - Refuses full secondary macOS installations, unknown partitions, or non-contiguous layouts.
  - Switches default boot disk back to '/' (Macintosh HD) BEFORE deleting any partition.
  - Real execution requires root, --apply, --yes-i-understand, and exact confirmation phrase.

Python 3.9+ stdlib only.
"""

from __future__ import annotations

import os
import plistlib
import subprocess
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

MIB = 1024 * 1024
GIB = 1024 * 1024 * 1024

CONFIRM_PHRASE = "卸载Windows并回收空间"
STUB_MIN_BYTES = 1 * GIB
STUB_MAX_BYTES = 8 * GIB
STUB_NAME_MARKERS = ("choose an os to install:", "aurora", "windows")
STUB_FILE_MARKERS = (
    "Finish Installation.app",
    "Aurora J316s 引导安装器.app",
    "Aurora/Recovery/InstallData",
    "usr/standalone/bootcaches.plist",
)
FORBIDDEN_TYPES = ("Apple_APFS_ISC", "Apple_APFS_Recovery")


def _diskutil_plist(args: List[str]) -> Dict[str, Any]:
    raw = subprocess.check_output(["diskutil"] + args, stderr=subprocess.DEVNULL)
    return plistlib.loads(raw)


def _get_current_boot_device() -> str:
    try:
        return subprocess.check_output(["bless", "--info", "--getBoot"], text=True, stderr=subprocess.DEVNULL).strip()
    except Exception:
        return ""


def _inspect_stub_volume(vol_name: str, mount_point: str) -> Tuple[bool, bool, str]:
    """Return (is_stub, is_full_macos, reason)."""
    if mount_point and Path(mount_point).is_dir():
        mp = Path(mount_point)
        has_apps = (mp / "Applications").is_dir()
        has_finder = (mp / "System" / "Library" / "CoreServices" / "Finder.app").is_dir()
        if has_apps and has_finder:
            return False, True, "contains full macOS (/Applications + Finder.app)"
        for rel in STUB_FILE_MARKERS:
            if (mp / rel).exists():
                return True, False, f"found stub marker {rel}"

    low = vol_name.lower()
    for token in STUB_NAME_MARKERS:
        if token in low:
            return True, False, f"volume name matches {token!r}"
    return False, False, ""


def probe_uninstall_inventory() -> Dict[str, Any]:
    """Probe internal disk layout read-only and collect APFS/ESP/Windows metadata."""
    list_plist = _diskutil_plist(["list", "-plist", "internal"])
    apfs_plist = _diskutil_plist(["apfs", "list", "-plist"])
    root_info = _diskutil_plist(["info", "-plist", "/"])

    whole_disks = list_plist.get("WholeDisks", [])
    if not whole_disks:
        raise RuntimeError("No internal whole disks found")
    phys = whole_disks[0]
    phys_entry = next(
        (d for d in list_plist.get("AllDisksAndPartitions", []) if d.get("DeviceIdentifier") == phys),
        None,
    )
    if not phys_entry:
        raise RuntimeError(f"Missing partition list for {phys}")

    root_container = root_info.get("APFSContainerReference", "")
    containers_by_ref: Dict[str, Dict[str, Any]] = {}
    for c in apfs_plist.get("Containers", []):
        ref = c.get("ContainerReference", "")
        if ref:
            containers_by_ref[ref] = c

    partitions: List[Dict[str, Any]] = []
    for p in phys_entry.get("Partitions", []):
        dev_id = p.get("DeviceIdentifier", "")
        content = p.get("Content", "")
        size = int(p.get("Size", 0))
        info: Dict[str, Any] = {}
        try:
            info = _diskutil_plist(["info", "-plist", dev_id])
        except Exception:
            pass
        part_uuid = info.get("DiskUUID", "") or p.get("DiskUUID", "")
        vol_name = info.get("VolumeName", "") or p.get("VolumeName", "")
        mount_point = info.get("MountPoint", "") or p.get("MountPoint", "")
        container_ref = info.get("APFSContainerReference", "") or p.get("APFSContainerReference", "")

        entry: Dict[str, Any] = {
            "id": dev_id,
            "content": content,
            "size": size,
            "uuid": part_uuid,
            "name": vol_name,
            "mount_point": mount_point,
            "apfs_container": container_ref,
            "is_root_container": bool(container_ref and container_ref == root_container),
            "volumes": [],
        }

        if content == "Apple_APFS" and container_ref in containers_by_ref:
            cobj = containers_by_ref[container_ref]
            for v in cobj.get("Volumes", []):
                entry["volumes"].append(
                    {
                        "id": v.get("DeviceIdentifier", ""),
                        "name": v.get("Name", ""),
                        "uuid": v.get("VolumeUUID", ""),
                        "roles": list(v.get("Roles", [])),
                        "mount_point": v.get("MountPoint", ""),
                    }
                )
        elif content == "Apple_APFS":
            for v in p.get("APFSVolumes", []):
                entry["volumes"].append(
                    {
                        "id": v.get("DeviceIdentifier", ""),
                        "name": v.get("VolumeName", ""),
                        "uuid": v.get("VolumeUUID", ""),
                        "roles": list(v.get("Roles", [])),
                        "mount_point": v.get("MountPoint", ""),
                    }
                )

        # Annotate stub / full macOS clues using mounted volumes when available.
        if content == "Apple_APFS" and not entry["is_root_container"]:
            is_stub = False
            is_full = False
            reason = ""
            for v in entry["volumes"]:
                s, f, r = _inspect_stub_volume(v.get("name", ""), v.get("mount_point", ""))
                if f:
                    is_full = True
                    reason = r
                    break
                if s:
                    is_stub = True
                    reason = r
            entry["is_stub_candidate"] = is_stub and not is_full and (STUB_MIN_BYTES <= size <= STUB_MAX_BYTES)
            entry["is_full_macos"] = is_full
            entry["stub_reason"] = reason
        elif content == "EFI":
            mp = mount_point
            has_aurora_esp = False
            if mp and Path(mp).is_dir():
                has_aurora_esp = (
                    (Path(mp) / "aurora" / "stage2.bin").exists()
                    or (Path(mp) / "EFI" / "Aurora" / "MACBOOKPRO16LATE2021_EFI.fd").exists()
                )
            entry["has_aurora_esp"] = has_aurora_esp

        partitions.append(entry)

    # Sort by GPT slice number when available (disk0s1, disk0s2, ...).
    def _slice_key(item: Dict[str, Any]) -> Tuple[int, str]:
        dev = item["id"]
        if "s" in dev:
            tail = dev.rsplit("s", 1)[1]
            if tail.isdigit():
                return (int(tail), dev)
        return (999, dev)

    partitions.sort(key=_slice_key)

    return {
        "phys_disk": phys,
        "root_container": root_container,
        "root_volume_name": root_info.get("VolumeName", "Macintosh HD"),
        "root_volume_uuid": root_info.get("VolumeUUID", ""),
        "current_boot_device": _get_current_boot_device(),
        "partitions": partitions,
    }


def _classify_partition(p: Dict[str, Any]) -> Tuple[str, str]:
    """Return (role, reason).

    Roles: PROTECTED_ISC, PROTECTED_ROOT, PROTECTED_RECOVERY,
           REMOVE_STUB, REMOVE_WINESP, REMOVE_WINDOWS, REMOVE_WINSRC, UNKNOWN.
    """
    content = p.get("content", "")
    name = (p.get("name") or "").strip()
    name_up = name.upper()

    if content == "Apple_APFS_ISC":
        return "PROTECTED_ISC", "Apple iSC 系统容器（禁止触碰）"
    if content == "Apple_APFS_Recovery":
        return "PROTECTED_RECOVERY", "Apple Recovery 恢复容器（禁止触碰）"
    if p.get("is_root_container"):
        return "PROTECTED_ROOT", "当前正在运行的 macOS 主容器（将无损扩容回收空间）"

    if content == "Apple_APFS":
        if p.get("is_full_macos"):
            return "UNKNOWN", f"检测到疑似完整第二套 macOS 容器（{p.get('stub_reason', '')}），拒绝卸载"
        size = int(p.get("size", 0))
        if p.get("is_stub_candidate"):
            return "REMOVE_STUB", f"Aurora/Windows 启动 stub 容器（{p.get('stub_reason', 'matched')}）"
        # Fallback for mock JSON tests without pre-annotated flags.
        if STUB_MIN_BYTES <= size <= STUB_MAX_BYTES:
            for v in p.get("volumes", []):
                vname = (v.get("name") or "").lower()
                if any(tok in vname for tok in STUB_NAME_MARKERS):
                    return "REMOVE_STUB", f"Aurora/Windows 启动 stub 容器（卷名 {v.get('name')}）"
        return "UNKNOWN", f"无法确认是否为 Aurora stub 的 APFS 容器 ({size / GIB:.2f} GiB)"

    if content == "EFI" and (name_up == "WINESP" or p.get("has_aurora_esp")):
        return "REMOVE_WINESP", "Windows EFI 分区 (WINESP)"

    if content == "Microsoft Basic Data" and name_up == "WINDOWS":
        return "REMOVE_WINDOWS", "Windows 11 系统分区 (WINDOWS)"

    if content == "Microsoft Basic Data" and name_up == "WINSRC":
        return "REMOVE_WINSRC", "Windows 离线安装暂存分区 (WINSRC)"

    return "UNKNOWN", f"未识别分区（content={content!r}, name={name!r}）"


def build_uninstall_plan(inventory: Dict[str, Any]) -> Tuple[Optional[Dict[str, Any]], List[str]]:
    """Build a strictly validated, read-only uninstall and APFS reclaim plan."""
    errors: List[str] = []
    parts = inventory.get("partitions", [])
    if not parts:
        return None, ["未检测到任何内部分区"]

    classified: List[Dict[str, Any]] = []
    root_idx = -1
    isc_idx = -1
    recovery_idx = -1

    for idx, p in enumerate(parts):
        role, reason = _classify_partition(p)
        item = dict(p)
        item["role"] = role
        item["reason"] = reason
        classified.append(item)
        if role == "PROTECTED_ROOT":
            if root_idx != -1:
                errors.append("检测到多个正在运行的 macOS 主容器")
            root_idx = idx
        elif role == "PROTECTED_ISC":
            isc_idx = idx
        elif role == "PROTECTED_RECOVERY":
            recovery_idx = idx

    if root_idx < 0:
        errors.append("无法定位当前运行的 macOS 主 APFS 容器（拒绝生成卸载计划）")
    if isc_idx < 0:
        errors.append("未找到受保护的 Apple_APFS_ISC 容器")
    if recovery_idx < 0:
        errors.append("未找到受保护的 Apple_APFS_Recovery 容器")
    if errors:
        return None, errors

    if not (isc_idx < root_idx < recovery_idx):
        errors.append("分区顺序异常：期望 Apple_APFS_ISC < macOS 主容器 < Apple_APFS_Recovery")
        return None, errors

    to_remove: List[Dict[str, Any]] = []
    protected: List[Dict[str, Any]] = []
    for idx, item in enumerate(classified):
        role = item["role"]
        if role.startswith("PROTECTED_"):
            protected.append(item)
            continue
        if idx <= root_idx or idx >= recovery_idx:
            errors.append(
                f"分区 {item['id']} ({item.get('name') or item.get('content')}) 位于主 macOS 与 Recovery 之外，拒绝操作"
            )
            continue
        if role == "UNKNOWN":
            errors.append(f"存在未识别或受保护边界冲突的分区 {item['id']}：{item['reason']}")
            continue
        to_remove.append(item)

    if errors:
        return None, errors

    if not to_remove:
        return None, ["未检测到可卸载的 Aurora/Windows 分区（stub / WINESP / WINDOWS / WINSRC）"]

    main_part = classified[root_idx]
    main_apfs_id = main_part["id"]
    reclaim_bytes = sum(int(item.get("size", 0)) for item in to_remove)

    # Order deletions safely: stub first (deleteContainer), then data/src/esp in reverse slice order.
    commands: List[List[str]] = []
    # Step 1: ALWAYS switch default boot disk back to Macintosh HD first.
    commands.append(["bless", "--setBoot", "--mount", "/"])

    stubs = [x for x in to_remove if x["role"] == "REMOVE_STUB"]
    others = [x for x in to_remove if x["role"] != "REMOVE_STUB"]
    # Delete tail -> head: WINSRC -> WINDOWS -> WINESP
    order_rank = {"REMOVE_WINSRC": 0, "REMOVE_WINDOWS": 1, "REMOVE_WINESP": 2}
    others.sort(key=lambda x: (order_rank.get(x["role"], 9), x["id"]))

    for s in stubs:
        container_ref = s.get("apfs_container") or s["id"]
        commands.append(["diskutil", "apfs", "deleteContainer", container_ref])

    for o in others:
        commands.append(["diskutil", "unmount", "force", o["id"]])
        commands.append(["diskutil", "eraseVolume", "free", "none", o["id"]])

    # Step 4: Grow macOS main APFS container losslessly into reclaimed free space.
    commands.append(["diskutil", "apfs", "resizeContainer", main_apfs_id, "0"])

    plan: Dict[str, Any] = {
        "schema": "aurora.uninstall.j316s.v1",
        "phys_disk": inventory["phys_disk"],
        "main_apfs_id": main_apfs_id,
        "main_apfs_old_bytes": int(main_part.get("size", 0)),
        "root_volume_name": inventory.get("root_volume_name", "Macintosh HD"),
        "current_boot_device": inventory.get("current_boot_device", ""),
        "reclaim_bytes": reclaim_bytes,
        "confirm_phrase": CONFIRM_PHRASE,
        "protected": [
            {
                "id": x["id"],
                "role": x["role"],
                "content": x["content"],
                "name": x.get("name", ""),
                "uuid": x.get("uuid", ""),
                "size": int(x.get("size", 0)),
                "reason": x["reason"],
            }
            for x in protected
        ],
        "to_remove": [
            {
                "id": x["id"],
                "role": x["role"],
                "content": x["content"],
                "name": x.get("name", ""),
                "uuid": x.get("uuid", ""),
                "apfs_container": x.get("apfs_container", ""),
                "size": int(x.get("size", 0)),
                "reason": x["reason"],
            }
            for x in to_remove
        ],
        "commands": commands,
    }
    return plan, []


def format_plan_zh(plan: Dict[str, Any]) -> str:
    lines = [
        f"=== J316s Windows 11 无损卸载与空间回收计划 ({plan['phys_disk']}) ===",
        f"当前默认启动盘: {plan.get('current_boot_device') or '未知'}",
        f"卸载前动作: 先将默认启动盘切回 {plan['root_volume_name']} (/)",
        "",
        "【严格受保护分区（绝不修改）】",
    ]
    for p in plan["protected"]:
        lines.append(
            f"  [保护] {p['id']:<8s} {p['content']:<20s} {p['size'] / GIB:6.2f} GiB  {p['reason']}"
        )
    lines.append("")
    lines.append("【计划删除分区】")
    for r in plan["to_remove"]:
        label = r["name"] or r["apfs_container"] or r["content"]
        lines.append(
            f"  [删除] {r['id']:<8s} {label:<24s} {r['size'] / GIB:6.2f} GiB  {r['reason']}"
        )
    lines.append("")
    lines.append(f"预计无损回收并入 {plan['main_apfs_id']}: {plan['reclaim_bytes'] / GIB:.2f} GiB")
    lines.append("")
    lines.append("【将依次执行的命令】")
    for i, cmd in enumerate(plan["commands"], 1):
        lines.append(f"  {i}. {' '.join(cmd)}")
    return "\n".join(lines)


def _partition_exists(phys_disk: str, dev_id: str) -> bool:
    try:
        lp = _diskutil_plist(["list", "-plist", phys_disk])
        for entry in lp.get("AllDisksAndPartitions", []):
            for p in entry.get("Partitions", []):
                if p.get("DeviceIdentifier") == dev_id:
                    return True
    except Exception:
        pass
    return False


def execute_uninstall_plan(
    plan: Dict[str, Any],
    *,
    apply: bool = False,
    yes_i_understand: bool = False,
    confirm_phrase: str = "",
) -> Tuple[int, List[str]]:
    """Execute or dry-run the validated uninstall plan."""
    logs: List[str] = []
    if not apply:
        logs.append("[DRY-RUN] 未执行任何写入操作。")
        return 0, logs

    if not yes_i_understand:
        logs.append("REFUSING: 真实卸载必须显式传递 --yes-i-understand。")
        return 2, logs
    if confirm_phrase != CONFIRM_PHRASE:
        logs.append(f"REFUSING: 确认短语不匹配（需准确输入：{CONFIRM_PHRASE}）。")
        return 2, logs
    if os.geteuid() != 0:
        logs.append("ERROR: 真实卸载需要 root 权限（请使用 sudo）。")
        return 2, logs

    protected_before = {
        p["id"]: (p["uuid"], p["size"], p["content"])
        for p in plan["protected"]
        if p["role"] in ("PROTECTED_ISC", "PROTECTED_RECOVERY")
    }

    # 1. Switch default boot disk back to macOS root BEFORE any deletion.
    rc = subprocess.call(["bless", "--setBoot", "--mount", "/"])
    if rc != 0:
        logs.append(f"ERROR: bless --setBoot --mount / failed (exit {rc}); aborted before any deletion.")
        return 3, logs
    logs.append("OK: 已将默认启动盘切回 Macintosh HD (/)。")

    # 2. Delete stubs and Windows partitions.
    for item in plan["to_remove"]:
        dev_id = item["id"]
        if item["role"] == "REMOVE_STUB":
            cref = item.get("apfs_container") or dev_id
            logs.append(f"正在删除 stub 容器 {cref} ({dev_id})...")
            rc = subprocess.call(["diskutil", "apfs", "deleteContainer", cref])
            if rc != 0:
                logs.append(f"ERROR: deleteContainer {cref} failed (exit {rc})")
                return 4, logs
            if _partition_exists(plan["phys_disk"], dev_id):
                rc2 = subprocess.call(["diskutil", "eraseVolume", "free", "none", dev_id])
                if rc2 != 0:
                    logs.append(f"ERROR: eraseVolume free none {dev_id} failed (exit {rc2})")
                    return 4, logs
        else:
            logs.append(f"正在卸载并删除 {dev_id} ({item.get('name') or item['role']})...")
            subprocess.call(["diskutil", "unmount", "force", dev_id])
            rc = subprocess.call(["diskutil", "eraseVolume", "free", "none", dev_id])
            if rc != 0:
                logs.append(f"ERROR: eraseVolume free none {dev_id} failed (exit {rc})")
                return 5, logs

    # 3. Grow macOS main APFS container back to full reclaimed space.
    main_id = plan["main_apfs_id"]
    logs.append(f"正在无损扩容 {main_id} 至全部可用空间...")
    rc = subprocess.call(["diskutil", "apfs", "resizeContainer", main_id, "0"])
    if rc != 0:
        logs.append(f"ERROR: diskutil apfs resizeContainer {main_id} 0 failed (exit {rc})")
        return 6, logs

    # 4. Verify protected containers unchanged and main APFS grew.
    after = probe_uninstall_inventory()
    after_by_id = {p["id"]: p for p in after["partitions"]}
    for pid, (old_uuid, old_size, old_content) in protected_before.items():
        cur = after_by_id.get(pid)
        if not cur or cur.get("content") != old_content or cur.get("uuid") != old_uuid or int(cur.get("size", 0)) != old_size:
            logs.append(f"WARNING: 受保护分区 {pid} 属性发生变化，请立即核查 diskutil list！")
    new_main = after_by_id.get(main_id)
    if new_main and int(new_main.get("size", 0)) > int(plan["main_apfs_old_bytes"]):
        gained = (int(new_main["size"]) - int(plan["main_apfs_old_bytes"])) / GIB
        logs.append(f"PASS: 卸载与空间回收完成，{main_id} 已增加 {gained:.2f} GiB。")
    else:
        logs.append(f"WARNING: {main_id} 尺寸未如期增长，请手动检查 diskutil apfs resizeContainer {main_id} limits。")

    return 0, logs
