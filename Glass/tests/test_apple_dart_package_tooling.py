#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Static contracts for the AppleDart catalog and verifier."""

from pathlib import Path
import unittest


REPO = Path(__file__).resolve().parents[1]


class AppleDartPackageToolingTests(unittest.TestCase):
    def test_catalog_hashes_only_deployable_members(self) -> None:
        cdf = (
            REPO / "integration/hardware/m2-pro/wireless/AppleDart.cdf"
        ).read_text(encoding="utf-8")
        self.assertIn("Name=AppleDart.cat", cdf)
        self.assertIn("<HASH>AppleDart.inf=AppleDart.inf", cdf)
        self.assertIn("<HASH>AppleDart.sys=AppleDart.sys", cdf)

    def test_winpe_catalog_path_is_bounded_and_unattended(self) -> None:
        root = REPO / "integration/hardware/m2-pro/wireless"
        command = (root / "make-apple-dart-catalog.cmd").read_text(
            encoding="utf-8"
        )
        startup = (root / "catalog-startnet.cmd").read_text(encoding="utf-8")
        self.assertIn("NTASI-APPLE-DART-STAGE.TAG", command)
        self.assertIn("makecat.exe", command)
        self.assertIn("AppleDart.cdf", command)
        self.assertIn("wpeutil shutdown", startup)
        self.assertNotIn("dism", command.lower())

    def test_verifier_checks_arm64_kmdf_and_catalog_membership(self) -> None:
        script = (REPO / "tools/internal/driver/verify-apple-dart-package.sh").read_text(
            encoding="utf-8"
        )
        for token in (
            "IMAGE_FILE_MACHINE_ARM64",
            "Name: WDFLDR.SYS",
            "ACPI\\NTAS0011",
            "File is signed in catalog",
            "Current message digest",
            "Calculated message digest",
        ):
            self.assertIn(token, script)

    def test_full_wireless_assembly_requires_all_three_signed_catalogs(self) -> None:
        script = (
            REPO / "tools/internal/driver/assemble-apple-bcm-wireless-full-package.sh"
        ).read_text(encoding="utf-8")
        for name in ("AppleBcmWifi", "AppleBcmBluetooth", "AppleDart"):
            for extension in ("inf", "sys", "cat"):
                self.assertIn(f"{name}.{extension}", script)
        self.assertIn("verify-apple-bcm-wireless-package.sh", script)
        self.assertIn("refusing to overwrite immutable", script)


if __name__ == "__main__":
    unittest.main()
