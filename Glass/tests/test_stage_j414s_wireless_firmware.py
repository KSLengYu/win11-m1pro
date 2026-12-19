#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Offline proof of the superset -> OTP -> pinned-package pipeline."""

from __future__ import annotations

import importlib.util
import json
import pathlib
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]


def _load(name: str, relative: str):
    spec = importlib.util.spec_from_file_location(name, ROOT / relative)
    module = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(module)
    return module


STAGE = _load(
    "stage_j414s_wireless_firmware", "tools/stage-j414s-wireless-firmware.py"
)
VALIDATOR = _load(
    "validate_apple_bcm_wireless_firmware",
    "tools/validate-apple-bcm-wireless-firmware.py",
)


# Mirrors the observed macOS store: B0 ships a Tokara Bluetooth .bin but no
# Tokara .ptb, so a B0 Bluetooth OTP outcome must fail closed.
BLUETOOTH_B0_BIN = (
    "BCM4388B0_20.1.168.504_PCIE_macOS_Willamette_Tokara_CLPC_3ANT_OS_"
    "ES2p6-ES3_USI_20220302.bin"
)
BLUETOOTH_C0_BIN = (
    "BCM4388C0_24.1.584.4702_PCIE_macOS_Willamette_Tokara_CLPC_3ANT_OS_"
    "USI_20260506.bin"
)
BLUETOOTH_C0_PTB = (
    "BCM4388C0_FinalV3_PCIE_macOS_Willamette_Tokara_CLPC_3ANT_OS_USI_K_R_"
    "20230707.ptb"
)
OTP = {
    "wifi_chip_revision": "C0",
    "wifi_module": "WLMT",
    "wifi_vendor": "u",
    "wifi_version": "4.3",
    "antenna_sku": "X3",
    "bluetooth_stepping": "C0",
    "bluetooth_vendor": "u",
}
MACHINE = {
    "target": "J414s",
    "chip_id": "0x6020",
    "board_id": 4,
    "model": "Mac14,9",
    "compatible": ["J414sAP", "Mac14,9", "AppleARM"],
    "board_type": "apple,tokara",
}


def build_store(root: pathlib.Path) -> None:
    b0 = root / "wifi" / "C-4388__s-B0"
    c0 = root / "wifi" / "C-4388__s-C0"
    bt = root / "bluetooth"
    for directory in (b0, c0, bt):
        directory.mkdir(parents=True)
    for family, version in ((b0, "2.3"), (c0, "4.3")):
        for kind in ("trx", "clmb", "txcb", "sig", "man"):
            (family / f"tokara.{kind}").write_bytes(
                f"{family.name}-base-{kind}".encode()
            )
        for antenna in ("ID", "X0", "X2", "X3"):
            for kind in ("trx", "clmb", "txcb"):
                (family / f"tokara-{antenna}.{kind}").write_bytes(
                    f"{family.name}-{antenna}-{kind}".encode()
                )
            nvram = family / f"P-tokara-{antenna}_M-WLMT_V-u__m-{version}.txt"
            nvram.write_bytes(f"nvram-{family.name}-{antenna}".encode())
        (family / f"P-tokara_M-WLMT_V-u__m-{version}.txt").write_bytes(
            f"nvram-{family.name}-base".encode()
        )
    (bt / BLUETOOTH_B0_BIN).write_bytes(b"bt-b0-bin")
    (bt / BLUETOOTH_C0_BIN).write_bytes(b"bt-c0-bin")
    (bt / BLUETOOTH_C0_PTB).write_bytes(b"bt-c0-ptb")
    (root / "wifi" / "tokara-PlatformConfig.plist").write_bytes(b"plist")
    # Non-Tokara noise that must never be staged.
    (bt / "BCM4388C0_x_PCIE_macOS_Willamette_Amami_OS_USI_1.bin").write_bytes(
        b"other-board"
    )
    (b0 / "amami.trx").write_bytes(b"other-board")


def build_capture(root: pathlib.Path) -> None:
    root.mkdir(parents=True, exist_ok=True)
    files = []
    for role, filename in STAGE.CAPTURE_ROLES.items():
        path = root / filename
        path.write_bytes(f"capture-{filename}".encode())
        files.append({
            "role": role,
            "path": filename,
            "size": path.stat().st_size,
            "sha256": STAGE._sha256(path),
        })
    (root / "capture.json").write_text(json.dumps({
        "schema_version": 1,
        "machine": MACHINE,
        "files": files,
    }), encoding="utf-8")


def write_otp(path: pathlib.Path, **overrides: str) -> pathlib.Path:
    otp = dict(OTP)
    otp.update(overrides)
    path.write_text(json.dumps({
        "schema_version": 1,
        "machine": MACHINE,
        "otp": otp,
    }), encoding="utf-8")
    return path


class StageTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.root = pathlib.Path(self._tmp.name)
        self.store = self.root / "store"
        build_store(self.store)

    def stage(self) -> pathlib.Path:
        output = self.root / "superset"
        STAGE.stage_superset(self.store, output)
        return output

    def test_stage_collects_only_tokara(self):
        manifest = STAGE.load_superset(self.stage())
        families = manifest["wifi"]["families"]
        self.assertEqual(sorted(families), ["C-4388__s-B0", "C-4388__s-C0"])
        names = {
            item["source_name"]
            for family in families.values()
            for item in family["core"] + family["nvram"]
        }
        self.assertNotIn("amami.trx", names)
        bt_names = {item["source_name"] for item in manifest["bluetooth"]}
        self.assertEqual(
            bt_names,
            {BLUETOOTH_B0_BIN, BLUETOOTH_C0_BIN, BLUETOOTH_C0_PTB},
        )

    def test_stage_records_b0_ptb_gap(self):
        manifest = STAGE.load_superset(self.stage())
        self.assertIn(
            "bluetooth B0: no Tokara .ptb in the store",
            manifest["known_gaps"],
        )
        self.assertNotIn(
            "bluetooth C0: no Tokara .ptb in the store",
            manifest["known_gaps"],
        )

    def test_stage_refuses_overwrite(self):
        output = self.stage()
        with self.assertRaises(STAGE.StageError):
            STAGE.stage_superset(self.store, output)

    def test_bluetooth_vendor_parsing(self):
        self.assertEqual(STAGE.parse_bluetooth_vendor(BLUETOOTH_C0_BIN), "u")
        self.assertIsNone(
            STAGE.parse_bluetooth_vendor("BCM4388C0_Tokara_OS_1.bin")
        )
        self.assertIsNone(
            STAGE.parse_bluetooth_vendor(
                "BCM4388C0_USI_AMKOR_Tokara_OS_1.bin"
            )
        )

    def test_resolve_emits_validator_clean_package(self):
        superset = self.stage()
        capture = self.root / "capture"
        build_capture(capture)
        package = self.root / "package"
        manifest_path = STAGE.resolve_package(
            superset,
            write_otp(self.root / "otp.json"),
            capture,
            package,
        )
        data = VALIDATOR.load_manifest(manifest_path)
        verified = VALIDATOR.validate_files(data, package)
        roles = {role for role, _, _ in verified}
        self.assertIn("wifi_firmware", roles)
        self.assertIn("wifi_signature", roles)
        self.assertIn("bluetooth_ptb", roles)
        by_role = {
            entry["role"]: entry for entry in data["files"]
        }
        self.assertEqual(
            by_role["wifi_nvram"]["source_name"],
            "P-tokara-X3_M-WLMT_V-u__m-4.3.txt",
        )
        self.assertEqual(
            by_role["wifi_firmware"]["source_name"], "tokara.trx"
        )
        self.assertEqual(data["capture_provenance"]["machine"], MACHINE)
        self.assertEqual(
            data["capture_provenance"]["otp_manifest_sha256"],
            STAGE._sha256(self.root / "otp.json"),
        )

    def test_resolve_prefers_antenna_nvram_and_falls_back(self):
        superset = self.stage()
        manifest = STAGE.load_superset(superset)
        selected = STAGE.select_pinned_files(manifest, dict(OTP))
        self.assertEqual(
            selected["wifi_nvram"]["source_name"],
            "P-tokara-X3_M-WLMT_V-u__m-4.3.txt",
        )
        fallback = STAGE.select_pinned_files(
            manifest, dict(OTP, antenna_sku="X9")
        )
        self.assertEqual(
            fallback["wifi_nvram"]["source_name"],
            "P-tokara_M-WLMT_V-u__m-4.3.txt",
        )

    def test_resolve_fails_closed_for_b0_bluetooth(self):
        superset = self.stage()
        manifest = STAGE.load_superset(superset)
        with self.assertRaises(STAGE.StageError) as raised:
            STAGE.select_pinned_files(
                manifest, dict(OTP, bluetooth_stepping="B0")
            )
        self.assertIn(".ptb", str(raised.exception))

    def test_resolve_fails_closed_for_unknown_family(self):
        superset = self.stage()
        manifest = STAGE.load_superset(superset)
        with self.assertRaises(STAGE.StageError) as raised:
            STAGE.select_pinned_files(
                manifest, dict(OTP, wifi_chip_revision="D0")
            )
        self.assertIn("C-4388__s-D0", str(raised.exception))

    def test_resolve_fails_closed_for_unknown_bt_vendor(self):
        superset = self.stage()
        manifest = STAGE.load_superset(superset)
        with self.assertRaises(STAGE.StageError):
            STAGE.select_pinned_files(
                manifest, dict(OTP, bluetooth_vendor="z")
            )

    def test_resolve_fails_closed_on_wrong_nvram_version(self):
        superset = self.stage()
        manifest = STAGE.load_superset(superset)
        with self.assertRaises(STAGE.StageError):
            STAGE.select_pinned_files(
                manifest, dict(OTP, wifi_version="9.9")
            )

    def test_resolve_detects_superset_drift(self):
        superset = self.stage()
        capture = self.root / "capture"
        build_capture(capture)
        drifted = superset / "wifi" / "C-4388__s-C0" / "tokara.trx"
        drifted.write_bytes(b"tampered")
        with self.assertRaises(STAGE.StageError) as raised:
            STAGE.resolve_package(
                superset,
                write_otp(self.root / "otp.json"),
                capture,
                self.root / "package",
            )
        self.assertIn("drifted", str(raised.exception))

    def test_resolve_requires_capture_blobs(self):
        superset = self.stage()
        capture = self.root / "capture"
        build_capture(capture)
        (capture / "wifi-calibration-msf.bin").unlink()
        with self.assertRaises(STAGE.StageError) as raised:
            STAGE.resolve_package(
                superset,
                write_otp(self.root / "otp.json"),
                capture,
                self.root / "package",
            )
        self.assertIn("wifi-calibration-msf.bin", str(raised.exception))

    def test_resolve_rejects_wrong_otp_machine(self):
        superset = self.stage()
        capture = self.root / "capture"
        build_capture(capture)
        otp_path = write_otp(self.root / "otp.json")
        data = json.loads(otp_path.read_text(encoding="utf-8"))
        data["machine"]["board_id"] = 5
        otp_path.write_text(json.dumps(data), encoding="utf-8")
        with self.assertRaisesRegex(STAGE.StageError, "exact measured J414s"):
            STAGE.resolve_package(
                superset, otp_path, capture, self.root / "package"
            )

    def test_resolve_rejects_wrong_capture_machine(self):
        superset = self.stage()
        capture = self.root / "capture"
        build_capture(capture)
        manifest_path = capture / "capture.json"
        data = json.loads(manifest_path.read_text(encoding="utf-8"))
        data["machine"]["compatible"] = ["apple,j414s"]
        manifest_path.write_text(json.dumps(data), encoding="utf-8")
        with self.assertRaisesRegex(STAGE.StageError, "exact measured J414s"):
            STAGE.resolve_package(
                superset,
                write_otp(self.root / "otp.json"),
                capture,
                self.root / "package",
            )

    def test_resolve_rejects_capture_hash_drift(self):
        superset = self.stage()
        capture = self.root / "capture"
        build_capture(capture)
        (capture / "wifi-calibration-msf.bin").write_bytes(b"tampered")
        with self.assertRaisesRegex(STAGE.StageError, "drifted"):
            STAGE.resolve_package(
                superset,
                write_otp(self.root / "otp.json"),
                capture,
                self.root / "package",
            )


if __name__ == "__main__":
    unittest.main()
