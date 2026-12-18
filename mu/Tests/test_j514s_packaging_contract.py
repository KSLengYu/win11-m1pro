# Copyright (c) 2026 Aurora Silicon

"""Host-side contract tests for how J514s (Mac15,6 / T6030) is packaged.

None of these show up at build time: the image builds either way, and the
first evidence is Windows taking the wrong FADT, enumerating ECAM on an
unpowered root complex, or J516s reporting J514s's interrupt aliases.

- One FADT: MacBookProFamilyPkg's. A board FADT next to it makes the
  family one (S0ix) depend on install order.
- The CSRT is J514s data (board ID 0x04, its USB aliases), so it lives in
  J514sBoardPkg, not in T6030FamilyPkg, which J516s also includes.
- PCI0 is gated on \\_SB.PCEN, which AcpiPlatformDxe sets only after PEI
  authenticated Aura's PCIe/DART handoff; that needs the wireless handoff
  built in.
- The eUSB2 host settings come from board PCDs, never a SoC-ID check.
- The FAT32 data-partition write label fits BS_VolLab (11 bytes).
"""

from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[1]
BOARD = ROOT / "Platform/J514sBoardPkg"
BOARD_DSC_INC = BOARD / "J514sBoardPkg.dsc.inc"
BOARD_TABLES_INF = BOARD / "AcpiTables/DeviceAcpiTables.inf"
BOARD_DSDT = BOARD / "AcpiTables/DSDT.asl"
PLATFORM_DSC = ROOT / "Platform/MacBookPro14M3ProPkg/MacBookPro14M3Pro.dsc"
T6030_TABLES_INF = ROOT / "Silicon/Apple/T6030FamilyPkg/AcpiTables/CPUAcpiTables.inf"
TYPEC_DRIVER = ROOT / (
    "Silicon/Apple/AppleSiliconPkg/Drivers/AppleUsbTypeCBringupDxe/AppleUsbTypeCBringupDxe.c"
)
PCIE_PCD = "gAppleSiliconPkgTokenSpaceGuid.PcdApplePcieHandoffAcpiPolicy"
LABEL_PCD = "gAppleSiliconPkgTokenSpaceGuid.PcdAppleAnsFat32DataWriteVolumeLabel"


def sources(inf: Path) -> list[str]:
    """The [Sources] entries of an INF, comments dropped."""
    entries, inside = [], False
    for line in inf.read_text().splitlines():
        line = line.split("#", 1)[0].strip()
        if line.startswith("["):
            inside = line.lower().startswith("[sources")
        elif inside and line:
            entries.append(line)
    return entries


def pcd_value(dsc: Path, pcd: str) -> str | None:
    """The last value a .dsc/.dsc.inc assigns to pcd, comments dropped."""
    value = None
    for line in dsc.read_text().splitlines():
        line = line.split("#", 1)[0].strip()
        if line.startswith(pcd + "|"):
            value = line.split("|", 1)[1].strip()
    return value


class J514sPackagingContract(unittest.TestCase):
    def test_board_carries_no_fadt(self) -> None:
        self.assertNotIn("FADT.aslc", sources(BOARD_TABLES_INF))
        self.assertFalse((BOARD / "AcpiTables/FADT.aslc").exists())
        fdf = PLATFORM_DSC.with_suffix(".fdf").read_text()
        self.assertRegex(fdf, r"DEFINE PLATFORM_FAMILY_PKG = MacBookProFamilyPkg\b")

    def test_csrt_is_board_data(self) -> None:
        self.assertIn("CSRT.aslc", sources(BOARD_TABLES_INF))
        self.assertNotIn("CSRT.aslc", sources(T6030_TABLES_INF))
        self.assertFalse((T6030_TABLES_INF.parent / "CSRT.aslc").exists())

    def test_pci0_waits_for_aura_pcie_handoff(self) -> None:
        self.assertEqual(pcd_value(BOARD_DSC_INC, PCIE_PCD), "TRUE")
        self.assertRegex(PLATFORM_DSC.read_text(),
                         r"DEFINE NTASI_ENABLE_WIRELESS_DART_HANDOFF = 1\b")
        dsdt = BOARD_DSDT.read_text()
        self.assertRegex(dsdt, r"Name \(PCEN, Zero\)")
        pci0 = dsdt[dsdt.index("Device (PCI0)"):]
        pci0 = pci0[:pci0.index("Device (", len("Device (PCI0)"))]
        sta = pci0[pci0.index("Method (_STA)"):]
        self.assertRegex(sta, r"If \(PCEN\)\s*\{\s*Return \(0x0F\)\s*\}\s*Return \(Zero\)")

    def test_pcie_policy_boards_define_pcen(self) -> None:
        for dsc_inc in sorted((ROOT / "Platform").glob("*BoardPkg/*.dsc.inc")):
            if pcd_value(dsc_inc, PCIE_PCD) != "TRUE":
                continue
            with self.subTest(board=dsc_inc.parent.name):
                dsdt = dsc_inc.parent / "AcpiTables/DSDT.asl"
                self.assertRegex(dsdt.read_text(), r"Name \(PCEN, Zero\)")

    def test_typec_quirks_are_board_pcds(self) -> None:
        driver = TYPEC_DRIVER.read_text()
        self.assertNotRegex(driver, r"PcdAppleSocIdentifier\)\s*==")
        self.assertIn("PcdAppleUsb2HostVbusForce", driver)
        self.assertIn("PcdApplePowerOffUsb2WhenIdle", driver)
        self.assertEqual(
            pcd_value(BOARD_DSC_INC, "gAppleSiliconPkgTokenSpaceGuid.PcdAppleUsb2HostVbusForce"),
            "0x03")
        self.assertEqual(
            pcd_value(BOARD_DSC_INC, "gAppleSiliconPkgTokenSpaceGuid.PcdApplePowerOffUsb2WhenIdle"),
            "FALSE")

    def test_data_write_label_fits_bs_vollab(self) -> None:
        value = pcd_value(BOARD_DSC_INC, LABEL_PCD)
        self.assertIsNotNone(value)
        match = re.fullmatch(r'"([ -~]*)"', value)
        self.assertIsNotNone(match, value)
        self.assertTrue(0 < len(match.group(1)) <= 11, value)


if __name__ == "__main__":
    unittest.main()
