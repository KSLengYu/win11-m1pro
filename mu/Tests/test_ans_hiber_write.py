#!/usr/bin/env python3
# Copyright (c) 2026 Aurora Silicon
# SPDX-License-Identifier: MIT

"""Run AppleNANDStorageDxe's write allowlist scan over synthetic GPT disks.

AnsScanEspWriteRanges decides which LBA ranges the UEFI Block I/O may write.
The ESP is always writable. Windows hibernation needs one more range: winresume
marks hiberfil.sys consumed through that Block I/O. If the write is refused,
every later boot tries to resume the same image again. Writes to the NTFS volume
are a one-way risk, so they are allowed only when:

  W1  aura published /chosen/aura,windows-hiber-write-v1 as a 4-byte 1 (its
      opt-in winhib=1 boot). An absent, zero, other or 2-byte marker leaves the
      volume read-only;
  W2  the volume is a Microsoft basic-data partition whose first block is an
      NTFS boot sector (a FAT or blank basic-data partition does not count);
  W3  exactly one such volume exists. Two NTFS data volumes leave both read-only;
  W4  it overlaps no other GPT entry;
  W5  a write range slot is still free after the ESPs. A full table leaves it
      read-only, and the ESP ranges stay intact;
  W6  writes stay inside the volume: a request that crosses its end is
      refused, and so is one to another partition.

The functions are cut from the driver source verbatim, so this exercises the
code that ships.
"""

from __future__ import annotations

import json
import re
import shutil
import struct
import subprocess
import tempfile
import unittest
import uuid
import zlib
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
DRIVER = REPO / "Silicon/Apple/AppleSiliconPkg/Drivers/AppleNANDStorageDxe/AppleNANDStorageDxe.c"
HARNESS = REPO / "Tests" / "test_ans_hiber_write.c"
FUNCTIONS = ("AnsCrc32Matches", "AnsGptHeaderCrcValid", "AnsGptEntryOverlapsAnother",
             "AnsHiberWriteRequested", "AnsIsNtfsBootSector", "AnsLbaRangeInEsp",
             "AnsScanEspWriteRanges")

BS = 4096
BLOCKS = 1 << 20                      # 4 GiB disk
ESP = uuid.UUID("C12A7328-F81F-11D2-BA4B-00A0C93EC93B")
BASIC = uuid.UUID("EBD0A0A2-B9E5-4433-87C0-68B6B72699C7")
LINUX = uuid.UUID("0FC63DAF-8483-4772-8E79-3D69D8477DE4")
FIRST, LAST = 6, BLOCKS - 6


def extract(source: str) -> str:
    out = []
    for name in FUNCTIONS:
        head = source.index(f"\n{name} (\n") + 1
        while True:
            prev = source.rindex("\n", 0, head - 1) + 1
            if not re.fullmatch(r"[A-Z_ ]+", source[prev:head - 1]):
                break
            head = prev
        tail = source.index("\n}\n", head) + 3
        out.append(source[head:tail])
    return "\n".join(out)


def ntfs(sector=512):
    b = bytearray(BS)
    b[0:3] = b"\xeb\x52\x90"
    b[3:11] = b"NTFS    "
    struct.pack_into("<H", b, 11, sector)
    b[510:512] = b"\x55\xaa"
    return bytes(b)


def fat32():
    b = bytearray(BS)
    b[3:11] = b"MSDOS5.0"
    b[82:90] = b"FAT32   "
    b[510:512] = b"\x55\xaa"
    return bytes(b)


def disk(parts, path):
    """parts: [(type uuid, start, end, first block bytes or None)]."""
    entries = bytearray(128 * 128)
    blocks = {}
    for i, (kind, start, end, boot) in enumerate(parts):
        struct.pack_into("<16s16sQQQ", entries, i * 128, kind.bytes_le, uuid.uuid4().bytes_le, start, end, 0)
        if boot is not None:
            blocks[start] = boot
    hdr = bytearray(struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92, 0, 0, 1, BLOCKS - 1,
                                FIRST, LAST, uuid.uuid4().bytes_le, 2, 128, 128, zlib.crc32(entries)))
    struct.pack_into("<I", hdr, 16, zlib.crc32(hdr))
    blocks[1] = bytes(hdr) + bytes(BS - len(hdr))
    for n in range(4):
        blocks[2 + n] = bytes(entries[n * BS:(n + 1) * BS])
    with open(path, "wb") as f:
        f.write(struct.pack("<IQ", BS, BLOCKS))
        for lba, data in sorted(blocks.items()):
            f.write(struct.pack("<Q", lba) + data)


ESP_P = (ESP, 0x100, 0x1FFF, fat32())
WIN_P = (BASIC, 0x2000, 0x7FFFF, ntfs())
LINUX_P = (LINUX, 0x80000, 0xEFFFF, None)


class TestAnsHiberWrite(unittest.TestCase):
    binary: Path
    tmp: tempfile.TemporaryDirectory

    @classmethod
    def setUpClass(cls) -> None:
        cc = shutil.which("clang") or shutil.which("cc") or shutil.which("gcc")
        if cc is None:
            raise unittest.SkipTest("no host C compiler")
        cls.tmp = tempfile.TemporaryDirectory()
        work = Path(cls.tmp.name)
        (work / "scan.inc").write_text(extract(DRIVER.read_text(encoding="utf-8")))
        cls.binary = work / "scan"
        flags = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-I", str(work)]
        if "clang" in Path(cc).name:
            flags += ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
        r = subprocess.run([cc, *flags, str(HARNESS), "-o", str(cls.binary)], capture_output=True, text=True)
        if r.returncode:
            raise AssertionError("harness build failed:\n" + r.stdout + r.stderr)

    @classmethod
    def tearDownClass(cls) -> None:
        cls.tmp.cleanup()

    def scan(self, parts, marker, probes=()):
        img = Path(self.tmp.name) / "disk.img"
        disk(parts, img)
        r = subprocess.run([str(self.binary), str(img), marker, *[f"{a}:{b}" for a, b in probes]],
                           capture_output=True, text=True, timeout=30)
        self.assertEqual(r.returncode, 0, r.stderr)
        return json.loads(r.stdout)

    def ranges(self, got):
        return [tuple(x) for x in got["ranges"]]

    def test_w1_marker_gates_ntfs(self):
        for marker in ("absent", "0", "2", "short"):
            with self.subTest(marker=marker):
                got = self.scan([ESP_P, WIN_P, LINUX_P], marker)
                self.assertEqual(self.ranges(got), [(0x100, 0x1FFF)])
                self.assertFalse(any("hibernation" in t for t in got["logs"]))
        got = self.scan([ESP_P, WIN_P, LINUX_P], "1")
        self.assertEqual(self.ranges(got), [(0x100, 0x1FFF), (0x2000, 0x7FFFF)])
        self.assertTrue(any("hibernation write allowlist" in t for t in got["logs"]))

    def test_w2_only_ntfs_basic_data(self):
        for parts in ([ESP_P, (BASIC, 0x2000, 0x7FFFF, fat32())],
                      [ESP_P, (BASIC, 0x2000, 0x7FFFF, None)],
                      [ESP_P, (LINUX, 0x2000, 0x7FFFF, ntfs())],
                      [ESP_P, (BASIC, 0x2000, 0x7FFFF, ntfs(sector=0x300))]):
            with self.subTest(parts=parts[1][0]):
                got = self.scan(parts, "1")
                self.assertEqual(self.ranges(got), [(0x100, 0x1FFF)])

    def test_w3_exactly_one_volume(self):
        got = self.scan([ESP_P, WIN_P, (BASIC, 0x80000, 0x8FFFF, ntfs())], "1")
        self.assertEqual(self.ranges(got), [(0x100, 0x1FFF)])
        self.assertTrue(any("need exactly 1" in t for t in got["logs"]))

    def test_w4_overlap_refused(self):
        got = self.scan([ESP_P, WIN_P, (LINUX, 0x7F000, 0x8FFFF, None)], "1")
        self.assertEqual(self.ranges(got), [(0x100, 0x1FFF)])
        self.assertTrue(any("overlaps another GPT entry" in t for t in got["logs"]))

    def test_w5_slot_cap(self):
        esps = [(ESP, 0x100 + i * 0x100, 0x1FF + i * 0x100, fat32()) for i in range(8)]
        got = self.scan(esps + [WIN_P], "1")
        self.assertEqual(got["count"], 8)
        self.assertEqual(self.ranges(got), [(e[1], e[2]) for e in esps])
        self.assertTrue(any("no free write range" in t for t in got["logs"]))
        got = self.scan(esps[:7] + [WIN_P], "1")
        self.assertEqual(self.ranges(got)[-1], (0x2000, 0x7FFFF))

    def test_w6_bounds(self):
        probes = [(0x2000, 1), (0x7FFFF, 1), (0x7FFFF, 2), (0x80000, 1), (0x1FFF, 2), (0x100, 1)]
        got = self.scan([ESP_P, WIN_P, LINUX_P], "1", probes)
        self.assertEqual(got["probes"], [True, True, False, False, False, True])
        got = self.scan([ESP_P, WIN_P, LINUX_P], "absent", probes)
        self.assertEqual(got["probes"], [False, False, False, False, False, True])

    def test_bad_gpt_writes_nothing(self):
        img_parts = [ESP_P, WIN_P]
        img = Path(self.tmp.name) / "bad.img"
        disk(img_parts, img)
        raw = bytearray(img.read_bytes())
        off = 12 + 8                          # header, LBA 1 record, then the block
        raw[off + 24] ^= 0xFF                 # MyLBA: the header CRC no longer matches
        img.write_bytes(raw)
        r = subprocess.run([str(self.binary), str(img), "1"], capture_output=True, text=True, timeout=30)
        self.assertEqual(json.loads(r.stdout)["count"], 0)


if __name__ == "__main__":
    unittest.main()
