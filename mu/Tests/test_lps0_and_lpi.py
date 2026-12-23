# Copyright (c) 2026 Aurora Silicon
# SPDX-License-Identifier: BSD-2-Clause-Patent OR MIT
"""Host contract tests for unified M1-M6 S0ix (FADT + LPS0) and FFixedHW _LPI.

Failure modes pinned before modifying implementation code:
  L1  AuraLps0Publisher.c is missing, unwired in AcpiPlatformDxe.inf, or
      never invoked by AcpiPlatformEntryPoint.
  L2  AuraInstallLps0Table installs AURALPS0 without BOTH
      /chosen/aura,windows-s0ix-v1 == 1 and aura,windows-psci-suspend-v1 == 1,
      withholds it when both are set, leaks pool memory, crashes on NULL
      AcpiTable or missing /chosen, or logs Missing DeviceTree prop warnings.
  L3  AURALPS0 AML fails iasl -d round-trip disassembly/recompilation, has a
      bad ACPI header/checksum, or omits PNP0D80, UID 1, DOFC/DONC/ENTC/EXTC,
      _STA 0x0F, Microsoft LPS0 _DSM UUID c4eb40a0-6cd2-11e2-bcfd-0800200c9a66,
      function mask 0x7B, or empty Package() for function 1.
  L4  AppleApplyS0ixPolicy fails to explicitly clear LOW_POWER_S0_IDLE_CAPABLE
      when markers are absent/malformed, or is missing before a table checksum.
  L5  J813 DSDT retains broken NULL SystemMemory _LPI entry methods instead of
      FFixedHW PSCI 1.1 (0xFFFFFFFF WFI + 0x00010000 CorePowerDown), omits
      Method (_LPI) on any CPU, or lacks PNP0C0C Device (PWRB).
  L6  J516c (T6031), J804 unified, any Silicon/Apple/T*FamilyPkg Cpus.asl, or
      any M1-M5 board DSDT fails iasl compilation, introduces warnings, uses
      NULL SystemMemory as an _LPI entry method, uses an invalid PSCI 1.1
      power_state, omits Method (_LPI) on any ACPI0007 CPU, breaks T6030 CMAS,
      or collides with a paired board DSDT on \\_SB.PLPI.
"""

from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
DXE = ROOT / "Silicon/Apple/AppleSiliconPkg/Drivers/AcpiPlatformDxe"
ACPI_PLATFORM_C = DXE / "AcpiPlatform.c"
ACPI_PLATFORM_INF = DXE / "AcpiPlatformDxe.inf"
LPS0_C = DXE / "AuraLps0Publisher.c"
LPS0_H = DXE / "AuraLps0Publisher.h"

SOC_CPUS_ASLS = [
    ROOT / "Silicon/Apple/T600XFamilyPkg/AcpiTables/Cpus.asl",
    ROOT / "Silicon/Apple/T6002FamilyPkg/AcpiTables/Cpus.asl",
    ROOT / "Silicon/Apple/T6030FamilyPkg/AcpiTables/Cpus.asl",
    ROOT / "Silicon/Apple/T6031FamilyPkg/AcpiTables/Cpus.asl",
    ROOT / "Silicon/Apple/T6032FamilyPkg/AcpiTables/Cpus.asl",
    ROOT / "Silicon/Apple/T811XFamilyPkg/AcpiTables/Cpus.asl",
    ROOT / "Silicon/Apple/T8122FamilyPkg/AcpiTables/Cpus.asl",
    ROOT / "Silicon/Apple/T8132FamilyPkg/AcpiTables/Cpus.asl",
    ROOT / "Silicon/Apple/T8140FamilyPkg/AcpiTables/Cpus.asl",
]

CPUS_PAIRED_DSDTS = [
    ROOT / "Platform/GenericBoardPkg/AcpiTables/DSDT.asl",
    ROOT / "Platform/MacBookPro16Late2021Pkg/AcpiTables/DSDT.asl",
    ROOT / "Platform/J514sBoardPkg/AcpiTables/DSDT.asl",
    ROOT / "Platform/J516cBoardPkg/AcpiTables/DSDT.asl",
    ROOT / "Platform/J613BoardPkg/AcpiTables/DSDT.asl",
]

BOARD_CPU_DSDTS = [
    ROOT / "Platform/J813BoardPkg/AcpiTables/DSDT.asl",
    ROOT / "Platform/J804BoardPkg/AcpiTables/DSDT.asl",
    ROOT / "Platform/MacBookAirMid2020Pkg/AcpiTables/DSDT.asl",
    ROOT / "Platform/J414sBoardPkg/AcpiTables/DSDT.asl",
    ROOT / "Platform/MacBookProLate2020Pkg/AcpiTables/DSDT.asl",
    ROOT / "Platform/MacMini2020Pkg/AcpiTables/DSDT.asl",
    ROOT / "Platform/MacStudio2022Pkg/AcpiTables/DSDT.asl",
    ROOT / "Platform/MacBookProLate2025Pkg/AcpiTables/DSDT.asl",
]

LPS0_HOST_HARNESS = r"""
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IN
#define OUT
#define OPTIONAL
#define CONST    const
#define STATIC   static
#define VOID     void
#define EFIAPI
#define TRUE     true
#define FALSE    false
typedef uint8_t   UINT8;
typedef uint16_t  UINT16;
typedef uint32_t  UINT32;
typedef uint64_t  UINT64;
typedef uintptr_t UINTN;
typedef intptr_t  INTN;
typedef char      CHAR8;
typedef bool      BOOLEAN;
typedef UINTN     EFI_STATUS;

#define ENCODE_ERROR(x)        ((EFI_STATUS)(((UINTN)1 << 63) | (x)))
#define EFI_SUCCESS            0
#define EFI_INVALID_PARAMETER  ENCODE_ERROR (2)
#define EFI_OUT_OF_RESOURCES   ENCODE_ERROR (9)
#define EFI_NOT_FOUND          ENCODE_ERROR (14)
#define EFI_ERROR(s)           ((INTN)(s) < 0)
#define OFFSET_OF(t, m)        offsetof (t, m)
#define CopyMem(d, s, n)       memcpy ((d), (s), (n))
#define DEBUG_INIT             0x00000001
#define DEBUG_WARN             0x00000002
#define DEBUG_INFO             0x00000040
#define DEBUG_ERROR            0x80000000
#define DEBUG(x)               do { } while (0)

#pragma pack(1)
typedef struct {
  UINT32 Signature;
  UINT32 Length;
  UINT8  Revision;
  UINT8  Checksum;
  UINT8  OemId[6];
  UINT64 OemTableId;
  UINT32 OemRevision;
  UINT32 CreatorId;
  UINT32 CreatorRevision;
} EFI_ACPI_DESCRIPTION_HEADER;
#pragma pack()

typedef struct EFI_ACPI_TABLE_PROTOCOL EFI_ACPI_TABLE_PROTOCOL;
struct EFI_ACPI_TABLE_PROTOCOL {
  EFI_STATUS (EFIAPI *InstallAcpiTable)(EFI_ACPI_TABLE_PROTOCOL *, VOID *, UINTN, UINTN *);
};

typedef struct HOST_DT_NODE { int dummy; } dt_node_t;
static dt_node_t gChosenNode;
static bool gHasChosen = true;
static bool gHasS0ix = false;
static bool gHasPsci = false;
static uint32_t gS0ixVal = 0;
static uint32_t gPsciVal = 0;
static size_t gS0ixLen = 4;
static size_t gPsciLen = 4;
static int gGetPropCalls = 0;
static int gLiveAllocs = 0;

dt_node_t *dt_get(const char *Name)
{
  if (gHasChosen && strcmp(Name, "/chosen") == 0) {
    return &gChosenNode;
  }
  return NULL;
}

void *dt_prop(dt_node_t *Node, const char *Key, size_t *Length)
{
  if (Node != &gChosenNode) {
    return NULL;
  }
  if (strcmp(Key, "aura,windows-s0ix-v1") == 0) {
    if (!gHasS0ix) return NULL;
    *Length = gS0ixLen;
    return &gS0ixVal;
  }
  if (strcmp(Key, "aura,windows-psci-suspend-v1") == 0) {
    if (!gHasPsci) return NULL;
    *Length = gPsciLen;
    return &gPsciVal;
  }
  return NULL;
}

void *dt_get_prop(const char *Device, const char *Prop, size_t *Size)
{
  (void)Device; (void)Prop; (void)Size;
  gGetPropCalls++;
  return NULL;
}

VOID *AllocateCopyPool(UINTN Size, CONST VOID *Buffer)
{
  void *p = malloc(Size ? Size : 1);
  if (p) {
    gLiveAllocs++;
    if (Buffer && Size) memcpy(p, Buffer, Size);
  }
  return p;
}

VOID *AllocatePool(UINTN Size)
{
  void *p = calloc(1, Size ? Size : 1);
  if (p) gLiveAllocs++;
  return p;
}

VOID FreePool(VOID *Buffer)
{
  assert(Buffer != NULL);
  assert(gLiveAllocs > 0);
  gLiveAllocs--;
  free(Buffer);
}

UINT8 CalculateCheckSum8(CONST UINT8 *Buffer, UINTN Size)
{
  UINT8 sum = 0;
  for (UINTN i = 0; i < Size; i++) sum = (UINT8)(sum + Buffer[i]);
  return (UINT8)(0x100u - sum);
}

static uint8_t gInstalledBuf[4096];
static size_t gInstalledLen = 0;
static int gInstallCount = 0;

static EFI_STATUS EFIAPI MockInstall(
  EFI_ACPI_TABLE_PROTOCOL *This, VOID *Buf, UINTN Size, UINTN *Handle)
{
  (void)This;
  assert(Buf != NULL);
  assert(Size > 0 && Size <= sizeof(gInstalledBuf));
  memcpy(gInstalledBuf, Buf, Size);
  gInstalledLen = Size;
  gInstallCount++;
  if (Handle) *Handle = (UINTN)gInstallCount;
  return EFI_SUCCESS;
}

#include "lps0_unit.c"

static void reset_state(bool has_chosen, bool has_s0ix, uint32_t s0ix_val, size_t s0ix_len,
                        bool has_psci, uint32_t psci_val, size_t psci_len)
{
  gHasChosen = has_chosen;
  gHasS0ix = has_s0ix;
  gS0ixVal = s0ix_val;
  gS0ixLen = s0ix_len;
  gHasPsci = has_psci;
  gPsciVal = psci_val;
  gPsciLen = psci_len;
  gInstallCount = 0;
  gInstalledLen = 0;
}

int main(int argc, char **argv)
{
  EFI_ACPI_TABLE_PROTOCOL proto = { MockInstall };
  assert(argc == 2);

  /* NULL protocol must fail cleanly */
  reset_state(true, true, 1, 4, true, 1, 4);
  assert(AuraInstallLps0Table(NULL) == EFI_INVALID_PARAMETER);
  assert(gInstallCount == 0 && gLiveAllocs == 0);

  /* Missing /chosen */
  reset_state(false, false, 0, 4, false, 0, 4);
  assert(AuraInstallLps0Table(&proto) == EFI_NOT_FOUND);
  assert(gInstallCount == 0 && gLiveAllocs == 0);

  /* Absent markers */
  reset_state(true, false, 0, 4, false, 0, 4);
  assert(AuraInstallLps0Table(&proto) == EFI_NOT_FOUND);
  assert(gInstallCount == 0 && gLiveAllocs == 0);

  /* Only s0ix=1 */
  reset_state(true, true, 1, 4, false, 0, 4);
  assert(AuraInstallLps0Table(&proto) == EFI_NOT_FOUND);
  assert(gInstallCount == 0 && gLiveAllocs == 0);

  /* Only psci=1 */
  reset_state(true, false, 0, 4, true, 1, 4);
  assert(AuraInstallLps0Table(&proto) == EFI_NOT_FOUND);
  assert(gInstallCount == 0 && gLiveAllocs == 0);

  /* s0ix=0, psci=1 */
  reset_state(true, true, 0, 4, true, 1, 4);
  assert(AuraInstallLps0Table(&proto) == EFI_NOT_FOUND);
  assert(gInstallCount == 0 && gLiveAllocs == 0);

  /* s0ix=2, psci=1 */
  reset_state(true, true, 2, 4, true, 1, 4);
  assert(AuraInstallLps0Table(&proto) == EFI_NOT_FOUND);
  assert(gInstallCount == 0 && gLiveAllocs == 0);

  /* s0ix short (2 bytes), psci=1 */
  reset_state(true, true, 1, 2, true, 1, 4);
  assert(AuraInstallLps0Table(&proto) == EFI_NOT_FOUND);
  assert(gInstallCount == 0 && gLiveAllocs == 0);

  /* s0ix=1, psci=0 */
  reset_state(true, true, 1, 4, true, 0, 4);
  assert(AuraInstallLps0Table(&proto) == EFI_NOT_FOUND);
  assert(gInstallCount == 0 && gLiveAllocs == 0);

  /* s0ix=1, psci short (2 bytes) */
  reset_state(true, true, 1, 4, true, 1, 2);
  assert(AuraInstallLps0Table(&proto) == EFI_NOT_FOUND);
  assert(gInstallCount == 0 && gLiveAllocs == 0);

  /* Both markers == 1 -> installs AURALPS0 SSDT */
  reset_state(true, true, 1, 4, true, 1, 4);
  assert(AuraInstallLps0Table(&proto) == EFI_SUCCESS);
  assert(gInstallCount == 1);
  assert(gLiveAllocs == 0);
  assert(gGetPropCalls == 0);

  FILE *fp = fopen(argv[1], "wb");
  assert(fp != NULL);
  assert(fwrite(gInstalledBuf, 1, gInstalledLen, fp) == gInstalledLen);
  fclose(fp);
  return 0;
}
"""


def find_iasl() -> str | None:
    for candidate in ("/opt/homebrew/bin/iasl", shutil.which("iasl")):
        if candidate and Path(candidate).is_file():
            return candidate
    return None


def prepare_asl_for_iasl(src: Path, workdir: Path) -> Path:
    """Make an EDK2 ASL file standalone-compilable by iasl without MU_BASECORE."""
    text = src.read_text(encoding="utf-8")
    # Remove EDK2-only header include (unused in ASL body) and substitute
    # FixedPcdGet64/32 placeholders if present so standalone iasl works in CI.
    text = re.sub(r"^\s*#include\s+<[^>]+>\s*$", "", text, flags=re.MULTILINE)
    text = re.sub(r"FixedPcdGet64\s*\([^)]+\)", "0x580000000", text)
    text = re.sub(r"FixedPcdGet32\s*\([^)]+\)", "0x0", text)
    out = workdir / f"{src.parent.parent.name}_{src.name}"
    if re.search(r"^\s*#(if|ifdef|ifndef)\b", text, flags=re.MULTILINE):
        raw = workdir / f"{src.parent.parent.name}_{src.stem}_raw.asl"
        raw.write_text(text, encoding="utf-8")
        pp = subprocess.run(
            ["clang", "-E", "-x", "c", "-P", "-DNTASI_ENABLE_XHC2=0", str(raw)],
            text=True,
            capture_output=True,
        )
        if pp.returncode != 0:
            raise AssertionError(f"clang -E failed for {src}:\n{pp.stderr}")
        out.write_text(pp.stdout, encoding="utf-8")
    else:
        out.write_text(text, encoding="utf-8")
    return out


def compile_and_disassemble_asl(iasl: str, src: Path, workdir: Path) -> tuple[bytes, str]:
    prepared = prepare_asl_for_iasl(src, workdir)
    prefix = workdir / prepared.stem
    comp = subprocess.run(
        [iasl, "-p", str(prefix), str(prepared)],
        text=True,
        capture_output=True,
    )
    combined = comp.stdout + comp.stderr
    if comp.returncode != 0:
        raise AssertionError(f"iasl failed for {src}:\n{combined}")
    if re.search(r"0 Errors,\s*[1-9]\d*\s*Warnings", combined):
        raise AssertionError(f"iasl emitted warnings for {src}:\n{combined}")
    aml = prefix.with_suffix(".aml").read_bytes()
    dis_prefix = workdir / f"{prepared.stem}_dis"
    dis = subprocess.run(
        [iasl, "-d", "-p", str(dis_prefix), str(prefix.with_suffix(".aml"))],
        text=True,
        capture_output=True,
    )
    if dis.returncode != 0:
        raise AssertionError(f"iasl -d failed for {src}:\n{dis.stdout}\n{dis.stderr}")
    return aml, dis_prefix.with_suffix(".dsl").read_text(encoding="utf-8")


def extract_block(text: str, start_idx: int) -> str:
    brace = text.index("{", start_idx)
    depth = 0
    for idx in range(brace, len(text)):
        if text[idx] == "{":
            depth += 1
        elif text[idx] == "}":
            depth -= 1
            if depth == 0:
                return text[start_idx : idx + 1]
    raise AssertionError("unterminated block in disassembled ASL")


def parse_gas_buffers(block: str) -> list[tuple[int, int, int, int, int]]:
    """Decode every 17-byte Generic Register Descriptor Buffer (0x11) in block."""
    out = []
    for bm in re.finditer(r"Buffer\s*\(0x11\)\s*\{", block):
        buf_blk = extract_block(block, bm.start())
        body = buf_blk[buf_blk.index("{") + 1 : -1]
        # Strip inline // and /* */ comments before reading hex bytes.
        cleaned = re.sub(r"/\*.*?\*/", "", body, flags=re.S)
        cleaned = re.sub(r"//[^\n]*", "", cleaned)
        raw = bytes(int(h, 16) for h in re.findall(r"0x([0-9A-Fa-f]{2})", cleaned))
        if len(raw) == 17 and raw[0:3] == b"\x82\x0c\x00" and raw[15:17] == b"\x79\x00":
            space_id, bit_width, bit_offset, access_size, addr = struct.unpack_from(
                "<BBBBQ", raw, 3
            )
            out.append((space_id, bit_width, bit_offset, access_size, addr))
    return out


def validate_plpi_and_cpu_lpi(case: unittest.TestCase, label: str, dsl: str) -> None:
    plpi_match = re.search(r"Name\s*\(PLPI,\s*Package", dsl)
    case.assertIsNotNone(plpi_match, f"{label}: missing Name (PLPI, Package ...)")
    plpi = extract_block(dsl, plpi_match.start())

    # Inspect each LPI state's 3 GAS descriptors:
    #   [0] EntryMethod (must be FFixedHW = 0x7F, BitWidth=32, Offset=0, AccessSize in (3, 4))
    #   [1] ResidencyCounter (NULL SystemMemory)
    #   [2] UsageCounter (NULL SystemMemory)
    state_matches = list(re.finditer(r"Package\s*\(0x0A\)\s*\{", plpi))
    case.assertGreaterEqual(
        len(state_matches), 2, f"{label}: expected >= 2 LPI states in PLPI"
    )
    entry_addrs = []
    for s_idx, sm in enumerate(state_matches):
        state_blk = extract_block(plpi, sm.start())
        gas_list = parse_gas_buffers(state_blk)
        case.assertGreaterEqual(
            len(gas_list), 3, f"{label}: LPI state {s_idx} missing GAS Register descriptors"
        )
        space_id, bit_width, bit_offset, access_size, addr = gas_list[0]
        case.assertEqual(
            space_id,
            0x7F,
            f"{label}: LPI state {s_idx} entry method must be FFixedHW (0x7F), got space_id=0x{space_id:02x}",
        )
        case.assertEqual(bit_width, 32, f"{label}: LPI state {s_idx} bit_width != 32")
        case.assertEqual(bit_offset, 0, f"{label}: LPI state {s_idx} bit_offset != 0")
        case.assertIn(
            access_size, (3, 4), f"{label}: LPI state {s_idx} access_size {access_size} invalid"
        )
        entry_addrs.append(addr)
        if addr != 0xFFFFFFFF:
            # Verify PSCI 1.1 original power_state contract (hv_psci_suspend.h).
            case.assertEqual(
                addr & 0xFCFE0000,
                0,
                f"{label}: LPI PSCI power_state {addr:#x} sets reserved bits",
            )
            level = (addr >> 24) & 0x3
            case.assertLessEqual(
                level, 2, f"{label}: LPI PSCI power_state {addr:#x} level > 2"
            )

    case.assertIn(0xFFFFFFFF, entry_addrs, f"{label}: PLPI missing WFI (0xFFFFFFFF)")
    case.assertIn(
        0x00010000,
        entry_addrs,
        f"{label}: PLPI missing CorePowerDown (0x00010000)",
    )

    # Every ACPI0007 Device must carry an active Method (_LPI) returning PLPI.
    cpu_devs = 0
    for dm in re.finditer(r"Device\s*\(([A-Z0-9_]{4})\)\s*\{", dsl):
        blk = extract_block(dsl, dm.start())
        blk_nc = re.sub(r"/\*.*?\*/", "", blk, flags=re.S)
        blk_nc = re.sub(r"//[^\n]*", "", blk_nc)
        # Only inspect leaf processor devices (not parent containers that hold them).
        if re.search(r'Name\s*\(\s*_HID\s*,\s*"ACPI0007"\s*\)', blk_nc) and blk_nc.count("Device (") == 1:
            cpu_devs += 1
            case.assertRegex(
                blk_nc,
                r"Method\s*\(\s*_LPI\s*,\s*0\s*,\s*NotSerialized\s*\)\s*\{\s*Return\s*\(\s*PLPI\s*\)\s*\}",
                f"{label}: CPU {dm.group(1)} missing Method (_LPI) returning PLPI",
            )
    case.assertGreater(cpu_devs, 0, f"{label}: found no ACPI0007 processor devices")


class TestLps0AndLpi(unittest.TestCase):
    def test_lps0_publisher_wiring_and_inf(self) -> None:
        self.assertTrue(LPS0_C.is_file(), f"missing {LPS0_C}")
        self.assertTrue(LPS0_H.is_file(), f"missing {LPS0_H}")
        inf_text = ACPI_PLATFORM_INF.read_text(encoding="utf-8")
        self.assertIn("AuraLps0Publisher.c", inf_text)
        self.assertIn("AuraLps0Publisher.h", inf_text)
        src_text = ACPI_PLATFORM_C.read_text(encoding="utf-8")
        self.assertIn('#include "AuraLps0Publisher.h"', src_text)
        self.assertIn("AuraInstallLps0Table (AcpiTable)", src_text)

    def test_fadt_s0ix_policy_explicitly_clears_and_sets(self) -> None:
        src = ACPI_PLATFORM_C.read_text(encoding="utf-8")
        start = src.index("\nAppleApplyS0ixPolicy (\n")
        end = src.index("\n}\n", start) + 3
        fn = src[start:end]
        self.assertIn("Fadt->Flags |= EFI_ACPI_6_3_LOW_POWER_S0_IDLE_CAPABLE", fn)
        self.assertIn("Fadt->Flags &= ~EFI_ACPI_6_3_LOW_POWER_S0_IDLE_CAPABLE", fn)
        call = "AppleApplyS0ixPolicy ((EFI_ACPI_DESCRIPTION_HEADER *)CurrentTable);"
        cksum = "AppleAcpiPlatformChecksum ((UINT8 *)CurrentTable"
        self.assertEqual(src.count(call), 4)
        self.assertEqual(src.count(call), src.count(cksum))

    def test_lps0_host_gating_and_iasl_roundtrip(self) -> None:
        iasl = find_iasl()
        if iasl is None:
            self.skipTest("iasl is not installed")
        self.assertTrue(LPS0_C.is_file(), f"missing {LPS0_C}")
        self.assertTrue(LPS0_H.is_file(), f"missing {LPS0_H}")

        with tempfile.TemporaryDirectory(prefix="aura-lps0-test-") as tmp:
            td = Path(tmp)
            # Strip angle-bracket EDK2 includes and inline AuraLps0Publisher.h.
            h_lines = [
                ln
                for ln in LPS0_H.read_text(encoding="utf-8").splitlines()
                if not re.match(r"\s*#include\s+<", ln)
            ]
            c_lines = []
            for ln in LPS0_C.read_text(encoding="utf-8").splitlines():
                if re.match(r"\s*#include\s+<", ln):
                    continue
                if re.match(r'\s*#include\s+"AuraLps0Publisher\.h"', ln):
                    c_lines.extend(h_lines)
                    continue
                c_lines.append(ln)
            (td / "lps0_unit.c").write_text("\n".join(c_lines) + "\n", encoding="utf-8")
            harness = td / "harness.c"
            harness.write_text(LPS0_HOST_HARNESS, encoding="utf-8")
            exe = td / "lps0_test"
            comp = subprocess.run(
                [
                    "clang",
                    "-std=c17",
                    "-O1",
                    "-g",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-fsanitize=address,undefined",
                    "-fno-omit-frame-pointer",
                    "-I",
                    str(td),
                    str(harness),
                    "-o",
                    str(exe),
                ],
                text=True,
                capture_output=True,
            )
            self.assertEqual(
                comp.returncode, 0, f"host compile failed:\n{comp.stdout}\n{comp.stderr}"
            )

            aml_path = td / "AURALPS0.aml"
            run = subprocess.run([str(exe), str(aml_path)], text=True, capture_output=True)
            self.assertEqual(
                run.returncode, 0, f"host run failed:\n{run.stdout}\n{run.stderr}"
            )

            aml = aml_path.read_bytes()
            self.assertGreaterEqual(len(aml), 36)
            sig, length, rev, _cksum, oem_id, oem_tid = struct.unpack_from(
                "<4sIBB6s8s", aml, 0
            )
            self.assertEqual(sig, b"SSDT")
            self.assertEqual(length, len(aml))
            self.assertEqual(rev, 2)
            self.assertEqual(oem_id, b"AURORA")
            self.assertEqual(oem_tid, b"AURALPS0")
            self.assertEqual(sum(aml) & 0xFF, 0, "AURALPS0 checksum invalid")

            dis_prefix = td / "AURALPS0_dis"
            dis = subprocess.run(
                [iasl, "-d", "-p", str(dis_prefix), str(aml_path)],
                text=True,
                capture_output=True,
            )
            self.assertEqual(
                dis.returncode, 0, f"iasl -d failed:\n{dis.stdout}\n{dis.stderr}"
            )
            dsl_path = dis_prefix.with_suffix(".dsl")
            dsl = dsl_path.read_text(encoding="utf-8")
            for required in (
                "Scope (\\_SB)",
                "Device (LPS0)",
                'EisaId ("PNP0D80")',
                "Name (_UID, One)",
                "Name (DOFC, Zero)",
                "Name (DONC, Zero)",
                "Name (ENTC, Zero)",
                "Name (EXTC, Zero)",
                "Method (_STA, 0, NotSerialized)",
                "Return (0x0F)",
                "Method (_DSM, 4, Serialized)",
                'ToUUID ("c4eb40a0-6cd2-11e2-bcfd-0800200c9a66")',
                "0x7B",
                "Package (0x00)",
                "DOFC++",
                "DONC++",
                "ENTC++",
                "EXTC++",
            ):
                self.assertIn(required, dsl, f"AURALPS0 disassembly missing: {required}")

            # Round-trip recompile the disassembled DSL cleanly.
            re_prefix = td / "AURALPS0_re"
            recomp = subprocess.run(
                [iasl, "-p", str(re_prefix), str(dsl_path)],
                text=True,
                capture_output=True,
            )
            combined = recomp.stdout + recomp.stderr
            self.assertEqual(recomp.returncode, 0, f"iasl round-trip failed:\n{combined}")
            self.assertNotRegex(combined, r"0 Errors,\s*[1-9]\d*\s*Warnings")

    def test_j813_dsdt_lpi_and_pwrb(self) -> None:
        iasl = find_iasl()
        if iasl is None:
            self.skipTest("iasl is not installed")
        j813 = ROOT / "Platform/J813BoardPkg/AcpiTables/DSDT.asl"
        with tempfile.TemporaryDirectory(prefix="aura-j813-lpi-") as tmp:
            _, dsl = compile_and_disassemble_asl(iasl, j813, Path(tmp))
            validate_plpi_and_cpu_lpi(self, "J813BoardPkg/DSDT.asl", dsl)
            self.assertIn("Device (PWRB)", dsl)
            self.assertIn('EisaId ("PNP0C0C")', dsl)

    def test_j516c_t6031_cpus_lpi(self) -> None:
        iasl = find_iasl()
        if iasl is None:
            self.skipTest("iasl is not installed")
        t6031 = ROOT / "Silicon/Apple/T6031FamilyPkg/AcpiTables/Cpus.asl"
        with tempfile.TemporaryDirectory(prefix="aura-t6031-lpi-") as tmp:
            _, dsl = compile_and_disassemble_asl(iasl, t6031, Path(tmp))
            validate_plpi_and_cpu_lpi(self, "T6031FamilyPkg/Cpus.asl", dsl)
            self.assertEqual(dsl.count('"ACPI0007"'), 16)

    def test_all_soc_cpus_asl_unified_lpi_and_no_dsdt_plpi_collision(self) -> None:
        iasl = find_iasl()
        if iasl is None:
            self.skipTest("iasl is not installed")
        with tempfile.TemporaryDirectory(prefix="aura-soc-lpi-") as tmp:
            td = Path(tmp)
            for cpus_asl in SOC_CPUS_ASLS:
                with self.subTest(file=str(cpus_asl.relative_to(ROOT))):
                    _, dsl = compile_and_disassemble_asl(iasl, cpus_asl, td)
                    validate_plpi_and_cpu_lpi(self, str(cpus_asl.relative_to(ROOT)), dsl)
                    if cpus_asl.parent.parent.name == "T6030FamilyPkg":
                        self.assertIn("Name (CMAS, 0x0FFF)", dsl)
        # Ensure no DSDT paired with Cpus.asl defines \_SB.PLPI (AE_ALREADY_EXISTS).
        for dsdt in CPUS_PAIRED_DSDTS:
            with self.subTest(paired_dsdt=str(dsdt.relative_to(ROOT))):
                self.assertNotRegex(
                    dsdt.read_text(encoding="utf-8"),
                    r"\bName\s*\(\s*PLPI\b",
                    f"{dsdt} must not collide with Cpus.asl on \\_SB.PLPI",
                )

    def test_board_dsdts_unified_lpi(self) -> None:
        iasl = find_iasl()
        if iasl is None:
            self.skipTest("iasl is not installed")
        with tempfile.TemporaryDirectory(prefix="aura-board-lpi-") as tmp:
            td = Path(tmp)
            for dsdt in BOARD_CPU_DSDTS:
                with self.subTest(file=str(dsdt.relative_to(ROOT))):
                    _, dsl = compile_and_disassemble_asl(iasl, dsdt, td)
                    validate_plpi_and_cpu_lpi(self, str(dsdt.relative_to(ROOT)), dsl)


if __name__ == "__main__":
    unittest.main()
