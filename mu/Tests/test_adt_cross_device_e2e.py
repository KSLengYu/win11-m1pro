#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""
End-to-end contract verifier for Mu live-ADT cross-device USB-C/USB4 and
Generic Unified GPU+Display ACPI publishers (AcpiPlatformDxe).
"""
import subprocess
import tempfile
import unittest
from pathlib import Path

MU_ROOT = Path(__file__).resolve().parents[1]
ACPI_DIR = MU_ROOT / "Silicon/Apple/AppleSiliconPkg/Drivers/AcpiPlatformDxe"


class AdtCrossDeviceContractTests(unittest.TestCase):
    def test_hw_desc_packed_abi_layout(self):
        mu_h = (ACPI_DIR / "AuraUsbAcpiPublisher.h").read_text()
        lines = [l for l in mu_h.splitlines() if not l.strip().startswith("#include <")]
        preamble = (
            "#include <stdint.h>\n"
            "#include <stddef.h>\n"
            "#include <assert.h>\n"
            "typedef uint8_t UINT8; typedef uint16_t UINT16;\n"
            "typedef uint32_t UINT32; typedef uint64_t UINT64;\n"
            "typedef int EFI_STATUS;\n"
            "typedef struct { int unused; } EFI_ACPI_TABLE_PROTOCOL;\n"
            "#define IN\n"
            "#define STATIC_ASSERT _Static_assert\n"
        )
        checker = r"""
#include <stddef.h>
#include <assert.h>
#include "mu_usb_abi.h"
#define OFF(f) offsetof(AURA_USBC_ADT_HW_DESC, f)
int main(void) {
    assert(sizeof(AURA_USBC_ADT_HW_DESC) == 88);
    assert(AURA_USBC_SEC_HW_DESC == 0x36U);
    assert(AURA_USBC_HW_DESC_VERSION == 1U);
    assert(OFF(Version) == 0);
    assert(OFF(Flags) == 4);
    assert(OFF(SpmiBusCount) == 8);
    assert(OFF(DpXbarKind) == 9);
    assert(OFF(DcpExtMask) == 10);
    assert(OFF(HpmBus) == 12);
    assert(OFF(HpmUsid) == 16);
    assert(OFF(DpXbarState) == 20);
    assert(OFF(LstxPins) == 24);
    assert(OFF(AopGpioPa) == 40);
    assert(OFF(AopGpioSize) == 48);
    assert(OFF(DpXbarOffset) == 52);
    assert(OFF(PmgrPortStride) == 56);
    assert(OFF(PmgrPortSlot) == 72);
    assert(OFF(CioResetReg) == 76);
    assert(OFF(CioPreBusyMask) == 84);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as td:
            tdp = Path(td)
            (tdp / "mu_usb_abi.h").write_text(preamble + "\n".join(lines))
            src = tdp / "check.c"
            exe = tdp / "check"
            src.write_text(checker)
            subprocess.run(
                ["clang", "-std=c11", "-Wall", "-Wextra", "-Werror",
                 "-fsanitize=address,undefined", f"-I{td}", str(src), "-o", str(exe)],
                check=True,
            )
            subprocess.run([str(exe)], check=True)

    def test_generic_gpu_and_usb_sources_wired_in_inf_and_platform(self):
        inf_text = (ACPI_DIR / "AcpiPlatformDxe.inf").read_text()
        self.assertIn("AuraGenericGpuDevice.c", inf_text)
        self.assertIn("AuraGenericGpuDevice.h", inf_text)

        plat_text = (ACPI_DIR / "AcpiPlatform.c").read_text()
        self.assertIn("AuraInstallGenericGpuTable", plat_text)
        self.assertIn("StaticGpuTableInstalled", plat_text)
        self.assertIn("IsStaticGpuSsdt", plat_text)

    def test_generic_gpu_refuses_t6032_and_validates_ram_disjointness(self):
        gpu_text = (ACPI_DIR / "AuraGenericGpuDevice.c").read_text()
        self.assertIn("0x6032U", gpu_text)
        self.assertIn('"AURAAGX0"', gpu_text)
        self.assertIn('"AURA8174"', gpu_text)
        self.assertIn("AuraAcpiOverlapsSystemMemory", gpu_text)
        self.assertIn("AURA_GENERIC_UNIFIED_DISPLAY_MARKER", gpu_text)

    def test_usb_publisher_preserves_static_boards_and_adds_dynamic_fallback(self):
        usb_text = (ACPI_DIR / "AuraUsbAcpiPublisher.c").read_text()
        for board in ("J813", "J815", "J516c", "J514s", "J804"):
            self.assertIn(f'"{board}"', usb_text)
        self.assertIn("BuildDynamicUsbBoardFromAdt", usb_text)
        self.assertIn("PopulateAdtHwDesc", usb_text)
        self.assertIn("AURA_USBC_SEC_HW_DESC", usb_text)
        self.assertIn('"AURAUSBC"', usb_text)
        self.assertIn('"AURAUSB4"', usb_text)
        self.assertIn("0x0000000F00000000ULL", usb_text)
        self.assertIn("AppleAnsPmgrResolveDomainEx", usb_text)


if __name__ == "__main__":
    unittest.main()
