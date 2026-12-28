#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import hashlib
import importlib.util
import json
import plistlib
import struct
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

SPEC = importlib.util.spec_from_file_location("j316s_install", HERE / "j316s-install.py")
assert SPEC and SPEC.loader
MOD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MOD)

import firmware_extract  # noqa: E402
import recovery_stage  # noqa: E402
import uninstall  # noqa: E402

GIB = 1024 * 1024 * 1024
MIB = 1024 * 1024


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


def _populate_mock_bundle(root: Path, manifest, include_optional=False, drop_driver=None, coinstall_apo=False):
    sys_only = set(manifest.get("sys_only_drivers", ["HalExtAppleInterruptController", "AppleTso", "AppleCpuFreqPep"]))
    for tier in manifest["tiers"]:
        if tier.get("optional") and not include_optional:
            continue
        for drv in tier["drivers"]:
            if drv == drop_driver:
                continue
            if drv == "AppleAopMicApo" and coinstall_apo:
                d = root / "AppleAopAudio"
                d.mkdir(parents=True, exist_ok=True)
                (d / "AppleAopMicApo.dll").write_bytes(b"mz")
                continue
            d = root / drv
            d.mkdir(parents=True, exist_ok=True)
            if drv == "HalExtAppleInterruptController":
                (d / f"{drv}.dll").write_bytes(b"mz")
            elif drv in sys_only:
                (d / f"{drv}.sys").write_bytes(b"mz")
            else:
                (d / f"{drv}.inf").write_text("[Version]\n", encoding="utf-8")
                (d / f"{drv}.sys").write_bytes(b"mz")
                (d / f"{drv}.cat").write_bytes(b"cat")


def _make_fake_stage1_macho(with_boot_exec: bool = False) -> bytes:
    """Build a minimal valid MH_FILESET 64-bit Mach-O header for unit tests."""
    segs = [
        (b"__TEXT", 0x1000, 0x4000, 0, 0x4000),
        (b"__TEXT_EXEC", 0x5000, 0x4000, 0x4000, 0x4000),
    ]
    if with_boot_exec:
        segs.append((b"__TEXT_BOOT_EXEC", 0x9000, 0x4000, 0x8000, 0x4000))
    cmds = b""
    for name, vm, vmsz, foff, fsz in segs:
        cmds += struct.pack("<II16sQQQQIIII", 0x19, 72, name.ljust(16, b"\x00"), vm, vmsz, foff, fsz, 5, 5, 0, 0)
    hdr = struct.pack("<8I", 0xFEEDFACF, 0x0100000C, 0, 12, len(segs), len(cmds), 0, 0)
    return hdr + cmds + b"\x00" * 16


def _mock_uninstall_inventory(extra_parts=None, full_macos_stub=False):
    parts = [
        {"id": "disk0s1", "content": "Apple_APFS_ISC", "size": 524 * MIB, "uuid": "UUID-ISC", "name": "", "apfs_container": "disk3", "is_root_container": False, "volumes": []},
        {"id": "disk0s2", "content": "Apple_APFS", "size": 439 * GIB, "uuid": "UUID-MAIN", "name": "", "apfs_container": "disk4", "is_root_container": True, "volumes": [{"name": "Macintosh HD", "roles": ["System"]}]},
        {"id": "disk0s3", "content": "Apple_APFS", "size": int(2.5 * GIB), "uuid": "UUID-STUB", "name": "", "apfs_container": "disk2", "is_root_container": False, "is_stub_candidate": not full_macos_stub, "is_full_macos": full_macos_stub, "stub_reason": "found stub marker Finish Installation.app" if not full_macos_stub else "contains full macOS", "volumes": [{"name": "Choose an OS to install:", "roles": ["System"]}]},
        {"id": "disk0s4", "content": "EFI", "size": 535 * MIB, "uuid": "UUID-ESP", "name": "WINESP", "apfs_container": "", "is_root_container": False, "has_aurora_esp": True, "volumes": []},
        {"id": "disk0s5", "content": "Microsoft Basic Data", "size": 51 * GIB, "uuid": "UUID-WIN", "name": "WINDOWS", "apfs_container": "", "is_root_container": False, "volumes": []},
        {"id": "disk0s6", "content": "Apple_APFS_Recovery", "size": 5 * GIB, "uuid": "UUID-REC", "name": "", "apfs_container": "disk1", "is_root_container": False, "volumes": []},
    ]
    if extra_parts:
        parts = extra_parts
    return {
        "phys_disk": "disk0",
        "root_container": "disk4",
        "root_volume_name": "Macintosh HD",
        "root_volume_uuid": "UUID-ROOTVOL",
        "current_boot_device": "/dev/disk2s2",
        "partitions": parts,
    }


class J316sInstallerTests(unittest.TestCase):
    def setUp(self):
        self.manifest = MOD.load_manifest(HERE / "manifest.j316s.json")

    def test_manifest_integrity(self):
        self.assertEqual(self.manifest["schema"], "aurora.installer.j316s.v1")
        self.assertEqual(self.manifest["target"]["model"], "MacBookPro18,1")
        self.assertEqual(self.manifest["target"]["soc"], "T6000")
        tiers = {t["name"]: t["drivers"] for t in self.manifest["tiers"]}
        self.assertIn("AppleAgxWddm", tiers["boot-critical"])
        self.assertIn("AppleDisplay", tiers["boot-critical"])
        self.assertIn("AppleSmcBattery", tiers["boot-critical"])
        self.assertIn("AppleTypeC", tiers["peripherals"])
        self.assertIn("AppleDisplayExt", tiers["peripherals"])
        self.assertIn("AppleDpAudio", tiers["peripherals"])
        self.assertIn("AppleAne", tiers["peripherals"])
        self.assertIn("AppleIsp", tiers["peripherals"])
        self.assertIn("AppleNvram", tiers["peripherals"])
        self.assertEqual(self.manifest["stage2_flags"], ["--touchid", "--winsleep"])
        self.assertEqual(self.manifest["expected_versions"]["AppleIsp"], "0.3.22.1")
        self.assertEqual(self.manifest["expected_versions"]["AppleAne"], "0.2.10.1")
        self.assertEqual(self.manifest["expected_versions"]["AppleNvram"], "0.2.0.1")
        self.assertEqual(self.manifest["expected_versions"]["AppleDisplayExt"], "0.1.50.0")
        self.assertNotIn("AppleDisplayExtIdd", self.manifest["expected_versions"])
        self.assertIn("AppleDisplayExtIdd", tiers["optional"])
        self.assertEqual(self.manifest["expected_versions"]["AppleDpAudio"], "0.1.3.0")
        self.assertIn("aurora-auto-light.exe", self.manifest["optional_tools"])
        self.assertIn("AuroraVideoEncMft.dll", self.manifest["optional_tools"])
        self.assertIn("obs-aurora-ave.dll", self.manifest["optional_tools"])
        self.assertIn("AppleAvd", self.manifest["non_pnp_kernel_services"])
        self.assertIn("AppleAve", self.manifest["non_pnp_kernel_services"])
        self.assertEqual([m["name"] for m in self.manifest["mft_dlls"]], ["AuroraVideoEncMft.dll", "AuroraVideoDecMft.dll"])
        dec_mft = next(m for m in self.manifest["mft_dlls"] if m["name"] == "AuroraVideoDecMft.dll")
        self.assertEqual(
            dec_mft["clsids"],
            [
                "{A5D81420-4832-4634-8001-4155524F5241}",
                "{A5D81420-4845-5643-8002-4155524F5241}",
                "{A5D81420-5650-3930-8003-4155524F5241}",
            ],
        )
        self.assertIn("avd-hevc-dec.exe", self.manifest["optional_tools"])
        self.assertIn("avd-vp9-dec.exe", self.manifest["optional_tools"])
        mic_reg = next(r for r in self.manifest["registry_settings"] if r["name"] == "MicGainShift")
        self.assertTrue(mic_reg.get("optional"))
        self.assertIn("AppleSdHost", self.manifest["offline_pnp_drivers"])
        self.assertIn("AppleDisplay", self.manifest["postboot_drivers"])
        self.assertIn("oem20.inf", self.manifest["protected_windows_paths"])

    def test_no_bcm_common_and_sys_only_drivers(self):
        for tier in self.manifest["tiers"]:
            self.assertNotIn("AppleBcmCommon", tier["drivers"])
        self.assertNotIn("AppleBcmCommon", self.manifest["postboot_drivers"])
        self.assertNotIn("AppleCpuFreqPep", self.manifest["postboot_drivers"])
        target_json = json.loads((HERE.parent.parent / "Glass/targets/j316s/target.json").read_text(encoding="utf-8"))
        self.assertNotIn("AppleBcmCommon", target_json["baseline_drivers"])
        self.assertEqual(
            set(self.manifest["sys_only_drivers"]),
            {"HalExtAppleInterruptController", "AppleTso", "AppleCpuFreqPep"},
        )
        ps = MOD.render_postboot_ps1(self.manifest)
        self.assertNotIn("AppleBcmCommon", ps)
        self.assertNotIn("Install-DriverByName 'AppleTso'", ps)
        self.assertNotIn("Install-DriverByName 'AppleCpuFreqPep'", ps)
        self.assertIn("AuroraVideoDecMft.dll", ps)

    def test_verify_bundle_sys_only_drivers(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td) / "drivers"
            _populate_mock_bundle(root, self.manifest)
            # Confirm AppleTso / AppleCpuFreqPep pass with .sys only (no .inf/.cat)
            self.assertFalse((root / "AppleTso" / "AppleTso.inf").exists())
            self.assertFalse((root / "AppleCpuFreqPep" / "AppleCpuFreqPep.inf").exists())
            res = MOD.verify_driver_bundle(root, self.manifest)
            self.assertTrue(res["ok"], res["errors"])
        for missing in ("AppleTso", "AppleCpuFreqPep"):
            with tempfile.TemporaryDirectory() as td:
                root = Path(td) / "drivers"
                _populate_mock_bundle(root, self.manifest, drop_driver=missing)
                res = MOD.verify_driver_bundle(root, self.manifest)
                self.assertFalse(res["ok"])
                self.assertTrue(any(missing in e for e in res["errors"]))

    def test_audit_optional_registry_default_and_mismatch(self):
        snap = {
            "testsigning": True,
            "non_ok_devices": [],
            "drivers": dict(self.manifest["expected_versions"]),
            "registry": {
                f"{r['path']}\\{r['name']}": r["value"]
                for r in self.manifest["registry_settings"]
                if r["name"] != "MicGainShift"
            },
            "calibration_files": {},
            "kernel_services": {
                svc: {"exists": True, "status": "Running", "start_type": "Automatic"}
                for svc in self.manifest["non_pnp_kernel_services"]
            },
            "mft_dlls": {
                m["name"]: {"exists": True, "registered": True}
                for m in self.manifest["mft_dlls"]
            },
            "mesa_state_exists": True,
        }
        res = MOD.audit_windows_snapshot(snap, self.manifest)
        self.assertTrue(res["ok"], res["errors"])
        self.assertEqual(res["warnings"], [])
        self.assertTrue(any("MicGainShift" in n for n in res["notes"]))

        mic_reg = next(r for r in self.manifest["registry_settings"] if r["name"] == "MicGainShift")
        snap["registry"][f"{mic_reg['path']}\\{mic_reg['name']}"] = 2
        bad = MOD.audit_windows_snapshot(snap, self.manifest)
        self.assertFalse(bad["ok"])
        self.assertTrue(any("MicGainShift" in e for e in bad["errors"]))

    def test_audit_kernel_services_and_mft_failures(self):
        base = {
            "testsigning": True,
            "non_ok_devices": [],
            "drivers": dict(self.manifest["expected_versions"]),
            "registry": {
                f"{r['path']}\\{r['name']}": r["value"]
                for r in self.manifest["registry_settings"]
            },
            "calibration_files": {},
            "kernel_services": {
                "AppleAvd": {"exists": True, "status": "Stopped", "start_type": "Automatic"},
            },
            "mft_dlls": {
                "AuroraVideoEncMft.dll": {"exists": True, "registered": False},
                "AuroraVideoDecMft.dll": {"exists": True, "registered": True},
            },
            "mesa_state_exists": True,
        }
        res = MOD.audit_windows_snapshot(base, self.manifest)
        self.assertFalse(res["ok"])
        self.assertTrue(any("AppleAvd" in e and "Stopped" in e for e in res["errors"]))
        self.assertTrue(any("AppleAve" in e and "not found" in e for e in res["errors"]))
        self.assertTrue(any("AuroraVideoEncMft.dll" in e and "not registered" in e for e in res["errors"]))

        base["mft_dlls"]["AuroraVideoEncMft.dll"] = {"exists": False, "registered": False}
        res2 = MOD.audit_windows_snapshot(base, self.manifest)
        self.assertTrue(any("AuroraVideoEncMft.dll" in e and "not found" in e for e in res2["errors"]))

    def test_audit_string_registry_setting(self):
        allow_reg = next(r for r in self.manifest["registry_settings"] if r["name"] == "AgxwFirstDrawAllowList")
        allow_key = f"{allow_reg['path']}\\{allow_reg['name']}"
        base = {
            "testsigning": True,
            "non_ok_devices": [],
            "drivers": dict(self.manifest["expected_versions"]),
            "registry": {
                f"{r['path']}\\{r['name']}": r["value"]
                for r in self.manifest["registry_settings"]
            },
            "calibration_files": {},
            "kernel_services": {
                svc: {"exists": True, "status": "Running", "start_type": "Automatic"}
                for svc in self.manifest["non_pnp_kernel_services"]
            },
            "mft_dlls": {
                m["name"]: {"exists": True, "registered": True}
                for m in self.manifest["mft_dlls"]
            },
            "mesa_state_exists": True,
        }
        res_exact = MOD.audit_windows_snapshot(base, self.manifest)
        self.assertTrue(res_exact["ok"], res_exact["errors"])
        base["registry"][allow_key] = "OBS64.EXE;Explorer.exe;msedge.exe"
        res_ci = MOD.audit_windows_snapshot(base, self.manifest)
        self.assertTrue(res_ci["ok"], res_ci["errors"])
        base["registry"][allow_key] = "obs64.exe"
        res_bad = MOD.audit_windows_snapshot(base, self.manifest)
        self.assertFalse(res_bad["ok"])
        self.assertTrue(any("AgxwFirstDrawAllowList" in e for e in res_bad["errors"]))
        base["registry"][allow_key] = "obs64.exe;explorer.exe;dwm.exe"
        res_forbid = MOD.audit_windows_snapshot(base, self.manifest)
        self.assertFalse(res_forbid["ok"])
        self.assertTrue(any("dwm.exe" in e for e in res_forbid["errors"]))

    def test_postboot_script_includes_media_services_and_mft(self):
        ps = MOD.render_postboot_ps1(self.manifest)
        self.assertIn("AppleAvd", ps)
        self.assertIn("AppleAve", ps)
        self.assertIn("sc.exe create $ks type= kernel start= auto", ps)
        self.assertIn("AuroraVideoEncMft.dll", ps)
        self.assertIn("regsvr32.exe /s", ps)
        self.assertIn("AuroraAutoLight", ps)
        self.assertIn("-Name 'AgxwFirstDrawAllowList' -PropertyType String -Value 'obs64.exe;explorer.exe'", ps)
        self.assertIn("IsNullOrWhiteSpace([string]$curReg)", ps)
        self.assertIn("IsNullOrWhiteSpace([string]$curAllow)", ps)

    def test_partition_plan_valid(self):
        plan, errs = MOD.compute_partition_plan(_mock_disk(200, 80, 100), self.manifest, "MacBookPro18,1")
        self.assertEqual(errs, [])
        self.assertIsNotNone(plan)
        assert plan is not None
        self.assertGreaterEqual(plan["windows_bytes"], 32 * GIB)
        self.assertEqual(plan["winesp_mib"], 512)
        self.assertEqual(plan["winsrc_mib"], 9216)

    def test_partition_plan_standalone_winpe_expands_esp(self):
        plan, errs = MOD.compute_partition_plan(
            _mock_disk(200, 80, 100),
            self.manifest,
            "MacBookPro18,1",
            standalone_winpe=True,
            boot_wim_bytes=600 * MIB,
        )
        self.assertEqual(errs, [])
        assert plan is not None
        self.assertEqual(plan["winesp_mib"], 1024)

        big_plan, big_errs = MOD.compute_partition_plan(
            _mock_disk(200, 80, 100),
            self.manifest,
            "MacBookPro18,1",
            standalone_winpe=True,
            boot_wim_bytes=950 * MIB,
        )
        self.assertEqual(big_errs, [])
        assert big_plan is not None
        self.assertEqual(big_plan["winesp_mib"], 950 + 192)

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

    def test_verify_bundle_accepts_coinstalled_mic_apo(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td) / "drivers"
            _populate_mock_bundle(root, self.manifest, coinstall_apo=True)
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

    def test_verify_offline_bundle_detects_tamper_and_pfx(self):
        with tempfile.TemporaryDirectory() as td:
            b = Path(td) / "bundle"
            _populate_mock_bundle(b / "drivers", self.manifest)
            (b / "aura").mkdir(parents=True)
            (b / "mu").mkdir(parents=True)
            for name in ("aura-stage1.bin", "aura-stage1-boot.macho", "aura-windows-esp-stage2.bin"):
                (b / "aura" / name).write_bytes(b"aura-data")
            (b / "mu" / "MACBOOKPRO16LATE2021_EFI.fd").write_bytes(b"mu-fd")
            target_file = b / "mu" / "MACBOOKPRO16LATE2021_EFI.fd"
            bm = {
                "schema": "aurora.bundle.j316s.v1",
                "files": [
                    {
                        "path": "mu/MACBOOKPRO16LATE2021_EFI.fd",
                        "size": target_file.stat().st_size,
                        "sha256": hashlib.sha256(target_file.read_bytes()).hexdigest(),
                    }
                ],
            }
            (b / "bundle-manifest.json").write_text(json.dumps(bm), encoding="utf-8")
            self.assertTrue(MOD.verify_offline_bundle(b, self.manifest)["ok"])

            # Tamper SHA-256
            target_file.write_bytes(b"tampered")
            bad = MOD.verify_offline_bundle(b, self.manifest)
            self.assertFalse(bad["ok"])
            self.assertTrue(any("mismatch" in e.lower() for e in bad["errors"]))

            # Leak .pfx
            (b / "leak.pfx").write_bytes(b"secret")
            bad2 = MOD.verify_offline_bundle(b, self.manifest)
            self.assertFalse(bad2["ok"])
            self.assertTrue(any("leak.pfx" in e for e in bad2["errors"]))

    def test_generate_postboot_script_two_phase_and_safe(self):
        ps1 = MOD.render_postboot_ps1(self.manifest)
        for token in (
            "SetupComplete",
            "FirstLogon",
            "testsigning",
            "pnputil",
            "NtasiSdHostDartMode",
            "MicGainShift",
            "EnableBrightnessV1",
            "SenseUseRxb",
            "AppleSmcBattery",
            "InstallRootPdos",
            "isp_1921_01XX.dat",
            "aop-als-cal.bin",
            "aurora-bless.exe",
            "SpeakerGuardJ316s",
            "mic-dsp-ctl.exe",
            "NotchGuard",
            "fix-fonts.ps1",
            "smc-fan-ctl.exe",
            "j316s-brightness-ctl.ps1",
            "ROOT\\AURORA_ISP",
            "ROOT\\AURORA_NVRAM",
            "ROOT\\APPLEANE",
        ):
            self.assertIn(token, ps1)
        # Must never delete protected paths or rollback INF
        self.assertNotIn("Remove-Item -LiteralPath 'C:\\Windows\\ServiceState\\AppleMesaBio'", ps1)
        self.assertNotIn("Remove-Item -LiteralPath 'C:\\ProgramData\\Aurora\\AppleNvram'", ps1)
        self.assertNotIn("pnputil /delete-driver", ps1)
        # Speaker rendering must be gated by Running state
        self.assertIn("$svcObj.Status -eq 'Running'", ps1)

    def _passing_snapshot(self):
        return {
            "testsigning": True,
            "non_ok_devices": [],
            "drivers": dict(self.manifest["expected_versions"]),
            "registry": {
                f"{r['path']}\\{r['name']}": r["value"]
                for r in self.manifest["registry_settings"]
            },
            "calibration_files": {},
            "kernel_services": {
                svc: {"exists": True, "status": "Running", "start_type": "Automatic"}
                for svc in self.manifest["non_pnp_kernel_services"]
            },
            "mft_dlls": {
                m["name"]: {"exists": True, "registered": True}
                for m in self.manifest["mft_dlls"]
            },
            "mesa_state_exists": True,
        }

    def test_audit_windows_pass(self):
        res = MOD.audit_windows_snapshot(self._passing_snapshot(), self.manifest)
        self.assertTrue(res["ok"], res["errors"])
        self.assertTrue(any("isp_1921_01XX.dat" in n for n in res["notes"]))

    def test_audit_windows_version_mismatch(self):
        snap = self._passing_snapshot()
        snap["drivers"]["AppleIsp"] = "0.3.19.0"
        res = MOD.audit_windows_snapshot(snap, self.manifest)
        self.assertFalse(res["ok"])
        self.assertTrue(any("AppleIsp" in e for e in res["errors"]))

    def test_audit_windows_non_ok_device(self):
        snap = self._passing_snapshot()
        snap["non_ok_devices"] = [{"instance_id": "ROOT\\CAMERA\\0000", "status": "Error"}]
        res = MOD.audit_windows_snapshot(snap, self.manifest)
        self.assertFalse(res["ok"])
        self.assertTrue(any("ROOT\\CAMERA\\0000" in e for e in res["errors"]))

    def test_audit_windows_registry_mismatch(self):
        snap = self._passing_snapshot()
        snap["registry"]["HKLM:\\SYSTEM\\CurrentControlSet\\Services\\AppleSdHost\\Parameters\\NtasiSdHostDartMode"] = 0
        res = MOD.audit_windows_snapshot(snap, self.manifest)
        self.assertFalse(res["ok"])
        self.assertTrue(any("NtasiSdHostDartMode" in e for e in res["errors"]))

    def test_firmware_extract_full_mock(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            fw_root = root / "fw"
            wifi_dir = fw_root / "wifi" / "C-4387__s-C2"
            bt_dir = fw_root / "bluetooth"
            wifi_dir.mkdir(parents=True)
            bt_dir.mkdir(parents=True)
            (wifi_dir / "madagascar.trx").write_bytes(b"TRX" * 100)
            (wifi_dir / "madagascar.clmb").write_bytes(b"CLM" * 50)
            (wifi_dir / "madagascar.txcb").write_bytes(b"TXC" * 30)
            (wifi_dir / "P-madagascar-X3_M-TPHN_V-u__m-4.7.txt").write_bytes(b"nvram=1\n")
            (bt_dir / "BCM4387C2_23.5_PCIE_macOS_MadagascarES2_CLPC_3ANT_OS_USI_20251210.bin").write_bytes(b"BTBIN" * 20)
            (bt_dir / "BCM4387C2_DVT_PCIE_macOS_MadagascarES2_CLPC_3ANT_OS_USI_20210727.ptb").write_bytes(b"BTPTB" * 10)

            camerad = root / "appleh13camerad"
            isp_hdr = struct.pack(">8L", 0x19210106, 0, 0, 0, 0x01000000, 0x02000000, 0, 0x3C00000)
            isp_payload = isp_hdr + (b"\xAA" * (0xAD40 - len(isp_hdr)))
            camerad.write_bytes(b"\x00" * 0x1000 + isp_payload + b"\x00" * 0x1000)

            def mock_ioreg(args):
                joined = " ".join(args)
                if "-n wlan" in joined:
                    return [{
                        "module-instance": b"madagascar\x00",
                        "wifi-antenna-sku-info": b"\x01\x00\x00\x00\x00\x00\x00\x00X3\x00\x00\x00\x00\x00\x00",
                        "wifi-calibration-msf": b"BLOB\x01\x02\x03\x04",
                    }]
                if "-n bluetooth" in joined:
                    return [{
                        "bluetooth-taurus-calibration": b"BLOB\x11\x22\x33\x44",
                        "bluetooth-taurus-calibration-bf": b"BLOB\x55\x66\x77\x88",
                    }]
                if "AppleBCMWLANCore" in joined:
                    return [{
                        "ModuleDictionary": {
                            "ChipInfo": "s=C2",
                            "ModuleInfo": "M=TPHN m=4.7   V=u",
                        }
                    }]
                if "-n als" in joined:
                    return [{"IORegistryEntryChildren": [{"CalibrationData": b"\x01\x02" * 50}]}]
                return []

            out = root / "out"
            summary = firmware_extract.extract_all_firmware(
                out,
                firmware_root=fw_root,
                camerad_path=camerad,
                factory_dir=root / "nofactory",
                ioreg_fn=mock_ioreg,
                host_info={"model": "MacBookPro18,1", "macos_version": "26.6.2"},
            )
            self.assertEqual(summary["wireless"]["file_count"], 9)
            self.assertEqual(summary["isp_calibration"]["size"], 0xAD40)
            self.assertEqual(summary["als_calibration"]["size"], 100)
            wl_manifest = json.loads((out / "wireless" / "manifest.json").read_text(encoding="utf-8"))
            self.assertEqual(wl_manifest["schema_version"], 2)
            for f in wl_manifest["files"]:
                self.assertTrue(f["path"].startswith("\\??\\C:\\NTASI\\wireless\\"))

    def test_firmware_extract_fail_closed_on_missing_camerad(self):
        with tempfile.TemporaryDirectory() as td:
            with self.assertRaises(firmware_extract.ExtractError):
                firmware_extract.extract_isp_setfile(Path(td) / "out", camerad_path=Path(td) / "missing")

    def test_recovery_stage_dry_run_and_apply(self):
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            stub = root / "stub"
            stub.mkdir()
            (stub / "Finish Installation.app" / "Contents" / "Resources").mkdir(parents=True)
            app = root / "Aurora J316s 引导安装器.app"
            (app / "Contents" / "MacOS").mkdir(parents=True)
            (app / "Contents" / "MacOS" / "AuroraJ316sRecovery").write_bytes(b"bin")
            s1 = root / "stage1.macho"
            s1.write_bytes(_make_fake_stage1_macho(with_boot_exec=False))
            bad_s1 = root / "bad.macho"
            bad_s1.write_bytes(_make_fake_stage1_macho(with_boot_exec=True))

            with self.assertRaises(recovery_stage.RecoveryStageError):
                recovery_stage.validate_stage1_macho(bad_s1)

            ids = {
                "volumeName": "Choose an OS to install:",
                "systemUUID": "C75C1C45-8EF7-46C5-BB8F-8BD28D4F511B",
                "groupUUID": "66614A86-792C-4E08-847D-53AEE6026423",
                "prebootUUID": "11111111-2222-3333-4444-555555555555",
                "bootstrap": {
                    "mode": "source-volume-owner",
                    "sourceSystemUUID": "E33F7E30-881B-4AA3-83CC-03B2F4E9351C",
                    "sourceGroupUUID": "D1711C1A-7572-4E73-B6AA-3D577516B1B4",
                    "ownerUUIDs": ["AAAAAAAA-BBBB-CCCC-DDDD-EEEEEEEEEEEE"],
                },
            }
            plan = recovery_stage.stage_recovery_bundle(
                stub, app, s1, "BF6A42A0-7019-41BB-A297-0CCD3C9F109D",
                identities=ids, apply=True, set_boot=False,
            )
            self.assertTrue(plan["step2_shim_updated"])
            marker = plistlib.loads((stub / ".IAPhysicalMedia").read_bytes())
            self.assertEqual(marker["AppName"], "Aurora J316s 引导安装器.app")
            cfg = json.loads((stub / recovery_stage.RECOVERY_CONFIG_REL).read_text(encoding="utf-8"))
            self.assertEqual(cfg["schema"], "aurora.j316s.recovery.v1")
            self.assertEqual(cfg["bootMode"], "macho-standard")

    def test_uninstall_plan_valid_and_protections(self):
        plan, errs = uninstall.build_uninstall_plan(_mock_uninstall_inventory())
        self.assertEqual(errs, [])
        assert plan is not None
        self.assertEqual([x["id"] for x in plan["to_remove"]], ["disk0s3", "disk0s4", "disk0s5"])
        self.assertEqual([x["id"] for x in plan["protected"]], ["disk0s1", "disk0s2", "disk0s6"])
        # First command MUST be bless back to '/'
        self.assertEqual(plan["commands"][0], ["bless", "--setBoot", "--mount", "/"])
        # Last command MUST be resizeContainer disk0s2 0
        self.assertEqual(plan["commands"][-1], ["diskutil", "apfs", "resizeContainer", "disk0s2", "0"])

        # Refuse applying without confirmation phrase
        rc, logs = uninstall.execute_uninstall_plan(plan, apply=True, yes_i_understand=True, confirm_phrase="wrong")
        self.assertEqual(rc, 2)
        self.assertTrue(any("确认短语" in line for line in logs))

        # Refuse full secondary macOS container
        bad_plan, bad_errs = uninstall.build_uninstall_plan(_mock_uninstall_inventory(full_macos_stub=True))
        self.assertIsNone(bad_plan)
        self.assertTrue(len(bad_errs) > 0)


if __name__ == "__main__":
    unittest.main()
