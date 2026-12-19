#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Static contract for the reproducible AppleDart ARM64 cross-build."""

from pathlib import Path
import unittest


REPO = Path(__file__).resolve().parents[1]


class AppleDartMacosBuildTests(unittest.TestCase):
    def test_build_is_strict_kmdf_arm64_and_covers_all_runtime_sources(self) -> None:
        script = (REPO / "tools/internal/driver/build-apple-dart-macos.sh").read_text(
            encoding="utf-8"
        )
        for token in (
            "--target=aarch64-pc-windows-msvc",
            "/W4 /WX /kernel",
            "/entry:FxDriverEntry",
            "wdfdriverentry.lib",
            "wdfldr.lib",
            'IMAGE_FILE_MACHINE_ARM64',
            'Name: WDFLDR.SYS',
            "AppleDartCore.c",
            "AppleDartRuntimeCore.c",
            "AppleDartT8110DomainCore.c",
            "AppleDartWirelessCore.c",
            "AppleDartWirelessHandoffCore.c",
            # The DRT0 integer-method discovery core. Without it the driver
            # links but cannot find either physical range, which is the exact
            # failure this source was added to fix.
            "AppleDartAcpiDiscoveryCore.c",
        ):
            self.assertIn(token, script)

    def test_host_tests_cover_the_acpi_discovery_core(self) -> None:
        """The new core must be exercised, and under sanitizers.

        Its whole job is parsing a variable-length reply from another driver
        at fixed byte offsets, so an out-of-bounds read is the failure mode
        that matters most and ASan/UBSan is what catches it.
        """
        script = (REPO / "drivers/AppleDart/tests/run-host-tests.sh").read_text(
            encoding="utf-8"
        )
        self.assertIn("AppleDartAcpiDiscoveryCoreTests.c", script)
        self.assertIn("dart-acpi-discovery-sanitize", script)
        project = (REPO / "drivers/AppleDart/AppleDart.vcxproj").read_text(
            encoding="utf-8"
        )
        self.assertIn(
            '<ClCompile Include="AppleDartAcpiDiscoveryCore.c" />', project
        )
        self.assertIn(
            '<ClInclude Include="AppleDartAcpiDiscoveryCore.h" />', project
        )

    def test_inf_generation_fails_on_unresolved_tokens(self) -> None:
        script = (REPO / "tools/internal/driver/build-apple-dart-macos.sh").read_text(
            encoding="utf-8"
        )
        self.assertIn("AppleDart.inx", script)
        self.assertIn("contains unresolved stamp variables", script)
        self.assertIn("/tsaware:no", script)


if __name__ == "__main__":
    unittest.main()
