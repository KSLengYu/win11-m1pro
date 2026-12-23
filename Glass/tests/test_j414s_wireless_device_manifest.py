# SPDX-License-Identifier: MIT
"""Contracts for the J414s BCM4388 DEVICE-facing firmware manifest.

MEASURED 2026-07-31, and the reason this file exists: AppleBcmWifi reached
`if (!Context->ManifestLoaded)` in AppleBcmWifiEvtPrepareHardwarePhysical and
returned STATUS_DEVICE_CONFIGURATION_ERROR (0xC0000182) -- the code 10 Device
Manager reported -- because nothing had ever set the device key's
"ManifestPath". Two independent defects were behind that:

  1. drivers/AppleBcmWifi/AppleBcmWifi.inx set SyntheticTransport, MSISupported,
     MessageNumberLimit and DevicePolicy but never ManifestPath, and the driver
     treats an absent value as the non-failing "no package staged yet" state.

  2. tools/stage-j414s-wireless-firmware.py `resolve` writes each file entry's
     "path" as a BARE FILENAME, because the offline validator resolves paths
     under the package root. AppleBcmWifi hands that same string straight to
     ZwCreateFile via AppleBcmWifiOpenBlobPath() with no base directory and no
     DOS-to-NT translation, so a bare name cannot open even once ManifestPath
     points somewhere real.

tools/make-j414s-wireless-device-manifest.py bridges (2), and this suite proves
its output against the ACTUAL in-kernel parser -- it compiles
AppleBcmWifiCore.c together with the tests/AppleBcmWifiManifestCheck.c harness
and feeds the generated JSON to AppleBcmWifiManifestParse(). A Python
re-implementation of the C validator would be a second source of truth that can
drift; the C code is used as the oracle instead.

Style follows tests/test_apple_bcm_wireless_pair_package.py.
"""

import hashlib
import json
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
GENERATOR = ROOT / "tools/make-j414s-wireless-device-manifest.py"
WIFI_DIR = ROOT / "drivers/AppleBcmWifi"
INX = WIFI_DIR / "AppleBcmWifi.inx"
CHECK_SOURCE = WIFI_DIR / "tests/AppleBcmWifiManifestCheck.c"
CORE_SOURCE = WIFI_DIR / "AppleBcmWifiCore.c"

# The exact identity the C parser pins (AppleBcmWifiManifestParse) and the
# selector set the OTP capture produces. Antenna X3 is what the already-captured
# ADT reports for this unit.
OTP = {
    "wifi_chip_revision": "C0",
    "wifi_module": "WLMT",
    "wifi_vendor": "u",
    "wifi_version": "4.3",
    "antenna_sku": "X3",
    "bluetooth_stepping": "c0",
    "bluetooth_vendor": "u",
}
ROLE_FILENAMES = {
    "wifi_firmware": "tokara.trx",
    "wifi_nvram": "P-tokara-X3_M-WLMT_V-u__m-4.3.txt",
    "wifi_clm": "tokara.clmb",
    "wifi_txcap": "tokara.txcb",
    "wifi_calibration_msf": "wifi-calibration-msf.bin",
    "bluetooth_firmware": "BCM4388C0_FinalV3_Tokara_USI_K_R.bin",
    "bluetooth_ptb": "BCM4388C0_FinalV3_Tokara_USI_K_R.ptb",
    "bluetooth_taurus_bf_calibration": "bluetooth-taurus-calibration-bf.bin",
    "bluetooth_taurus_calibration": "bluetooth-taurus-calibration.bin",
}
DEFAULT_DEVICE_ROOT = r"\??\C:\NTASI\wireless"


def read(path: pathlib.Path) -> str:
    return path.read_text(encoding="utf-8", errors="replace")


def make_package(root: pathlib.Path) -> pathlib.Path:
    """Build a package directory shaped exactly like `resolve` emits one."""
    package = root / "package"
    package.mkdir(parents=True)
    files = []
    for role, name in ROLE_FILENAMES.items():
        payload = f"payload for {role}\n".encode()
        (package / name).write_bytes(payload)
        files.append(
            {
                "role": role,
                "path": name,
                "source_name": name,
                "sha256": hashlib.sha256(payload).hexdigest(),
            }
        )
    manifest = {
        "schema_version": 2,
        "machine": {
            "target": "J414s",
            "compatible": "apple,j414s",
            "board_type": "apple,tokara",
        },
        "pci": {
            "wifi": "14e4:4434",
            "bluetooth": "14e4:5f72",
            "chip": "BCM4388",
        },
        "otp": dict(OTP),
        "firmware_source": {
            "wifi_family": "C-4388__s-C0",
            "superset_store": "/usr/share/firmware",
        },
        "capture_provenance": {"adt_captured_at": "2026-07-29T14:27:00+02:00"},
        "files": files,
    }
    (package / "manifest.json").write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
    )
    return package


def run_generator(package: pathlib.Path, output: pathlib.Path, *extra: str):
    return subprocess.run(
        [
            "python3",
            str(GENERATOR),
            "--package",
            str(package),
            "--output",
            str(output),
            *extra,
        ],
        capture_output=True,
        text=True,
        check=False,
    )


class GeneratorContractTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = pathlib.Path(tempfile.mkdtemp(prefix="j414s-devmanifest-"))
        self.addCleanup(shutil.rmtree, self.tmp, True)
        self.package = make_package(self.tmp)

    def test_generator_emits_nt_paths_for_every_role(self) -> None:
        output = self.tmp / "stage"
        result = run_generator(self.package, output)
        self.assertEqual(result.returncode, 0, result.stderr)
        manifest = json.loads(read(output / "blobs/manifest.json"))
        by_role = {entry["role"]: entry for entry in manifest["files"]}
        self.assertEqual(set(by_role), set(ROLE_FILENAMES))
        for role, name in ROLE_FILENAMES.items():
            # The exact string AppleBcmWifiOpenBlobPath hands to ZwCreateFile.
            self.assertEqual(
                by_role[role]["path"], DEFAULT_DEVICE_ROOT + "\\" + name
            )
            self.assertTrue((output / "blobs" / name).is_file())

    def test_generated_manifest_is_accepted_by_the_real_kernel_parser(self) -> None:
        output = self.tmp / "stage"
        self.assertEqual(run_generator(self.package, output).returncode, 0)

        binary = self.tmp / "manifestcheck"
        build = subprocess.run(
            [
                "cc",
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Wpedantic",
                "-Wconversion",
                "-Werror",
                "-I",
                str(WIFI_DIR),
                str(CORE_SOURCE),
                str(CHECK_SOURCE),
                "-o",
                str(binary),
            ],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(build.returncode, 0, build.stderr)

        checked = subprocess.run(
            [str(binary), str(output / "blobs/manifest.json")],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(
            checked.returncode, 0,
            f"AppleBcmWifiManifestParse rejected the generated manifest: "
            f"{checked.stdout}{checked.stderr}",
        )
        self.assertIn("ACCEPTED", checked.stdout)
        # The parser must round-trip the NT path, not a truncated prefix: this
        # is the field the driver opens.
        self.assertIn(
            "PATH wifi_firmware " + DEFAULT_DEVICE_ROOT + "\\tokara.trx",
            checked.stdout,
        )
        self.assertIn("OTP C0 WLMT u 4.3", checked.stdout)

    def test_hash_drift_in_the_package_is_refused(self) -> None:
        (self.package / "tokara.trx").write_bytes(b"tampered\n")
        result = run_generator(self.package, self.tmp / "stage")
        self.assertEqual(result.returncode, 2)
        self.assertIn("SHA-256 drifted", result.stderr)
        self.assertFalse((self.tmp / "stage").exists())

    def test_a_missing_required_role_is_refused(self) -> None:
        manifest = json.loads(read(self.package / "manifest.json"))
        manifest["files"] = [
            entry for entry in manifest["files"] if entry["role"] != "wifi_clm"
        ]
        (self.package / "manifest.json").write_text(
            json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
        )
        result = run_generator(self.package, self.tmp / "stage")
        self.assertEqual(result.returncode, 2)
        self.assertIn("wifi_clm", result.stderr)

    def test_a_non_nt_device_root_is_refused(self) -> None:
        # A Win32 root would produce paths ZwCreateFile cannot open; the failure
        # must happen here, not silently on hardware.
        result = run_generator(
            self.package, self.tmp / "stage", "--device-root", r"C:\NTASI\wireless"
        )
        self.assertEqual(result.returncode, 2)
        self.assertIn("NT object-manager path", result.stderr)

    def test_install_script_is_crlf_and_avoids_findstr(self) -> None:
        output = self.tmp / "stage"
        self.assertEqual(run_generator(self.package, output).returncode, 0)
        data = (output / "ntasi-wireless-firmware-install.cmd").read_bytes()
        self.assertTrue(data.endswith(b"\r\n"))
        for number, line in enumerate(data.split(b"\n")[:-1], 1):
            self.assertTrue(
                line.endswith(b"\r"), f"line {number} is not CRLF-terminated"
            )
        # WinPE has no findstr and its silent absence has produced false passes
        # in this project before; the script must not depend on it.
        self.assertNotIn(b"findstr", data.lower())

    def test_provenance_records_the_source_package(self) -> None:
        output = self.tmp / "stage"
        self.assertEqual(run_generator(self.package, output).returncode, 0)
        provenance = json.loads(read(output / "provenance.json"))
        self.assertEqual(provenance["device_root"], DEFAULT_DEVICE_ROOT)
        self.assertEqual(provenance["package_otp"], OTP)
        self.assertEqual(len(provenance["staged_files"]), len(ROLE_FILENAMES))


class InfContractTests(unittest.TestCase):
    def test_inf_sets_manifest_path_on_the_physical_device_key(self) -> None:
        inx = read(INX)
        # PLUGPLAY_REGKEY_DEVICE is what an HKR in an .HW section writes, and it
        # is the key AppleBcmWifiOpenManifestPathString opens.
        self.assertIn(
            'HKR,,"ManifestPath",0x00000000,"\\??\\C:\\NTASI\\wireless\\manifest.json"',
            inx,
        )
        self.assertIn("Device_FirmwarePolicy", inx)

    def test_manifest_path_is_only_on_the_physical_install(self) -> None:
        inx = read(INX)
        physical = inx.split("[Physical_Install.NT.HW]", 1)[1].split("[", 1)[0]
        synthetic = inx.split("[Synthetic_Install.NT.HW]", 1)[1].split("[", 1)[0]
        self.assertIn("Device_FirmwarePolicy", physical)
        # The synthetic transport never downloads firmware; giving it a manifest
        # would make a QEMU run depend on Apple firmware bytes.
        self.assertNotIn("Device_FirmwarePolicy", synthetic)

    def test_inf_and_generator_agree_on_the_manifest_location(self) -> None:
        generator = read(GENERATOR)
        self.assertIn(r'INF_MANIFEST_PATH = r"\??\C:\NTASI\wireless\manifest.json"',
                      generator)
        self.assertIn(r'DEFAULT_DEVICE_ROOT = r"\??\C:\NTASI\wireless"', generator)


if __name__ == "__main__":
    unittest.main()
