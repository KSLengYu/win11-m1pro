#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Byte-anchored contract for where Windows gets the CPU speed it displays.

Every assertion here is a decoded instruction from the pinned Windows 26200.8037
kernel, `build/m2-pro-readiness/crash-0x109-20260727/ntoskrnl.exe`
(SHA-256 e149ebcd...548a748).  Public-PDB names are used only as labels; the
facts are the bytes at the cited RVAs.

The chain these tests pin down, for the J414s "Task Manager shows ~0.03 GHz"
investigation:

    HalpCycleCounterDiscover  (RVA 0x0049fb48)
        registers a HAL timer whose KnownType is 10 (0xa) and whose
        QueryCounter routine is `mrs x0, PMCCNTR_EL0` (RVA 0x00203fd0).
        Its CounterFrequency is registered as 0 and is *measured* later.

    HalpGitDiscover           (RVA 0x0049f2e8)
        registers the ARM architectural timer with KnownType 11 (0xb) and
        CounterFrequency = CNTFRQ_EL0.

    HalpTimerSaveProcessorFrequency (RVA 0x00488a20)
        asks HalpFindTimer for KnownType **10**, i.e. the PMU cycle counter --
        never the architectural timer -- and stores
            KPRCB.MHz (+0x774)                   = (freq + 500000) / 1000000
            KPRCB.CycleCounterFrequency (+0x778) = freq

    CmpAddProcessorConfigurationEntry (RVA 0x00798558)
        writes HKLM\\HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\<n>\\~MHz
        from KPRCB.MHz, and *skips the write entirely when it is zero*.

    PopProcessorInformation   (RVA 0x008c4350)
        fills PROCESSOR_POWER_INFORMATION.MaxMhz from
        KPRCB.PowerState.CheckContext.Domain->NominalFrequency (+0x1c0), and
        falls back to KPRCB.MHz when there is no PPM perf domain.

The load-bearing falsification: CNTFRQ_EL0 (24 MHz on Apple silicon) reaches
only the KnownType-11 timer, so it can never become `~MHz`.
"""

import hashlib
import struct
import unittest
from pathlib import Path


REPO = Path(__file__).resolve().parents[1]
KERNEL = REPO / "build" / "m2-pro-readiness" / "crash-0x109-20260727" / "ntoskrnl.exe"
KERNEL_SHA256 = "e149ebcd3e625e85e5ef6fdfe0f40cb29a3f70f96a342d54b8ffe73bb548a748"

# RVAs resolved from .pdata plus the GUID-matched public PDB (corroboration
# only -- every one is re-checked against instruction bytes below).
RVA_HALP_TIMER_SAVE_PROCESSOR_FREQUENCY = 0x00488A20
RVA_HALP_FIND_TIMER = 0x00485FA8
RVA_HALP_CYCLE_COUNTER_DISCOVER = 0x0049FB48
RVA_HALP_GIT_DISCOVER = 0x0049F2E8
RVA_READ_TIME_STAMP_COUNTER = 0x00203FD0
RVA_CMP_ADD_PROCESSOR_CONFIGURATION_ENTRY = 0x00798558
RVA_CMP_ADD_PROCESSOR_CONFIGURATION_ENTRY_END = 0x00798730
RVA_POP_PROCESSOR_INFORMATION = 0x008C4350
RVA_MHZ_STRING = 0x00B82270

# KPRCB field offsets (public PDB `_KPRCB`: MHz @ 1908, CycleCounterFrequency
# @ 1912; PowerState @ 5120 with PROC_PERF_CHECK_CONTEXT.Domain @ +336).
KPRCB_MHZ = 0x774
KPRCB_CYCLE_COUNTER_FREQUENCY = 0x778
KPRCB_PERF_CHECK_CONTEXT_DOMAIN = 0x1550
PROC_PERF_DOMAIN_NOMINAL_FREQUENCY = 0x1C0

# HAL timer KnownType values, read out of each registrant's descriptor+0x88.
KNOWN_TYPE_CYCLE_COUNTER = 10
KNOWN_TYPE_GENERIC_INTERRUPT_TIMER = 11

MRS_PMCCNTR_EL0_X0 = 0xD53B9D00
MRS_CNTFRQ_EL0_MASK = 0xFFFFFFE0
MRS_CNTFRQ_EL0 = 0xD53BE000

CODE_SECTIONS = {
    ".text", "PAGE", "PAGELK", "POOLCODE", "PAGEKD", "INIT", "INITKDBG",
    "PAGEVRFY",
}


def _sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


class Image:
    """Just enough PE to map RVAs to bytes."""

    def __init__(self, path):
        self.data = path.read_bytes()
        lfanew = struct.unpack_from("<I", self.data, 0x3C)[0]
        if self.data[lfanew:lfanew + 4] != b"PE\0\0":
            raise ValueError("not a PE image")
        machine, sections = struct.unpack_from("<HH", self.data, lfanew + 4)
        if machine != 0xAA64:
            raise ValueError(f"expected ARM64 image, got machine {machine:#x}")
        opt_size = struct.unpack_from("<H", self.data, lfanew + 20)[0]
        opt = lfanew + 24
        self.image_base = struct.unpack_from("<Q", self.data, opt + 24)[0]
        first = opt + opt_size
        self.sections = []
        for index in range(sections):
            entry = first + 40 * index
            name = self.data[entry:entry + 8].rstrip(b"\0").decode()
            vsize, vaddr, rsize, raw = struct.unpack_from("<IIII", self.data, entry + 8)
            self.sections.append((name, vaddr, vsize, raw, rsize))

    def offset(self, rva):
        for _name, vaddr, vsize, raw, _rsize in self.sections:
            if vaddr <= rva < vaddr + vsize:
                return raw + (rva - vaddr)
        raise KeyError(f"RVA {rva:#x} is not mapped")

    def word(self, rva):
        return struct.unpack_from("<I", self.data, self.offset(rva))[0]

    def words(self, rva, count):
        return [self.word(rva + 4 * i) for i in range(count)]

    def utf16(self, rva, limit=64):
        offset = self.offset(rva)
        out = []
        for index in range(limit):
            unit = struct.unpack_from("<H", self.data, offset + 2 * index)[0]
            if unit == 0:
                break
            out.append(chr(unit))
        return "".join(out)

    def code_words(self):
        """Yield (rva, instruction) for every aligned word in executable data."""
        for name, vaddr, vsize, raw, rsize in self.sections:
            if name not in CODE_SECTIONS:
                continue
            count = min(vsize, rsize) // 4
            for index in range(count):
                yield vaddr + 4 * index, struct.unpack_from("<I", self.data, raw + 4 * index)[0]


def _bl_target(rva, instruction):
    if instruction & 0xFC000000 != 0x94000000:
        return None
    imm = instruction & 0x03FFFFFF
    if imm & (1 << 25):
        imm -= 1 << 26
    return rva + imm * 4


def _adrp_page(rva, instruction):
    if instruction & 0x9F000000 != 0x90000000:
        return None
    immlo = (instruction >> 29) & 3
    immhi = (instruction >> 5) & 0x7FFFF
    imm = (immhi << 2) | immlo
    if imm & (1 << 20):
        imm -= 1 << 21
    return ((rva & ~0xFFF) + (imm << 12)) & ((1 << 64) - 1)


def _str_imm_word(instruction):
    """Decode `str Wt, [Xn, #imm]`; return (rt, rn, imm) or None."""
    if instruction & 0xFFC00000 != 0xB9000000:
        return None
    return instruction & 31, (instruction >> 5) & 31, ((instruction >> 10) & 0xFFF) * 4


def _ldr_imm_word(instruction):
    if instruction & 0xFFC00000 != 0xB9400000:
        return None
    return instruction & 31, (instruction >> 5) & 31, ((instruction >> 10) & 0xFFF) * 4


def _str_imm_dword(instruction):
    if instruction & 0xFFC00000 != 0xF9000000:
        return None
    return instruction & 31, (instruction >> 5) & 31, ((instruction >> 10) & 0xFFF) * 8


def _movz_imm(instruction):
    """Decode `movz Wd/Xd, #imm16` (no shift); return (rd, imm) or None."""
    if instruction & 0x7F800000 != 0x52800000:
        return None
    return instruction & 31, (instruction >> 5) & 0xFFFF


def _descriptor_known_type(image, start, end, descriptor_base):
    """Return the constant stored into <descriptor>+0x88 (HAL_TIMER KnownType)."""
    words = image.words(start, (end - start) // 4)
    slot = descriptor_base + 0x88
    for index, instruction in enumerate(words):
        decoded = _str_imm_word(instruction) or (
            (lambda d: d and (d[0], d[1], d[2]))(_str_imm_dword(instruction))
        )
        if not decoded:
            continue
        rt, rn, imm = decoded
        if rn != 31 or imm != slot:
            continue
        for back in range(index - 1, max(-1, index - 12), -1):
            prior = words[back]
            if prior & 0x7F800000 == 0x52800000 and prior & 31 == rt:
                return (prior >> 5) & 0xFFFF
            if prior & 0x7F800000 == 0xD2800000 and prior & 31 == rt:
                return (prior >> 5) & 0xFFFF
    return None


@unittest.skipUnless(KERNEL.is_file(), f"pinned kernel not present: {KERNEL}")
class WindowsCpuFrequencySourceTests(unittest.TestCase):
    """The displayed CPU speed comes from the PMU cycle counter, not CNTFRQ."""

    @classmethod
    def setUpClass(cls):
        cls.image = Image(KERNEL)

    def test_pinned_kernel_identity(self):
        self.assertEqual(_sha256(KERNEL), KERNEL_SHA256)

    def test_processor_frequency_is_taken_from_known_type_ten(self):
        """HalpTimerSaveProcessorFrequency selects the cycle counter, KnownType 10."""
        base = RVA_HALP_TIMER_SAVE_PROCESSOR_FREQUENCY
        words = self.image.words(base, 24)

        movz = [(i, _movz_imm(w)) for i, w in enumerate(words)]
        selectors = [d for _i, d in movz if d and d[0] == 0]
        self.assertIn(
            (0, KNOWN_TYPE_CYCLE_COUNTER), selectors,
            "expected `movz w0, #10` (the HalpFindTimer KnownType argument)",
        )

        targets = [_bl_target(base + 4 * i, w) for i, w in enumerate(words)]
        self.assertIn(
            RVA_HALP_FIND_TIMER, targets,
            "expected a call to HalpFindTimer from HalpTimerSaveProcessorFrequency",
        )

    def test_processor_frequency_rounds_the_measured_hz_to_mhz(self):
        """MHz = (CounterFrequency + 500000) / 1000000, then stored to KPRCB."""
        base = RVA_HALP_TIMER_SAVE_PROCESSOR_FREQUENCY
        words = self.image.words(base, 24)

        # add x8, x8, #0x7a, lsl #12   (+499712)
        # add x8, x8, #0x120           (+288)   => +500000 exactly
        self.assertIn(0x9141E908, words, "missing the +499712 rounding term")
        self.assertIn(0x91048108, words, "missing the +288 rounding term")

        stores = [_str_imm_word(w) for w in words]
        self.assertTrue(
            any(s and s[2] == KPRCB_MHZ for s in stores),
            "HalpTimerSaveProcessorFrequency must store KPRCB.MHz (+0x774)",
        )
        dstores = [_str_imm_dword(w) for w in words]
        self.assertTrue(
            any(s and s[2] == KPRCB_CYCLE_COUNTER_FREQUENCY for s in dstores),
            "HalpTimerSaveProcessorFrequency must store KPRCB.CycleCounterFrequency",
        )

    def test_cycle_counter_timer_is_pmccntr_and_known_type_ten(self):
        known_type = _descriptor_known_type(
            self.image, RVA_HALP_CYCLE_COUNTER_DISCOVER,
            RVA_HALP_CYCLE_COUNTER_DISCOVER + 0x80, descriptor_base=0x20,
        )
        self.assertEqual(known_type, KNOWN_TYPE_CYCLE_COUNTER)
        self.assertEqual(
            self.image.word(RVA_READ_TIME_STAMP_COUNTER), MRS_PMCCNTR_EL0_X0,
            "the KnownType-10 QueryCounter routine must be `mrs x0, PMCCNTR_EL0`",
        )

    def test_architectural_timer_is_a_different_known_type(self):
        """CNTFRQ_EL0 belongs to KnownType 11, which the MHz path never selects."""
        known_type = _descriptor_known_type(
            self.image, RVA_HALP_GIT_DISCOVER, RVA_HALP_GIT_DISCOVER + 0x200,
            descriptor_base=0x50,
        )
        self.assertEqual(known_type, KNOWN_TYPE_GENERIC_INTERRUPT_TIMER)
        self.assertNotEqual(
            known_type, KNOWN_TYPE_CYCLE_COUNTER,
            "a 24 MHz CNTFRQ_EL0 must not be reachable as the processor frequency",
        )

    def test_cntfrq_is_only_read_by_the_generic_timer_plugins(self):
        """Falsifier: if CNTFRQ_EL0 were read near the MHz writer, 24 MHz could leak in."""
        readers = [
            rva for rva, word in self.image.code_words()
            if word & MRS_CNTFRQ_EL0_MASK == MRS_CNTFRQ_EL0
        ]
        self.assertTrue(readers, "expected at least one CNTFRQ_EL0 read (positive control)")
        save = RVA_HALP_TIMER_SAVE_PROCESSOR_FREQUENCY
        self.assertFalse(
            [rva for rva in readers if save <= rva < save + 0x80],
            "HalpTimerSaveProcessorFrequency must not read CNTFRQ_EL0",
        )
        find = RVA_HALP_FIND_TIMER
        self.assertFalse(
            [rva for rva in readers if find <= rva < find + 0xC8],
            "HalpFindTimer must not read CNTFRQ_EL0",
        )

    def test_mhz_registry_value_is_written_from_the_prcb(self):
        """`~MHz` has one code reference, and it loads KPRCB.MHz."""
        self.assertEqual(self.image.utf16(RVA_MHZ_STRING), "~MHz")

        page = RVA_MHZ_STRING & ~0xFFF
        referrers = [
            rva for rva, word in self.image.code_words()
            if _adrp_page(rva, word) == page
        ]
        inside = [
            rva for rva in referrers
            if RVA_CMP_ADD_PROCESSOR_CONFIGURATION_ENTRY
            <= rva < RVA_CMP_ADD_PROCESSOR_CONFIGURATION_ENTRY_END
        ]
        self.assertTrue(
            inside,
            "the `~MHz` string page must be addressed from CmpAddProcessorConfigurationEntry",
        )

        span = (
            RVA_CMP_ADD_PROCESSOR_CONFIGURATION_ENTRY_END
            - RVA_CMP_ADD_PROCESSOR_CONFIGURATION_ENTRY
        ) // 4
        words = self.image.words(RVA_CMP_ADD_PROCESSOR_CONFIGURATION_ENTRY, span)
        loads = [_ldr_imm_word(w) for w in words]
        self.assertTrue(
            any(load and load[2] == KPRCB_MHZ for load in loads),
            "CmpAddProcessorConfigurationEntry must read KPRCB.MHz (+0x774)",
        )

    def test_mhz_registry_write_is_skipped_when_the_prcb_value_is_zero(self):
        """A missing `~MHz` on the machine therefore means KPRCB.MHz == 0."""
        span = (
            RVA_CMP_ADD_PROCESSOR_CONFIGURATION_ENTRY_END
            - RVA_CMP_ADD_PROCESSOR_CONFIGURATION_ENTRY
        ) // 4
        words = self.image.words(RVA_CMP_ADD_PROCESSOR_CONFIGURATION_ENTRY, span)
        guarded = False
        for index, word in enumerate(words[:-1]):
            load = _ldr_imm_word(word)
            if not load or load[2] != KPRCB_MHZ:
                continue
            following = words[index + 1]
            # cbz Wt, label  ->  0x34000000 | (imm19 << 5) | Rt
            if following & 0xFF000000 == 0x34000000 and following & 31 == load[0]:
                guarded = True
        self.assertTrue(guarded, "expected `cbz` guarding the ~MHz write")

    def test_processor_power_information_prefers_the_ppm_domain(self):
        """PROCESSOR_POWER_INFORMATION.MaxMhz: Domain->NominalFrequency, else KPRCB.MHz."""
        words = self.image.words(RVA_POP_PROCESSOR_INFORMATION, 0x80)
        dloads = [
            w for w in words
            if w & 0xFFC00000 == 0xF9400000
            and ((w >> 10) & 0xFFF) * 8 == KPRCB_PERF_CHECK_CONTEXT_DOMAIN
        ]
        self.assertTrue(
            dloads,
            "PopProcessorInformation must load KPRCB.PowerState.CheckContext.Domain",
        )
        loads = [_ldr_imm_word(w) for w in words]
        self.assertTrue(
            any(load and load[2] == PROC_PERF_DOMAIN_NOMINAL_FREQUENCY for load in loads),
            "PopProcessorInformation must read PROC_PERF_DOMAIN.NominalFrequency",
        )
        self.assertTrue(
            any(load and load[2] == KPRCB_MHZ for load in loads),
            "PopProcessorInformation must fall back to KPRCB.MHz",
        )


if __name__ == "__main__":
    unittest.main()
