#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Recompute a PE image's checksum (the documented ImageHlp algorithm: 16-bit
one's-complement sum of the file with the CheckSum field skipped, plus the
file length) and compare it with the header. Exit 0 when they match and are
non-zero. --fix rewrites the field."""
import struct
import sys


def pe_checksum(data: bytes, csum_off: int) -> int:
    total = 0
    padded = data + (b"\0" if len(data) % 2 else b"")
    for i in range(0, len(padded), 2):
        if csum_off <= i < csum_off + 4:
            continue
        total += struct.unpack_from("<H", padded, i)[0]
        total = (total & 0xFFFF) + (total >> 16)
    total = (total & 0xFFFF) + (total >> 16)
    return (total + len(data)) & 0xFFFFFFFF


def main(argv):
    fix = "--fix" in argv
    path = [a for a in argv if a != "--fix"][0]
    data = bytearray(open(path, "rb").read())
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        print("not a PE image")
        return 1
    off = pe + 4 + 20 + 64  # signature + COFF header + CheckSum offset in the optional header
    stored = struct.unpack_from("<I", data, off)[0]
    computed = pe_checksum(bytes(data), off)
    print(f"checksum stored {stored:#x} computed {computed:#x}")
    if fix and stored != computed:
        struct.pack_into("<I", data, off, computed)
        open(path, "wb").write(data)
        print("checksum rewritten")
        return 0
    return 0 if stored == computed and stored else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
