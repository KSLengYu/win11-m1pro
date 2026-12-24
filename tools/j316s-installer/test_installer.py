#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import importlib.util
import json
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("j316s_install", HERE / "j316s-install.py")
assert SPEC and SPEC.loader
MOD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MOD)

GIB = 1024 * 1024 * 1024


def _mock_disk(apfs_gib=200, min_gib=80, rec_min_gib=100):
    return {
        "phys_disk": "disk0",
        "total_bytes": 500 * GIB,
        "main_apfs_id": "disk0s2",
        "main_apfs_bytes": apfs_gib * GIB,
        "min_bytes": min_gib * GIB,
        "rec_min_bytes": rec_min_gib * GIB,
        "partitions": [],
    }


def _populate_mock_bundle(root: Path, manifest, include_optional=False, drop_driver=None):
    for tier in manifest["tiers"]:
        if tier.get("optional") and not include_optional:
            continue
        for drv in tier["drivers"]:
            if drv == drop_driver:
                continue
            d = root / drv
            d.mkdir(parents=True, exist_ok=True)
            if drv == "HalExtAppleInterruptController":
                (d / f"{drv}.dll").write_bytes(b"mz")
            else:
                (d / f"{drv}.inf").write_text("[Version]\n", encoding="utf-8")
                (d / f"{drv}.sys").write_bytes(b"mz")
                (d / f"{drv}.cat").write_bytes(b"cat")


class J316sInstallerTests(unittest.TestCase):
    def setUp(self):
        self.manifest = MOD.load_manifest(HERE / "manifest.j316s.json")

    def test_manifest_integrity(self):
        self.assertEqual(self.manifest["schema"], "aurora.installer.j316s.v1")
        self.assertEqual(self.manifest["target"]["model"], "MacBookPro18,1")
        self.assertEqual(self.manifest["target"]["soc"], "T6000")
        tiers = {t["name"]: t["drivers"] for t in self.manifest["tiers"]}
        self.assertIn("AppleAgxWddm", tiers["boot-critical"])
        self.assertIn("AppleSmcBattery", tiers["boot-critical"])
        self.assertIn("AppleTypeC", tiers["peripherals"])
        self.assertIn("AppleDisplayExt", tiers["peripherals"])

    def test_partition_plan_valid(self):
        plan, errs = MOD.compute_partition_plan(_mock_disk(200, 80, 100), self.manifest, "MacBookPro18,1")
        self.assertEqual(errs, [])
        self.assertIsNotNone(plan)
        assert plan is not None
        self.assertGreaterEqual(plan["windows_bytes"], 32 * GIB)
        self.assertEqual(plan["winesp_mib"], 512)
        self.assertEqual(plan["winsrc_mib"], 9216)

    def test_partition_plan_rejects_wrong_model(self):
        plan, errs = MOD.compute_partition_plan(_mock_disk(), self.manifest, "MacBookPro18,2")
        self.assertIsNone(plan)
        self.assertTrue(any("model" in e.lower() for e in errs))

    def test_partition_plan_rejects_below_recommended_min(self):
        plan, errs = MOD.compute_partition_plan(_mock_disk(120, 60, 100), self.manifest, "MacBookPro18,1")
        self.assertIsNone(plan)
        self.assertTrue(any("recommended min" in e.lower() for e in errs))

    def test_partition_plan_rejects_hard_min_margin(self):
        plan, errs = MOD.compute_partition_plan(_mock_disk(120, 70, 70), self.manifest, "MacBookPro18,1")
        self.assertIsNone(plan)
        self.assertTrue(any("margin" in e.lower() for e in errs))

    def test_partition_plan_rejects_small_windows(self):
        plan, errs = MOD.compute_partition_plan(
            _mock_disk(200, 80, 100), self.manifest, "MacBookPro18,1", windows_total_mb=30000
        )
        self.assertIsNone(plan)
        self.assertTrue(any("32 gib" in e.lower() for e in errs))

    def test_verify_bundle_complete(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td) / "drivers"
            _populate_mock_bundle(root, self.manifest)
            res = MOD.verify_driver_bundle(root, self.manifest)
            self.assertTrue(res["ok"], res["errors"])

    def test_verify_bundle_missing_boot_critical(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td) / "drivers"
            _populate_mock_bundle(root, self.manifest, drop_driver="AppleAgxWddm")
            res = MOD.verify_driver_bundle(root, self.manifest)
            self.assertFalse(res["ok"])
            self.assertTrue(any("AppleAgxWddm" in e for e in res["errors"]))

    def test_verify_bundle_rejects_pfx_leak(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td) / "drivers"
            _populate_mock_bundle(root, self.manifest)
            (root / "secret.pfx").write_bytes(b"pfx")
            res = MOD.verify_driver_bundle(root, self.manifest)
            self.assertFalse(res["ok"])
            self.assertTrue(any("secret.pfx" in e for e in res["errors"]))

    def test_generate_postboot_script(self):
        ps1 = MOD.render_postboot_ps1(self.manifest)
        self.assertIn("testsigning", ps1)
        self.assertIn("pnputil", ps1)
        self.assertIn("NtasiSdHostDartMode", ps1)
        self.assertIn("MicGainShift", ps1)
        self.assertIn("EnableBrightnessV1", ps1)
        self.assertIn("AppleSmcBattery", ps1)


if __name__ == "__main__":
    unittest.main()
