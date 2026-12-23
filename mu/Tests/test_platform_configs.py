# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Static configuration, GUID uniqueness, override hygiene, and board-parity checks."""

from pathlib import Path
import re
import sys
import unittest

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO / "Platform"))

import Features  # noqa: E402


class PlatformConfigsTest(unittest.TestCase):
    def test_unique_dec_package_guids_and_names(self):
        pkg_guids = {}
        tok_syms = {}
        tok_vals = {}

        for root in (REPO / "Platform", REPO / "Silicon" / "Apple"):
            for dec in sorted(root.rglob("*.dec")):
                rel = str(dec.relative_to(REPO))
                text = dec.read_text(encoding="utf-8")

                m_name = re.search(r"^\s*PACKAGE_NAME\s*=\s*(\S+)", text, re.M)
                self.assertIsNotNone(m_name, f"{rel}: missing PACKAGE_NAME")
                self.assertEqual(
                    m_name.group(1),
                    dec.parent.name,
                    f"{rel}: PACKAGE_NAME '{m_name.group(1)}' != directory '{dec.parent.name}'",
                )

                m_guid = re.search(r"^\s*PACKAGE_GUID\s*=\s*([0-9A-Fa-f-]+)", text, re.M)
                self.assertIsNotNone(m_guid, f"{rel}: missing PACKAGE_GUID")
                g = m_guid.group(1).lower()
                self.assertNotIn(
                    g,
                    pkg_guids,
                    f"Duplicate PACKAGE_GUID {g}: {pkg_guids.get(g)} and {rel}",
                )
                pkg_guids[g] = rel

                for m_tok in re.finditer(
                    r"^\s*(g\w+TokenSpaceGuid)\s*=\s*(\{[^\n]+\})", text, re.M
                ):
                    sym = m_tok.group(1)
                    val = re.sub(r"\s+", " ", m_tok.group(2).strip().lower())
                    self.assertNotIn(
                        sym,
                        tok_syms,
                        f"Duplicate TokenSpaceGuid symbol {sym}: {tok_syms.get(sym)} and {rel}",
                    )
                    self.assertNotIn(
                        val,
                        tok_vals,
                        f"Duplicate TokenSpaceGuid value {val}: {tok_vals.get(val)} and {rel}",
                    )
                    tok_syms[sym] = rel
                    tok_vals[val] = rel

    def test_features_devices_match_platform_packages(self):
        for dev, spec in Features.DEVICES.items():
            plat = spec["platform"]
            pkg_dir = REPO / "Platform" / f"{plat}Pkg"
            self.assertTrue(pkg_dir.is_dir(), f"{dev}: missing {pkg_dir.relative_to(REPO)}")
            for fname in ("PlatformBuild.py", f"{plat}.dsc", f"{plat}.fdf", f"{plat}Pkg.dec"):
                self.assertTrue(
                    (pkg_dir / fname).is_file(),
                    f"{dev}: missing {(pkg_dir / fname).relative_to(REPO)}",
                )

    def test_platform_includes_resolve(self):
        search_roots = (REPO / "Platform", REPO / "Silicon" / "Apple")
        for pat in ("*.dsc", "*.dsc.inc", "*.fdf", "*.fdf.inc"):
            for path in sorted((REPO / "Platform").rglob(pat)):
                rel = str(path.relative_to(REPO))
                for lineno, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
                    m = re.match(r"^\s*!include\s+(\S+)", line)
                    if not m:
                        continue
                    inc = m.group(1)
                    if "$" in inc:
                        continue
                    found = any((r / inc).is_file() for r in search_roots) or (REPO / inc).is_file()
                    self.assertTrue(found, f"{rel}:{lineno}: unresolved !include {inc}")

    def test_override_hygiene_and_no_dead_surface_bloat(self):
        forbidden_active_infs = (
            "MdeModulePkg/Universal/Console/GraphicsConsoleDxe/GraphicsConsoleDxe.inf",
            "MdeModulePkg/Bus/Usb/UsbBusDxe/UsbBusDxe.inf",
            "PcBdsPkg/MsBootPolicy/MsBootPolicy.inf",
            "DfciPkg/SettingsManager/SettingsManagerDxe.inf",
            "DfciPkg/DfciManager/DfciManager.inf",
            "MsGraphicsPkg/OnScreenKeyboardDxe/OnScreenKeyboardDxe.inf",
            "MsGraphicsPkg/SimpleWindowManagerDxe/SimpleWindowManagerDxe.inf",
            "OemPkg/FrontPage/FrontPage.inf",
            "OemPkg/BootMenu/BootMenu.inf",
        )
        for root in (REPO / "Platform", REPO / "Silicon" / "Apple"):
            for pat in ("*.dsc", "*.dsc.inc", "*.fdf", "*.fdf.inc"):
                for path in sorted(root.rglob(pat)):
                    rel = str(path.relative_to(REPO))
                    for lineno, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
                        stripped = line.split("#", 1)[0].strip()
                        if not stripped:
                            continue
                        for bad in forbidden_active_infs:
                            if bad in stripped and "AppleSiliconPkg/Override/" not in stripped:
                                self.fail(f"{rel}:{lineno}: forbidden upstream/dead INF: {bad}")

    def test_family_console_modes_and_board_parity(self):
        # Family DSCs must not carry unreachable 50x300 / 150x150 / 1902 console PCDs
        for fam_inc in sorted((REPO / "Platform").glob("*FamilyPkg/*.dsc.inc")):
            text = fam_inc.read_text(encoding="utf-8")
            rel = str(fam_inc.relative_to(REPO))
            self.assertNotIn("PcdConOutRow|300", text, f"{rel}: broken PcdConOutRow|300")
            self.assertNotIn("PcdConOutColumn|50", text, f"{rel}: broken PcdConOutColumn|50")
            self.assertNotIn("PcdConOutRow|150", text, f"{rel}: broken PcdConOutRow|150")
            self.assertNotIn("PcdSetupVideoHorizontalResolution|1902", text, f"{rel}: 1902 typo")

        # Active Retina laptops opt into 2x HiDPI; desktop MacMini2026 uses auto (0), never 2
        retina_dscs = (
            "Platform/MacBookAir2026Pkg/MacBookAir2026.dsc",
            "Platform/MacBookAir15M5Pkg/MacBookAir15M5.dsc",
            "Platform/MacBookPro16M3MaxPkg/MacBookPro16M3Max.dsc",
            "Platform/MacBookPro2026Pkg/MacBookPro2026.dsc",
            "Platform/MacBookAir13M2Pkg/MacBookAir13M2.dsc",
        )
        for rel in retina_dscs:
            text = (REPO / rel).read_text(encoding="utf-8")
            self.assertRegex(
                text,
                r"PcdConsoleScaleDivisor\|[02]\b",
                f"{rel}: expected HiDPI PcdConsoleScaleDivisor of 2 or 0",
            )

        mini_text = (REPO / "Platform/MacMini2026Pkg/MacMini2026.dsc").read_text(encoding="utf-8")
        self.assertNotRegex(mini_text, r"PcdConsoleScaleDivisor\|2\b", "MacMini2026 must not force 2x")
        self.assertRegex(mini_text, r"PcdConsoleScaleDivisor\|0\b", "MacMini2026 should use auto (0)")
        self.assertRegex(mini_text, r"PcdAppleConnectUsbKeyboardConsole\|FALSE\b")

        j804_text = (REPO / "Platform/MacBookPro2026Pkg/MacBookPro2026.dsc").read_text(encoding="utf-8")
        self.assertRegex(j804_text, r"PcdAppleConnectUsbKeyboardConsole\|FALSE\b")
        self.assertRegex(j804_text, r"PcdAppleConnectAllForInternalShell\|FALSE\b")

        # No stale PcdAppleConnectUsbKeyboardConsole|FALSE comments in T8142/M2 FDFs
        for rel in (
            "Platform/MacBookAir2026Pkg/MacBookAir2026.fdf",
            "Platform/MacBookAir15M5Pkg/MacBookAir15M5.fdf",
            "Platform/MacBookProLate2025Pkg/MacBookProLate2025.fdf",
            "Platform/MacBookAir13M2Pkg/MacBookAir13M2.fdf",
        ):
            text = (REPO / rel).read_text(encoding="utf-8")
            self.assertNotIn("PcdAppleConnectUsbKeyboardConsole|FALSE", text, f"{rel}: stale comment")


if __name__ == "__main__":
    unittest.main()
