#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The Bluetooth half of the device-manifest contract, with the C code as oracle.

MEASURED 2026-07-31, and the reason this file exists: AppleBcmBluetooth failed
to start on the J414s with STATUS_DEVICE_NOT_READY (0xC00000A3). The live
56-byte StartTelemetry record on the driver software key decoded as

    stage = 255 (failed), last_status = 0xC00000A3,
    OtpValid = 1, ManifestResolved = 0, FirmwareVerified = 0

-- so BAR0 was mapped, the hci_bcm4377 vendor config windows were programmed,
and the fuse array was read successfully (live stepping "c0", vendor "u",
exactly what the package was built from). Everything hardware-facing worked.
The failure was entirely in reading a JSON file.

TWO independent defects, both in the Bluetooth consumer only:

  1. AppleBcmBtParseManifest's bounded scanner refused ANY backslash inside a
     string value ("fails closed if one is present, since no field this scanner
     reads is expected to need one"). The manifest actually staged is the DEVICE
     form from tools/make-j414s-wireless-device-manifest.py, whose every
     per-role "path" is an absolute NT path written in JSON as
     "\\??\\C:\\NTASI\\wireless\\<name>". The first path it touched had an
     escape, so the whole manifest was rejected. AppleBcmWifi's parser decodes
     escapes (JsonParseString in AppleBcmWifiCore.c), which is exactly why the
     same bytes worked for Wi-Fi and not for Bluetooth.

  2. Even once parsed, AppleBcmBtVerifyManifestEntry concatenated
     FirmwarePackagePath with the entry path and NO separator, which produces
     "\\??\\C:\\NTASI\\wireless\\??\\C:\\NTASI\\wireless\\<name>" for the device
     form and "\\??\\C:\\NTASI\\wirelesstokara.trx" for the package form. It
     could not open either shape.

Nothing tested the Bluetooth parser against the file the generator emits --
tests/test_j414s_wireless_device_manifest.py does exactly that for Wi-Fi -- so
the disagreement between the two consumers of one file was invisible offline.
This suite closes that: it compiles AppleBcmBluetoothManifest.c together with
the drivers/AppleBcmBluetooth/tests/AppleBcmBluetoothManifestCheck.c harness and
feeds the generated JSON to the real AppleBcmBtParseManifestEx(). A Python
re-implementation of the C rules would be a second source of truth that drifts.

Style follows tests/test_j414s_wireless_device_manifest.py.
"""

import hashlib
import json
import pathlib
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
GENERATOR = ROOT / "tools/make-j414s-wireless-device-manifest.py"
BT_DIR = ROOT / "drivers/AppleBcmBluetooth"
CHECK_SOURCE = BT_DIR / "tests/AppleBcmBluetoothManifestCheck.c"
PARSER_SOURCE = BT_DIR / "AppleBcmBluetoothManifest.c"
DRIVER_SOURCE = BT_DIR / "AppleBcmBluetooth.c"
TELEMETRY_HEADER = BT_DIR / "AppleBcmBluetoothTelemetry.h"
# The manifest actually staged on the machine, when a build tree is present.
STAGED_MANIFEST = ROOT / "build/wireless/device-stage/blobs/manifest.json"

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
BLUETOOTH_ROLES = (
    "bluetooth_firmware",
    "bluetooth_ptb",
    "bluetooth_taurus_bf_calibration",
    "bluetooth_taurus_calibration",
)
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
        "firmware_source": {"wifi_family": "C-4388__s-C0"},
        "files": files,
    }
    (package / "manifest.json").write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
    )
    return package


class BluetoothManifestOracleTests(unittest.TestCase):
    """Everything here runs the REAL in-kernel parser, never a mirror of it."""

    @classmethod
    def setUpClass(cls) -> None:
        cls.tmpdir = pathlib.Path(tempfile.mkdtemp(prefix="j414s-bt-manifest-"))
        cls.binary = cls.tmpdir / "btmanifestcheck"
        build = subprocess.run(
            [
                "cc",
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Wpedantic",
                "-Wconversion",
                "-Werror",
                str(PARSER_SOURCE),
                str(CHECK_SOURCE),
                "-o",
                str(cls.binary),
            ],
            capture_output=True,
            text=True,
            check=False,
        )
        if build.returncode != 0:
            shutil.rmtree(cls.tmpdir, ignore_errors=True)
            raise AssertionError(
                "AppleBcmBluetoothManifestCheck did not build:\n" + build.stderr
            )

    @classmethod
    def tearDownClass(cls) -> None:
        shutil.rmtree(cls.tmpdir, ignore_errors=True)

    def check(self, manifest: pathlib.Path, *otp: str):
        return subprocess.run(
            [str(self.binary), str(manifest), *otp],
            capture_output=True,
            text=True,
            check=False,
        )

    def setUp(self) -> None:
        self.tmp = pathlib.Path(tempfile.mkdtemp(prefix="j414s-bt-case-"))
        self.addCleanup(shutil.rmtree, self.tmp, True)

    def generate(self) -> pathlib.Path:
        package = make_package(self.tmp)
        output = self.tmp / "stage"
        result = subprocess.run(
            [
                "python3",
                str(GENERATOR),
                "--package",
                str(package),
                "--output",
                str(output),
            ],
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        return output / "blobs/manifest.json"

    def test_generated_device_manifest_is_accepted_by_the_bluetooth_parser(self):
        """The exact regression: the generator's output used to be rejected."""
        manifest = self.generate()
        checked = self.check(manifest, "c0", "u")
        self.assertEqual(
            checked.returncode,
            0,
            "AppleBcmBtParseManifestEx rejected the generated device manifest:\n"
            + checked.stdout
            + checked.stderr,
        )
        self.assertIn("ACCEPTED", checked.stdout)

    def test_every_bluetooth_role_round_trips_as_an_absolute_nt_path(self):
        """The path field is what ends up in ZwCreateFile; escapes must decode."""
        manifest = self.generate()
        checked = self.check(manifest, "c0", "u")
        self.assertEqual(checked.returncode, 0, checked.stdout)
        for role in BLUETOOTH_ROLES:
            expected = DEFAULT_DEVICE_ROOT + "\\" + ROLE_FILENAMES[role]
            self.assertIn(f"PATH {role} {expected}", checked.stdout)
            # And the driver must recognise it as absolute, so it hands the
            # string to ZwCreateFile verbatim instead of appending it to the
            # package directory a second time.
            self.assertIn(f"FORM {role} absolute-nt", checked.stdout)

    def test_otp_provenance_matches_this_units_live_fuses(self):
        manifest = self.generate()
        checked = self.check(manifest, "c0", "u")
        self.assertIn("OTP c0 u", checked.stdout)
        self.assertIn("PROVENANCE MATCH", checked.stdout)
        # A package captured from a different unit must still be refused.
        other = self.check(manifest, "b0", "u")
        self.assertEqual(other.returncode, 1)
        self.assertIn("PROVENANCE MISMATCH", other.stdout)

    def test_rejections_name_the_field_that_failed(self):
        """One status hiding five causes was itself the defect."""
        manifest = self.generate()
        data = json.loads(manifest.read_text(encoding="utf-8"))

        broken = dict(data)
        broken["schema_version"] = 3
        path = self.tmp / "schema.json"
        path.write_text(json.dumps(broken, indent=2), encoding="utf-8")
        checked = self.check(path)
        self.assertEqual(checked.returncode, 1)
        self.assertIn("schema_version", checked.stdout)

        broken = json.loads(manifest.read_text(encoding="utf-8"))
        broken["pci"]["bluetooth"] = "14e4:0000"
        path = self.tmp / "pci.json"
        path.write_text(json.dumps(broken, indent=2), encoding="utf-8")
        checked = self.check(path)
        self.assertEqual(checked.returncode, 1)
        self.assertIn("pci.bluetooth", checked.stdout)

        broken = json.loads(manifest.read_text(encoding="utf-8"))
        broken["files"] = [
            entry
            for entry in broken["files"]
            if entry["role"] != "bluetooth_ptb"
        ]
        path = self.tmp / "role.json"
        path.write_text(json.dumps(broken, indent=2), encoding="utf-8")
        checked = self.check(path)
        self.assertEqual(checked.returncode, 1)
        self.assertIn("ROLE bluetooth_ptb", checked.stdout)
        self.assertIn("no entry in files[]", checked.stdout)

    def test_the_staged_manifest_on_this_machine_is_accepted(self):
        """The literal bytes the driver failed on, if the build tree is here."""
        if not STAGED_MANIFEST.is_file():
            self.skipTest(f"no staged manifest at {STAGED_MANIFEST}")
        # It must genuinely contain the escapes that used to be fatal, or this
        # is not the file the failure was about.
        raw = read(STAGED_MANIFEST)
        self.assertIn("\\\\??\\\\C:\\\\NTASI\\\\wireless", raw)
        checked = self.check(STAGED_MANIFEST, "c0", "u")
        self.assertEqual(
            checked.returncode,
            0,
            "the manifest staged at C:\\NTASI\\wireless is still rejected:\n"
            + checked.stdout,
        )
        self.assertIn("PROVENANCE MATCH", checked.stdout)


class BluetoothDriverPathContractTests(unittest.TestCase):
    """The second defect: the path join, which no C unit test can reach."""

    def test_driver_no_longer_concatenates_directory_and_path_blindly(self):
        source = read(DRIVER_SOURCE)
        self.assertIn("AppleBcmBtBuildBlobPath", source)
        # Both consumers of a manifest entry must go through the shared join.
        for consumer in ("AppleBcmBtVerifyManifestEntry",
                         "AppleBcmBtReadVerifiedBlob"):
            body = source.split(consumer, 1)[-1][:2000]
            self.assertIn("AppleBcmBtBuildBlobPath", body, consumer)
        # The old shape -- append the directory, then append the entry path with
        # nothing in between -- must not come back.
        self.assertNotIn(
            "RtlAppendUnicodeStringToString(&fullPath, DirectoryPath);\n"
            "    if (NT_SUCCESS(status))\n"
            "        status = RtlAppendUnicodeStringToString(&fullPath, "
            "&relativeUnicode);",
            source,
        )

    def test_absolute_nt_paths_are_used_verbatim(self):
        parser = read(PARSER_SOURCE)
        self.assertIn("AppleBcmBtManifestPathIsAbsolute", parser)
        self.assertIn(r'strncmp(Path, "\\??\\", 4)', parser)
        self.assertIn(r'strncmp(Path, "\\Device\\", 8)', parser)

    def test_parser_decodes_json_escapes_like_the_wifi_parser(self):
        parser = read(PARSER_SOURCE)
        # The exact table AppleBcmWifiCore.c's JsonParseString uses.
        for escape in ("'\"'", "'\\\\'", "'/'", "'b'", "'f'", "'n'", "'r'",
                       "'t'"):
            self.assertIn("case " + escape + ":", parser)
        # \u stays refused: nothing in this schema is non-ASCII.
        self.assertIn("\\u and anything else: fail closed", parser)


class BluetoothTelemetrySubCauseTests(unittest.TestCase):
    """Item 3: the next boot must name the sub-cause, not require this audit."""

    def test_record_carries_the_manifest_sub_cause(self):
        header = read(TELEMETRY_HEADER)
        for field in (
            "uint32_t ManifestStatus;",
            "uint8_t ManifestFailure;",
            "uint8_t ManifestFailureRole;",
            "uint8_t ManifestRejectReason;",
        ):
            self.assertIn(field, header)

    def test_every_one_of_the_five_sub_causes_has_a_code(self):
        header = read(TELEMETRY_HEADER)
        for name in (
            "AppleBcmBtManifestFailureDriverKeyUnreadable",
            "AppleBcmBtManifestFailurePathNotConfigured",
            "AppleBcmBtManifestFailureManifestUnreadable",
            "AppleBcmBtManifestFailureSchemaRejected",
            "AppleBcmBtManifestFailureOtpMismatch",
            "AppleBcmBtManifestFailureBlobUnreadable",
            "AppleBcmBtManifestFailureBlobSha256",
        ):
            self.assertIn(name, header)

    def test_v1_prefix_is_frozen_and_the_version_moved(self):
        """The contract is the frozen prefix, not any particular version number.

        The record may keep growing -- deliberately pinning the literal here
        would just make every future append look like a regression. What must
        hold is that the version advanced past the v1 that shipped, that the
        56-byte v1 prefix is still named as frozen, and that the sub-cause
        fields come strictly after it.
        """
        header = read(TELEMETRY_HEADER)
        match = re.search(
            r"#define\s+APPLE_BCM_BT_TELEMETRY_VERSION\s+(\d+)u", header
        )
        self.assertIsNotNone(match, "telemetry version define not found")
        self.assertGreaterEqual(
            int(match.group(1)), 2,
            "the sub-cause fields are a new record version; v1 readers must be "
            "able to tell",
        )
        self.assertIn("APPLE_BCM_BT_TELEMETRY_V1_SIZE 56u", header)
        # Every v1 field must still precede the first appended one.
        prefix, _, appended = header.partition("uint64_t TimestampQpc;")
        self.assertIn("char BluetoothVendor[8];", prefix)
        self.assertIn("uint32_t ManifestStatus;", appended)

    def test_the_firmware_gate_reports_the_sub_cause(self):
        """The gate that wrote the 0xC00000A3 must no longer hide the reason."""
        source = read(DRIVER_SOURCE)
        gate = source.split("if (!Context->FirmwareVerified) {", 1)[-1][:2500]
        self.assertIn("manifest-failure=", gate)
        self.assertIn("Context->Telemetry.ManifestStatus", gate)
        self.assertIn("AppleBcmBtManifestRejectReasonName", gate)


if __name__ == "__main__":
    unittest.main()
