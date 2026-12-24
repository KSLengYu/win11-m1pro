#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Extract machine-specific J316s firmware and calibration blobs on macOS.

Outputs (never committed to git):
  <out>/wireless/                BCM4387 Wi-Fi/BT firmware, calibration, schema-2 manifest.json
  <out>/aurora-firmware/apple/   isp_1921_01XX.dat, aop-als-cal.bin (plus optional HmCA*)
  <out>/extract-manifest.json    Hashes and provenance metadata (no MAC addresses or keys)

Python 3.9+ stdlib only.
"""

from __future__ import annotations

import hashlib
import json
import plistlib
import re
import shutil
import struct
import subprocess
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional, Tuple

FACTORY_DIR = Path("/System/Volumes/Hardware/FactoryData/System/Library/Caches/com.apple.factorydata")
DEFAULT_FIRMWARE_ROOT = Path("/usr/share/firmware")
DEFAULT_CAMERAD_CANDIDATES = (
    Path("/usr/sbin/appleh13camerad"),
    Path("/usr/libexec/appleh13camerad"),
)

ISP_1921_MAGIC = 0x19210106
ISP_1921_SIZE = 0xAD40  # 44352 bytes
ISP_ALIGN = 0x1000

DEVICE_WIRELESS_ROOT = r"\??\C:\NTASI\wireless"
MAX_BLOB_BYTES = 16 * 1024 * 1024
MAX_PATH_LEN = 260
MAX_NAME_LEN = 96

BT_VENDOR_TOKEN = {
    "u": "USI",
    "m": "MUR",
    "a": "AMKOR",
}

ROLE_ORDER = (
    "wifi_firmware",
    "wifi_nvram",
    "wifi_clm",
    "wifi_txcap",
    "bluetooth_firmware",
    "bluetooth_ptb",
    "wifi_calibration_msf",
    "bluetooth_taurus_bf_calibration",
    "bluetooth_taurus_calibration",
)

SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
TOKEN_RE = re.compile(r"^[A-Za-z0-9]+$")
REV_RE = re.compile(r"^[A-Za-z][0-9]$")
VER_RE = re.compile(r"^[0-9]+\.[0-9]+$")


class ExtractError(RuntimeError):
    """Raised when required firmware or calibration data cannot be extracted."""


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        while True:
            chunk = fh.read(1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def _default_ioreg(args: List[str]) -> Any:
    raw = subprocess.check_output(["ioreg"] + args, stderr=subprocess.DEVNULL)
    if not raw:
        return []
    return plistlib.loads(raw)


def _find_property_recursive(node: Any, key: str) -> Any:
    if isinstance(node, list):
        for item in node:
            found = _find_property_recursive(item, key)
            if found is not None:
                return found
    elif isinstance(node, dict):
        if key in node:
            return node[key]
        for child in node.get("IORegistryEntryChildren", []):
            found = _find_property_recursive(child, key)
            if found is not None:
                return found
    return None


def _decode_c_string(val: Any) -> str:
    if isinstance(val, bytes):
        return val.split(b"\x00", 1)[0].decode("ascii", errors="strict").strip()
    if isinstance(val, str):
        return val.strip()
    raise ExtractError(f"Expected bytes/str for property, got {type(val).__name__}")


def _decode_antenna_sku(val: Any) -> str:
    if isinstance(val, bytes):
        if len(val) >= 16:
            raw = val[8:16]
        else:
            raw = val
        sku = raw.split(b"\x00", 1)[0].decode("ascii", errors="strict").strip()
    elif isinstance(val, str):
        sku = val.strip()
    else:
        raise ExtractError(f"Unexpected wifi-antenna-sku-info type: {type(val).__name__}")
    if not sku or not TOKEN_RE.match(sku):
        raise ExtractError(f"Invalid antenna SKU parsed: {sku!r}")
    return sku


def _parse_kv_tokens(text: str) -> Dict[str, str]:
    result: Dict[str, str] = {}
    for m in re.finditer(r"([A-Za-z]+)=['\"]?([A-Za-z0-9._-]+)['\"]?", text):
        result[m.group(1)] = m.group(2)
    return result


def _parse_otp_identity(wlan_driver_tree: Any) -> Dict[str, str]:
    """Extract chip_rev, module, vendor, version from AppleBCMWLANCore / BusInterface."""
    mod_dict = _find_property_recursive(wlan_driver_tree, "ModuleDictionary")
    chip_rev = ""
    module = ""
    vendor = ""
    version = ""

    if isinstance(mod_dict, dict):
        chip_kv = _parse_kv_tokens(str(mod_dict.get("ChipInfo", "")))
        mod_kv = _parse_kv_tokens(str(mod_dict.get("ModuleInfo", "")))
        chip_rev = chip_kv.get("s", "")
        module = mod_kv.get("M", "")
        vendor = mod_kv.get("V", "")
        version = mod_kv.get("m", "")

    if not (chip_rev and module and vendor and version):
        mod_info = _find_property_recursive(wlan_driver_tree, "ModuleInfo")
        if isinstance(mod_info, str):
            kv = _parse_kv_tokens(mod_info)
            chip_rev = chip_rev or kv.get("s", "")
            module = module or kv.get("M", "")
            vendor = vendor or kv.get("V", "")
            version = version or kv.get("m", "")

    if not (chip_rev and module and vendor and version):
        otp_raw = _find_property_recursive(wlan_driver_tree, "OTP")
        if isinstance(otp_raw, (bytes, bytearray)):
            ascii_part = bytes(b if 32 <= b < 127 else 32 for b in otp_raw).decode("ascii")
            kv = _parse_kv_tokens(ascii_part)
            chip_rev = chip_rev or kv.get("s", "")
            module = module or kv.get("M", "")
            vendor = vendor or kv.get("V", "")
            version = version or kv.get("m", "")

    if not (chip_rev and module and vendor and version):
        raise ExtractError(
            "Unable to parse BCM4387 OTP identity (need s, M, V, m) from IORegistry"
        )
    if not REV_RE.match(chip_rev):
        raise ExtractError(f"Invalid OTP wifi_chip_revision: {chip_rev!r}")
    if not TOKEN_RE.match(module) or not TOKEN_RE.match(vendor):
        raise ExtractError(f"Invalid OTP module/vendor: {module!r}/{vendor!r}")
    if not VER_RE.match(version):
        raise ExtractError(f"Invalid OTP wifi_version: {version!r}")

    return {
        "wifi_chip_revision": chip_rev.upper(),
        "wifi_module": module,
        "wifi_vendor": vendor,
        "wifi_version": version,
    }


def _der_element(data: bytes, at: int, end: int) -> Tuple[int, int, int]:
    if end - at < 2:
        raise ExtractError("Truncated DER element in BWCl factory record")
    tag = data[at]
    at += 1
    if tag & 0x1F == 0x1F:
        while True:
            if at >= end:
                raise ExtractError("Truncated DER high tag")
            b = data[at]
            at += 1
            if not (b & 0x80):
                break
        tag = 0x1F | (tag & 0xE0)
    if at >= end:
        raise ExtractError("Truncated DER length")
    length = data[at]
    at += 1
    if length & 0x80:
        count = length & 0x7F
        if not (1 <= count <= 4) or at + count > end:
            raise ExtractError("Invalid DER length field")
        length = int.from_bytes(data[at : at + count], "big")
        at += count
    if length > end - at:
        raise ExtractError("DER element escapes container")
    return tag, at, at + length


def _der_children(data: bytes, start: int, end: int) -> List[Tuple[int, int, int]]:
    items: List[Tuple[int, int, int]] = []
    while start < end:
        elem = _der_element(data, start, end)
        items.append(elem)
        start = elem[2]
    return items


def _extract_btbf_from_factory(factory_dir: Path) -> Optional[bytes]:
    if not factory_dir.is_dir():
        return None
    names = sorted(p.name for p in factory_dir.iterdir() if p.name.startswith("BWCl-") and p.is_file())
    if len(names) != 1:
        return None
    data = (factory_dir / names[0]).read_bytes()
    tag, start, end = _der_element(data, 0, len(data))
    if tag != 0x30 or end != len(data):
        raise ExtractError("BWCl record is not a DER SEQUENCE")
    outer = _der_children(data, start, end)
    if len(outer) < 2 or data[outer[0][1] : outer[0][2]] != b"IMG4":
        raise ExtractError("BWCl record is not an IMG4")
    payload = _der_children(data, outer[1][1], outer[1][2])
    if (
        len(payload) < 4
        or data[payload[0][1] : payload[0][2]] != b"IM4P"
        or data[payload[1][1] : payload[1][2]] != b"BWCl"
        or payload[3][0] != 0x04
    ):
        raise ExtractError("BWCl record lacks IM4P BWCl payload")

    pending = [(payload[3][1], payload[3][2], 0)]
    while pending:
        s, e, depth = pending.pop()
        if depth > 32:
            raise ExtractError("BWCl DER nesting too deep")
        for ctag, cs, ce in _der_children(data, s, e):
            if not (ctag & 0x20):
                continue
            inner = _der_children(data, cs, ce)
            if (
                ctag == 0x30
                and len(inner) == 3
                and inner[0][0] == 0x02
                and inner[0][2] - inner[0][1] == 4
                and inner[1][0] == 0x16
                and inner[2][0] == 0x04
            ):
                name = bytes(reversed(data[inner[0][1] : inner[0][2]])).decode("ascii", errors="replace")
                if name == "BTBF":
                    blob = data[inner[2][1] : inner[2][2]]
                    if len(blob) >= 16 and blob[:4] == b"BLOB" and len(blob) <= (1 << 20):
                        return blob
            else:
                pending.append((cs, ce, depth + 1))
    return None


def _select_bt_file(bt_dir: Path, stepping: str, board: str, vendor_token: str, ext: str) -> Path:
    step_upper = stepping.upper()
    board_lower = board.lower()
    vend_upper = vendor_token.upper()
    prefix = f"bcm4387{stepping.lower()}_"
    candidates: List[Path] = []
    for p in bt_dir.iterdir():
        if not p.is_file() or p.name.startswith("._"):
            continue
        if p.suffix.lower() != f".{ext}":
            continue
        low = p.name.lower()
        if not low.startswith(prefix):
            continue
        parts = p.stem.split("_")
        parts_upper = [tok.upper() for tok in parts]
        if "PCIE" not in parts_upper:
            continue
        if vend_upper not in parts_upper:
            continue
        if not any(board_lower in tok.lower() for tok in parts):
            continue
        if "_DEV" in parts_upper:
            continue
        candidates.append(p)
    if not candidates:
        raise ExtractError(
            f"No BCM4387{step_upper} Bluetooth .{ext} found for board={board!r} vendor={vendor_token!r} in {bt_dir}"
        )
    # Deterministic newest filename order.
    candidates.sort(key=lambda item: item.name, reverse=True)
    return candidates[0]


def validate_j316s_wireless_manifest(manifest: Dict[str, Any], wireless_dir: Path) -> None:
    """Mirror AppleBcmWifi/AppleBcmBluetooth schema-2 checks and verify every SHA-256."""
    if manifest.get("schema_version") != 2:
        raise ExtractError(f"Unsupported wireless manifest schema_version: {manifest.get('schema_version')!r}")
    machine = manifest.get("machine")
    if not isinstance(machine, dict) or machine.get("target") != "J316s" or machine.get("compatible") != "apple,j316s":
        raise ExtractError("Invalid wireless manifest machine identity")
    pci = manifest.get("pci")
    if pci != {"wifi": "14e4:4433", "bluetooth": "14e4:5f71", "chip": "BCM4387"}:
        raise ExtractError(f"Invalid wireless manifest pci identity: {pci!r}")
    otp = manifest.get("otp")
    req_otp = {
        "wifi_chip_revision": REV_RE,
        "wifi_module": TOKEN_RE,
        "wifi_vendor": TOKEN_RE,
        "wifi_version": VER_RE,
        "antenna_sku": TOKEN_RE,
        "bluetooth_stepping": REV_RE,
        "bluetooth_vendor": TOKEN_RE,
    }
    if not isinstance(otp, dict) or set(otp.keys()) != set(req_otp.keys()):
        raise ExtractError("Invalid wireless manifest otp keys")
    for k, pat in req_otp.items():
        if not isinstance(otp[k], str) or not pat.match(otp[k]):
            raise ExtractError(f"Invalid otp.{k}: {otp[k]!r}")

    expected_family = f"C-4387__s-{otp['wifi_chip_revision'].upper()}"
    if manifest.get("firmware_source", {}).get("wifi_family") != expected_family:
        raise ExtractError("firmware_source.wifi_family mismatch")

    entries = manifest.get("files")
    if not isinstance(entries, list):
        raise ExtractError("wireless manifest files must be a list")
    by_role: Dict[str, Dict[str, Any]] = {}
    for entry in entries:
        role = entry.get("role")
        if not isinstance(role, str) or role in by_role:
            raise ExtractError(f"Invalid or duplicate wireless role: {role!r}")
        by_role[role] = entry
    missing = set(ROLE_ORDER) - set(by_role.keys())
    if missing:
        raise ExtractError(f"Missing wireless roles: {', '.join(sorted(missing))}")

    for role in ROLE_ORDER:
        entry = by_role[role]
        nt_path = str(entry.get("path", ""))
        src_name = str(entry.get("source_name", ""))
        digest = str(entry.get("sha256", ""))
        if not nt_path.startswith("\\??\\"):
            raise ExtractError(f"{role}.path must start with \\??\\: {nt_path!r}")
        if "/" in nt_path or len(nt_path) >= MAX_PATH_LEN:
            raise ExtractError(f"{role}.path invalid or too long: {nt_path!r}")
        if not src_name or len(src_name) >= MAX_NAME_LEN or "/" in src_name or "\\" in src_name:
            raise ExtractError(f"{role}.source_name invalid: {src_name!r}")
        if not SHA256_RE.match(digest):
            raise ExtractError(f"{role}.sha256 invalid: {digest!r}")
        local = wireless_dir / src_name
        if not local.is_file():
            raise ExtractError(f"{role} staged file missing: {local}")
        size = local.stat().st_size
        if size <= 0 or size > MAX_BLOB_BYTES:
            raise ExtractError(f"{role} file size invalid ({size} B): {local}")
        actual = _sha256_file(local)
        if actual != digest:
            raise ExtractError(f"{role} SHA-256 mismatch: expected {digest}, got {actual}")


def extract_wireless(
    out_wireless_dir: Path,
    firmware_root: Path = DEFAULT_FIRMWARE_ROOT,
    factory_dir: Path = FACTORY_DIR,
    ioreg_fn: Callable[[List[str]], Any] = _default_ioreg,
) -> Dict[str, Any]:
    """Extract BCM4387 Wi-Fi/BT firmware and calibration blobs + schema-2 manifest.json."""
    wlan_dt = ioreg_fn(["-r", "-p", "IODeviceTree", "-n", "wlan", "-a", "-l"])
    bt_dt = ioreg_fn(["-r", "-p", "IODeviceTree", "-n", "bluetooth", "-a", "-l"])
    driver_tree = ioreg_fn(["-r", "-c", "AppleBCMWLANCore", "-a", "-l"])
    if not driver_tree:
        driver_tree = ioreg_fn(["-r", "-c", "AppleBCMWLANBusInterfacePCIe", "-a", "-l"])

    board_raw = _find_property_recursive(wlan_dt, "module-instance")
    if board_raw is None:
        raise ExtractError("IODeviceTree/wlan missing module-instance")
    board = _decode_c_string(board_raw).lower()
    if not TOKEN_RE.match(board):
        raise ExtractError(f"Invalid WLAN board name: {board!r}")

    sku_raw = _find_property_recursive(wlan_dt, "wifi-antenna-sku-info")
    if sku_raw is None:
        raise ExtractError("IODeviceTree/wlan missing wifi-antenna-sku-info")
    antenna_sku = _decode_antenna_sku(sku_raw)

    wifi_cal_msf = _find_property_recursive(wlan_dt, "wifi-calibration-msf")
    if not isinstance(wifi_cal_msf, (bytes, bytearray)) or len(wifi_cal_msf) < 4 or wifi_cal_msf[:4] != b"BLOB":
        raise ExtractError("IODeviceTree/wlan missing valid wifi-calibration-msf BLOB")

    bt_cal = _find_property_recursive(bt_dt, "bluetooth-taurus-calibration")
    if not isinstance(bt_cal, (bytes, bytearray)) or len(bt_cal) < 4 or bt_cal[:4] != b"BLOB":
        raise ExtractError("IODeviceTree/bluetooth missing valid bluetooth-taurus-calibration BLOB")

    bt_cal_bf = _find_property_recursive(bt_dt, "bluetooth-taurus-calibration-bf")
    if not isinstance(bt_cal_bf, (bytes, bytearray)) or len(bt_cal_bf) < 4 or bt_cal_bf[:4] != b"BLOB":
        bt_cal_bf = _extract_btbf_from_factory(factory_dir)
    if not isinstance(bt_cal_bf, (bytes, bytearray)) or len(bt_cal_bf) < 4 or bt_cal_bf[:4] != b"BLOB":
        bt_cal_bf = bt_cal

    otp_wifi = _parse_otp_identity(driver_tree)
    wifi_rev = otp_wifi["wifi_chip_revision"]
    bt_stepping = wifi_rev.lower()
    bt_vendor = otp_wifi["wifi_vendor"].lower()
    bt_vendor_token = BT_VENDOR_TOKEN.get(bt_vendor)
    if not bt_vendor_token:
        raise ExtractError(f"Unsupported Bluetooth OTP vendor: {bt_vendor!r}")

    wifi_family = f"C-4387__s-{wifi_rev}"
    wifi_dir = firmware_root / "wifi" / wifi_family
    bt_dir = firmware_root / "bluetooth"
    if not wifi_dir.is_dir():
        raise ExtractError(f"Wi-Fi firmware directory not found: {wifi_dir}")
    if not bt_dir.is_dir():
        raise ExtractError(f"Bluetooth firmware directory not found: {bt_dir}")

    trx_src = wifi_dir / f"{board}.trx"
    clmb_src = wifi_dir / f"{board}.clmb"
    txcb_src = wifi_dir / f"{board}.txcb"
    for req in (trx_src, clmb_src, txcb_src):
        if not req.is_file():
            raise ExtractError(f"Missing Wi-Fi firmware file: {req}")

    nvram_with_ant = wifi_dir / (
        f"P-{board}-{antenna_sku}_M-{otp_wifi['wifi_module']}_V-{otp_wifi['wifi_vendor']}__m-{otp_wifi['wifi_version']}.txt"
    )
    nvram_no_ant = wifi_dir / (
        f"P-{board}_M-{otp_wifi['wifi_module']}_V-{otp_wifi['wifi_vendor']}__m-{otp_wifi['wifi_version']}.txt"
    )
    if nvram_with_ant.is_file():
        nvram_src = nvram_with_ant
    elif nvram_no_ant.is_file():
        nvram_src = nvram_no_ant
    else:
        raise ExtractError(f"Missing matching Wi-Fi NVRAM file: tried {nvram_with_ant.name} and {nvram_no_ant.name}")

    bt_bin_src = _select_bt_file(bt_dir, bt_stepping, board, bt_vendor_token, "bin")
    bt_ptb_src = _select_bt_file(bt_dir, bt_stepping, board, bt_vendor_token, "ptb")

    out_wireless_dir.mkdir(parents=True, exist_ok=True)
    staged_items: Dict[str, Tuple[str, str]] = {}

    def _copy_role(role: str, src: Path, dst_name: Optional[str] = None) -> None:
        name = dst_name or src.name
        dst = out_wireless_dir / name
        shutil.copyfile(src, dst)
        staged_items[role] = (name, _sha256_file(dst))

    def _write_role(role: str, name: str, data: bytes) -> None:
        dst = out_wireless_dir / name
        dst.write_bytes(data)
        staged_items[role] = (name, _sha256_bytes(data))

    _copy_role("wifi_firmware", trx_src)
    _copy_role("wifi_nvram", nvram_src)
    _copy_role("wifi_clm", clmb_src)
    _copy_role("wifi_txcap", txcb_src)
    _copy_role("bluetooth_firmware", bt_bin_src)
    _copy_role("bluetooth_ptb", bt_ptb_src)
    _write_role("wifi_calibration_msf", "wifi-calibration-msf.bin", bytes(wifi_cal_msf))
    _write_role("bluetooth_taurus_bf_calibration", "bluetooth-taurus-calibration-bf.bin", bytes(bt_cal_bf))
    _write_role("bluetooth_taurus_calibration", "bluetooth-taurus-calibration.bin", bytes(bt_cal))

    manifest: Dict[str, Any] = {
        "schema_version": 2,
        "machine": {
            "target": "J316s",
            "compatible": "apple,j316s",
            "board_type": f"apple,{board}",
        },
        "pci": {
            "wifi": "14e4:4433",
            "bluetooth": "14e4:5f71",
            "chip": "BCM4387",
        },
        "otp": {
            "wifi_chip_revision": wifi_rev,
            "wifi_module": otp_wifi["wifi_module"],
            "wifi_vendor": otp_wifi["wifi_vendor"],
            "wifi_version": otp_wifi["wifi_version"],
            "antenna_sku": antenna_sku,
            "bluetooth_stepping": bt_stepping,
            "bluetooth_vendor": bt_vendor,
        },
        "firmware_source": {
            "wifi_family": wifi_family,
        },
        "files": [
            {
                "role": role,
                "path": f"{DEVICE_WIRELESS_ROOT}\\{staged_items[role][0]}",
                "source_name": staged_items[role][0],
                "sha256": staged_items[role][1],
            }
            for role in ROLE_ORDER
        ],
    }

    validate_j316s_wireless_manifest(manifest, out_wireless_dir)
    manifest_path = out_wireless_dir / "manifest.json"
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    return {
        "dir": str(out_wireless_dir),
        "manifest": str(manifest_path),
        "file_count": len(manifest["files"]),
        "board": board,
        "otp": manifest["otp"],
        "files": [
            {
                "role": f["role"],
                "name": f["source_name"],
                "size": (out_wireless_dir / f["source_name"]).stat().st_size,
                "sha256": f["sha256"],
            }
            for f in manifest["files"]
        ],
    }


def _isp_setfile_header_ok(hdr: Tuple[int, ...]) -> bool:
    return (
        hdr[0] == ISP_1921_MAGIC
        and hdr[2] == 0
        and hdr[3] == 0
        and (hdr[4] & 0xFF000000) == hdr[4]
        and hdr[4] != 0
        and (hdr[5] & 0xFFFF0000) == hdr[5]
        and hdr[5] != 0
        and hdr[6] == 0
        and hdr[7] == 0x3C00000
    )


def extract_isp_setfile(
    out_apple_dir: Path,
    camerad_path: Optional[Path] = None,
) -> Dict[str, Any]:
    """Extract isp_1921_01XX.dat (44352 B) from appleh13camerad."""
    candidates = (camerad_path,) if camerad_path is not None else DEFAULT_CAMERAD_CANDIDATES
    src: Optional[Path] = None
    for cand in candidates:
        if cand is not None and cand.is_file():
            src = cand
            break
    if src is None:
        raise ExtractError("appleh13camerad not found (checked /usr/sbin and /usr/libexec)")

    data = src.read_bytes()
    found_blob: Optional[bytes] = None
    found_offset = -1
    for off in range(0, len(data), ISP_ALIGN):
        if off + 32 > len(data):
            break
        hdr = struct.unpack_from(">8L", data, off)
        if _isp_setfile_header_ok(hdr):
            if off + ISP_1921_SIZE > len(data):
                continue
            found_blob = data[off : off + ISP_1921_SIZE]
            found_offset = off
            break

    if found_blob is None:
        raise ExtractError(f"isp_1921_01XX.dat (magic 0x{ISP_1921_MAGIC:08x}) not found in {src}")

    out_apple_dir.mkdir(parents=True, exist_ok=True)
    dst = out_apple_dir / "isp_1921_01XX.dat"
    dst.write_bytes(found_blob)
    digest = _sha256_bytes(found_blob)
    return {
        "name": dst.name,
        "path": str(dst),
        "source": str(src),
        "offset": found_offset,
        "size": len(found_blob),
        "sha256": digest,
    }


def extract_als_calibration(
    out_apple_dir: Path,
    factory_dir: Path = FACTORY_DIR,
    ioreg_fn: Callable[[List[str]], Any] = _default_ioreg,
) -> Dict[str, Any]:
    """Extract aop-als-cal.bin from IORegistry als/CalibrationData (and optional HmCA*)."""
    tree = ioreg_fn(["-r", "-a", "-n", "als", "-l"])
    cal_data = _find_property_recursive(tree, "CalibrationData")
    if not isinstance(cal_data, (bytes, bytearray)) or len(cal_data) == 0:
        raise ExtractError("IORegistry 'als' CalibrationData not found or empty")

    out_apple_dir.mkdir(parents=True, exist_ok=True)
    dst = out_apple_dir / "aop-als-cal.bin"
    blob = bytes(cal_data)
    dst.write_bytes(blob)

    extras: List[Dict[str, Any]] = []
    if factory_dir.is_dir():
        try:
            for item in sorted(factory_dir.iterdir()):
                if not item.is_file() or not item.name.startswith("HmCA"):
                    continue
                try:
                    raw = item.read_bytes()
                except OSError:
                    continue
                edst = out_apple_dir / item.name
                edst.write_bytes(raw)
                extras.append({"name": item.name, "size": len(raw), "sha256": _sha256_bytes(raw)})
        except OSError:
            pass

    return {
        "name": dst.name,
        "path": str(dst),
        "size": len(blob),
        "sha256": _sha256_bytes(blob),
        "extra_hmca": extras,
    }


def _host_metadata() -> Dict[str, str]:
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


def extract_all_firmware(
    out_dir: Path,
    firmware_root: Path = DEFAULT_FIRMWARE_ROOT,
    camerad_path: Optional[Path] = None,
    factory_dir: Path = FACTORY_DIR,
    ioreg_fn: Callable[[List[str]], Any] = _default_ioreg,
    host_info: Optional[Dict[str, str]] = None,
) -> Dict[str, Any]:
    """Run all J316s firmware/calibration extractions into out_dir."""
    out_dir = out_dir.resolve()
    wireless_dir = out_dir / "wireless"
    apple_dir = out_dir / "aurora-firmware" / "apple"

    wireless_res = extract_wireless(
        wireless_dir,
        firmware_root=firmware_root,
        factory_dir=factory_dir,
        ioreg_fn=ioreg_fn,
    )
    isp_res = extract_isp_setfile(apple_dir, camerad_path=camerad_path)
    als_res = extract_als_calibration(apple_dir, factory_dir=factory_dir, ioreg_fn=ioreg_fn)

    summary: Dict[str, Any] = {
        "schema": "aurora.firmware.extract.j316s.v1",
        "host": host_info if host_info is not None else _host_metadata(),
        "wireless": wireless_res,
        "isp_calibration": isp_res,
        "als_calibration": als_res,
    }
    manifest_path = out_dir / "extract-manifest.json"
    manifest_path.write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    summary["extract_manifest"] = str(manifest_path)
    return summary
