/* SPDX-License-Identifier: MIT */
/* The unified preflight's RAM-overlap rule (the actual AgxwUnifiedRamOverlap,
 * extracted by ram-overlap-run.py into ram-overlap.inc) against a guest
 * physical memory map, for the six G17 regions Mu patches and reserves.
 * The map is HKLM\HARDWARE\RESOURCEMAP\System Resources\Physical Memory,
 * .Translated: a raw CM_RESOURCE_LIST (20-byte header per full list, 20-byte
 * partial descriptors). Type 3 is Memory (32-bit length); type 7 is
 * MemoryLarge, its length scaled by flags 0x200/0x400/0x800 (8/16/32 bits).
 * Modelled: MmGetPhysicalMemoryRanges is taken to report the same ranges as
 * that registry map (the kernel's own list is not read here).
 * usage: ram-overlap-e2e <map.bin>  -> one JSON line, exit 0 on a parsed map. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef union { int64_t QuadPart; } PHYSICAL_ADDRESS;
typedef struct { PHYSICAL_ADDRESS BaseAddress, NumberOfBytes; } PHYSICAL_MEMORY_RANGE, *PPHYSICAL_MEMORY_RANGE;
#include "ram-overlap.inc"

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

int main(int argc, char **argv)
{
    static const uint64_t start[6] = {0x103fff30000, 0x103fffb8000, 0x103fff38000, 0x103fff34000, 0x1000249c000, 0x100025d0000};
    static const uint64_t length[6] = {0x4000, 0x4000, 0x80000, 0x4000, 0x134000, 0x130000};
    static PHYSICAL_MEMORY_RANGE ram[1024];
    unsigned n = 0, refused = 0;
    size_t bytes, at = 4;
    uint8_t *b;
    FILE *f;
    if (argc != 2 || (f = fopen(argv[1], "rb")) == NULL) return 2;
    fseek(f, 0, SEEK_END); bytes = (size_t)ftell(f); rewind(f);
    b = malloc(bytes);
    if (b == NULL || fread(b, 1, bytes, f) != bytes || bytes < 4) return 2;
    fclose(f);
    for (uint32_t full = 0, fulls = rd32(b); full < fulls; full++) {
        if (at + 16 > bytes) return 3;
        uint32_t count = rd32(b + at + 12);
        at += 16;
        for (uint32_t i = 0; i < count; i++, at += 20) {
            if (at + 20 > bytes || n + 1 >= sizeof(ram) / sizeof(ram[0])) return 3;
            uint8_t type = b[at];
            uint16_t flags = (uint16_t)(b[at + 2] | b[at + 3] << 8);
            uint64_t s = (uint64_t)rd32(b + at + 4) | (uint64_t)rd32(b + at + 8) << 32;
            uint64_t len = rd32(b + at + 12);
            if (type == 7) {
                if (flags & 0x800u) len <<= 32; else if (flags & 0x400u) len <<= 16; else if (flags & 0x200u) len <<= 8;
                else return 4;
            } else if (type != 3) continue;
            ram[n].BaseAddress.QuadPart = (int64_t)s;
            ram[n].NumberOfBytes.QuadPart = (int64_t)len;
            n++;
        }
    }
    printf("{\"ranges\":%u,\"regions\":[", n);
    for (unsigned r = 0; r < 6; r++) {
        int v = AgxwUnifiedRamOverlap(ram, start[r], length[r]);
        refused += v != 0;
        printf("%s{\"start\":\"0x%llx\",\"length\":\"0x%llx\",\"overlap\":%d}", r ? "," : "",
               (unsigned long long)start[r], (unsigned long long)length[r], v);
    }
    printf("],\"verdict\":\"%s\"}\n", refused ? "refuse" : "admit");
    free(b);
    return 0;
}
