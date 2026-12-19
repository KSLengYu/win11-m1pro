#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Deterministic case generator for the G17 compute differential (run.py).

Writes one line per case, `id op hex`, read identically by reference.rs and
replay.c, plus a JSON sidecar with each case's family, the status it must
have (when the family fixes one) and the payload bytes run.py classifies.
splitmix64 with a fixed seed: the same file every run."""
import json
import struct
import sys

SEED = 0x6731_7063_6f6d_7075  # "g17pcompu"
MASK = (1 << 64) - 1

DRIVER_BASE = 0x10_0000_0000
COMPACT_END = 0x11_0000_0000
DATA_START = 0x40_0000_0000
USC_BASE = 1 << 40
USER_END = (1 << 42) - 2 * 0x4000
KERNEL_START = 0x10_0040_0000
KERNEL_END = 0x18_0000_0000
STREAM_RO = 0x41_0000_0000  # Mesa command BO, GPU read-only
DATA_RW = 0x40_0000_0000    # general data, read-write
WRITE_ONLY = 0x42_0000_0000
REGION = 0x100_0000

GRAPH = 0xffff_fc20_c008_0000
LIST = GRAPH + 0x10000
ENTRY = 0xffff_fc20_003d_0000
ENTRY_LOW = 0x70_0063_0000
DESC = 0xffff_fc20_c040_0000
SIGNALS = DESC + 0x10000
CONTROL = 0xc000
POINTERS = 0x4000
USC_CONTROL = 0xffff_fc20_c100_0000 + 0x1c000

# Honeykrisp M5 stream shapes (early answer): 44 bytes per dispatch record
# (40-byte launch + 4-byte barrier), one 4-byte terminator per stream.
DISPATCH, TERMINATOR = 44, 4


class Rng:
    def __init__(self, seed):
        self.s = seed

    def u64(self):
        self.s = (self.s + 0x9E3779B97F4A7C15) & MASK
        z = self.s
        z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & MASK
        z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & MASK
        return z ^ (z >> 31)

    def below(self, n):
        return self.u64() % n

    def bits(self, n):
        return self.u64() & ((1 << n) - 1)

    def choice(self, seq):
        return seq[self.below(len(seq))]

    def bytes(self, n):
        return bytes(self.bits(8) for _ in range(n))


def p8(v): return struct.pack("<B", v & 0xff)
def p16(v): return struct.pack("<H", v & 0xffff)
def p32(v): return struct.pack("<I", v & 0xffffffff)
def p64(v): return struct.pack("<Q", v & MASK)
def blob(b): return p32(len(b)) + b


def heads(g):
    return (1 + 3 * g) % 0x500


DEFAULT_REGIONS = [(DATA_RW, REGION, 3), (STREAM_RO, REGION, 1), (WRITE_ONLY, REGION, 2)]


def space(usc_base=USC_BASE, start=DRIVER_BASE, end=USER_END, regions=None):
    regions = DEFAULT_REGIONS if regions is None else regions
    out = p64(usc_base) + p64(start) + p64(end) + p32(len(regions))
    for base, size, perm in regions:
        out += p64(base) + p64(size) + p8(perm)
    return out


def payload(length=128, flags=0, samplers=0, base=STREAM_RO + 0x1000, end=None, heap=0,
            helper=(0, 0, 0), ts=(0, 0, 0, 0), scs=0, prior=(0, 0), g18=None, extra=None):
    """drm_asahi_cmd_compute in the asahi_drm.h layout (Mesa), truncated or
    padded to `length`; `extra` maps offsets to bytes written last."""
    end = base + DISPATCH + TERMINATOR if end is None else end
    raw = bytearray(max(length, 264))
    struct.pack_into("<IIQQQIIQIIII", raw, 0, flags, samplers, base, end, heap, helper[0],
                     helper[1], helper[2], *ts)
    struct.pack_into("<QQQ", raw, 0x80, scs, prior[0], prior[1])
    if g18 is not None:
        for i, w in enumerate(g18):
            struct.pack_into("<I", raw, 200 + 4 * i, w)
    for off, b in (extra or {}).items():
        raw[off:off + len(b)] = b
    return bytes(raw[:length])


def attachments(entries, bad=None):
    out = b""
    for i, (a, n) in enumerate(entries):
        out += p64(a) + p64(n) + (p64(1) if bad == i else p64(0))
    return out


class Cases:
    def __init__(self):
        self.lines, self.meta = [], []

    def add(self, op, data, family, expect=None, payload_bytes=None):
        cid = len(self.lines)
        self.lines.append(f"{cid} {op} {data.hex()}")
        m = {"op": op, "family": family}
        if expect is not None:
            m["expect"] = expect
        if payload_bytes is not None:
            m["payload"] = payload_bytes.hex()
        self.meta.append(m)


def submit_case(c, family, pay, expect=None, sp=None, att=b"", op="submit"):
    c.add(op, (sp or space()) + blob(att) + blob(pay), family, expect, pay)


# ---- Honeykrisp shapes ---------------------------------------------------------------------

MESA_SHAPES = [
    # (name, dispatches, extra stream bytes, expected status at the KMD)
    ("fill_buffer", 1, 0), ("update_buffer_aligned_bulk_only", 1, 0),
    ("update_buffer_bulk_plus_tail", 2, 0), ("copy_buffer_one_region", 1, 0),
    ("copy_buffer_bulk_plus_tail", 2, 0), ("copy_buffer_three_regions", 3, 0),
    ("copy_image_raw_one_layer", 1, 0), ("copy_image_raw_six_layers", 6, 0),
    ("copy_image_to_buffer_wsi_present", 1, 0), ("copy_buffer_to_image_one_region", 1, 0),
    ("copy_buffer_to_image_mip_chain_9", 9, 0), ("clear_color_image_one_level", 1, 0),
    ("clear_color_image_three_levels", 3, 0), ("clear_depth_stencil_two_planes", 2, 0),
    ("deferred_clear_one_image", 1, 0), ("deferred_clear_two_images", 2, 0),
    ("empty_pass_colour", 1, 0), ("empty_pass_colour_depth", 2, 0),
    ("empty_pass_colour_depth_stencil", 3, 0), ("host_read_flush_only", 0, 4),
    ("transfer_then_transfer_merged", 2, 0), ("indirect_launch_local", 0, 24 + 4),
    ("indirect_launch_groups", 0, 36 + 4),
] + [(f"vkd3d_zero_fill_batch_{n}", n, 0) for n in range(1, 9)]


def mesa_stream_bytes(dispatches, extra):
    return dispatches * DISPATCH + extra + TERMINATOR


def gen_mesa(c, rng):
    for name, dispatches, extra in MESA_SHAPES:
        nbytes = mesa_stream_bytes(dispatches, extra)
        expect = "OK" if nbytes <= 48 else "Stream"
        for k in range(4):
            base = STREAM_RO + 0x40 * rng.below(0x3000)
            pay = payload(base=base, end=base + nbytes)
            submit_case(c, f"mesa/{name}", pay, expect)
        # The same shapes with the flags Mesa sets when the KMD advertises
        # their features, a timestamp, or the 152-byte exact-prior form.
        base = STREAM_RO + 0x1000
        for flag in (1 << 16, 1 << 17, 1 << 2):
            submit_case(c, f"mesa/{name}/flag{flag:#x}",
                        payload(flags=flag, base=base, end=base + nbytes), "Profile")
        submit_case(c, f"mesa/{name}/timestamp",
                    payload(ts=(3, 0x40, 0, 0), base=base, end=base + nbytes), "Profile")
        submit_case(c, f"mesa/{name}/prior_zero",
                    payload(length=152, base=base, end=base + nbytes), expect)
        submit_case(c, f"mesa/{name}/prior_set",
                    payload(length=152, prior=(1, 0), base=base, end=base + nbytes), "Prior")
    # A linked stream reports the 16 KiB M5 root size.
    base = STREAM_RO + 0x4000
    submit_case(c, "mesa/linked_stream_root", payload(base=base, end=base + 16384), "Stream")
    # Native ray query (200-byte form): its G17P words are refused.
    rq = payload(length=200, base=base, end=base + 48, scs=0x0028000060000070,
                 extra={0x98: p32(14), 0xa0: p64(DATA_RW), 0xa8: p64(0x8000), 0xb0: p32(1) + p32(112)})
    submit_case(c, "mesa/native_ray_query_200", rq, "Parse(PayloadTail)")
    submit_case(c, "mesa/scs_layout_only_200",
                payload(length=200, base=base, end=base + 48, scs=0x0028000060000070), "OK")


# ---- parse ---------------------------------------------------------------------------------

def gen_parse(c, rng):
    for length in range(0, 301):
        pre = rng.bytes(min(length, 0x40))
        pay = (pre + bytes(max(length - 0x40, 0)))[:length]
        c.add("parse", blob(pay), "parse/length", payload_bytes=pay)
    for flags in (0, 1 << 19, 1 << 2):
        base = payload(length=280, flags=flags)
        for off in range(0, 280):
            for v in (0x01, 0x80):
                pay = bytearray(base)
                pay[off] |= v
                c.add("parse", blob(bytes(pay)), f"parse/byte/{flags:#x}", payload_bytes=bytes(pay))
    for length in (88, 128, 136, 152, 199, 200, 201, 263, 264, 265):
        for flags in (0, 1 << 19, 1 << 2, (1 << 19) | (1 << 2)):
            pay = payload(length=length, flags=flags, g18=[rng.bits(32) for _ in range(16)])
            c.add("parse", blob(pay), "parse/suffix", payload_bytes=pay)
    for _ in range(600):
        length = rng.below(330)
        pay = bytearray(rng.bytes(length))
        # Mostly-valid payloads: zero the regions the parser checks, randomly.
        for lo, hi in ((0x40, 0x80), (0x98, 200), (200, 264), (264, 330)):
            if rng.below(4):
                pay[lo:hi] = bytes(len(pay[lo:hi]))
        if rng.below(2) and length >= 4:
            pay[2] &= ~0x08  # clear flag bit 19 half the time
        c.add("parse", blob(bytes(pay)), "parse/random", payload_bytes=bytes(pay))


# ---- translate -----------------------------------------------------------------------------

def gen_translate(c, rng):
    good = STREAM_RO + 0x1000

    def t(family, pay=None, sp=None, att=b"", expect=None):
        submit_case(c, family, pay if pay is not None else payload(base=good), expect, sp, att,
                    op="translate")

    t("translate/base", expect="OK")
    for usc, start, end, exp in [
        (USC_BASE + 4, DRIVER_BASE, USER_END, "QueueUscAlignment"),
        (USC_BASE + (1 << 31), DRIVER_BASE, USER_END, "QueueUscAlignment"),
        (0, DRIVER_BASE, USER_END, "QueueUscRange"),
        (DRIVER_BASE, DRIVER_BASE, USER_END, "OK"),
        (DRIVER_BASE - (1 << 32), DRIVER_BASE, USER_END, "QueueUscRange"),
        (1 << 32, DRIVER_BASE, USER_END, "QueueUscRange"),
        (USER_END & ~0xffffffff, DRIVER_BASE, USER_END, "QueueUscRange"),
        ((USER_END & ~0xffffffff) - (1 << 32), DRIVER_BASE, USER_END, "OK"),
        (0xffffffff00000000, 0, MASK, "QueueUscRange"),
        (USC_BASE, USC_BASE, USC_BASE + (1 << 32), "OK"),
        (USC_BASE, USC_BASE + 1, USC_BASE + (1 << 32), "QueueUscRange"),
        (USC_BASE, USC_BASE, USC_BASE + (1 << 32) - 1, "QueueUscRange"),
    ]:
        t("translate/window", sp=space(usc, start, end), expect=exp)
    for bit in range(32):
        length = 264 if bit == 19 else 128
        t(f"translate/flag/{bit}", payload(length=length, flags=1 << bit, base=good))
    for b_off, e_off in [(1, 0), (2, 0), (3, 0), (0, 1), (0, 2), (0, 3)]:
        t("translate/align", payload(base=good + b_off, end=good + 48 + e_off),
          expect="AddressAlignment")
    for e in (good, good - 4, 0, good + 4):
        t("translate/order", payload(base=good, end=e))
    for base, end in [(0x30_0000_0000, 0x30_0000_0030), (STREAM_RO + REGION - 0x20, STREAM_RO + REGION + 0x10),
                      (WRITE_ONLY, WRITE_ONLY + 48), (DATA_RW, DATA_RW + 48),
                      (STREAM_RO, STREAM_RO + REGION), (STREAM_RO - 4, STREAM_RO + 44),
                      (STREAM_RO + REGION - 48, STREAM_RO + REGION), (MASK - 47 & ~3, MASK & ~3)]:
        t("translate/coverage", payload(base=base, end=end))
    for heap, count in [(0, 0), (DATA_RW, 1), (DATA_RW, 1024), (DATA_RW, 1025), (DATA_RW, 0xffffffff),
                        (0, 1), (DATA_RW, 0), (DATA_RW + 4, 1), (DATA_RW + 1, 2),
                        (STREAM_RO, 3), (WRITE_ONLY, 3), (DATA_RW + REGION - 8, 1),
                        (DATA_RW + REGION - 8, 2), (0x30_0000_0000, 4), (MASK & ~7, 1)]:
        t("translate/sampler", payload(base=good, heap=heap, samplers=count))
    for helper in [(1, 0, 0), (0, 1, 0), (0, 0, 1), (0x80000000, 0x10000, DATA_RW)]:
        t("translate/helper", payload(base=good, helper=helper), expect="HelperProgram")
    for ts in [(1, 0, 0, 0), (0, 4, 0, 0), (0, 0, 9, 0), (0, 0, 0, 8)]:
        t("translate/timestamp", payload(base=good, ts=ts), expect="OK")
    t("translate/scs", payload(length=200, base=good, scs=rng.u64()), expect="OK")
    t("translate/prior", payload(length=152, base=good, prior=(5, 6)), expect="OK")
    # ADD3 proof path (translate only: the submit admission refuses the flag).
    for count in range(5):
        for size in (255, 256, 4096):
            ents = [(DATA_RW + 0x1000 * i, size) for i in range(count)]
            t("translate/add3", payload(flags=1, base=good), att=attachments(ents))
    for ents in ([(STREAM_RO, 256), (STREAM_RO + 256, 256), (DATA_RW, 256)],
                 [(STREAM_RO, 256), (STREAM_RO + 256, 256), (STREAM_RO + 512, 256)],
                 [(WRITE_ONLY, 256), (DATA_RW, 256), (DATA_RW, 256)],
                 [(DATA_RW, 256), (WRITE_ONLY, 256), (DATA_RW, 256)],
                 [(DATA_RW, 256), (DATA_RW, 256), (WRITE_ONLY, 256)],
                 [(DATA_RW, 256), (DATA_RW, 256), (0x30_0000_0000, 256)],
                 [(MASK - 100, 256), (DATA_RW, 256), (DATA_RW, 256)]):
        t("translate/add3_coverage", payload(flags=1, base=good), att=attachments(ents))
    # Ordinary attachments: write coverage, counts, fields, payload size.
    for count in (0, 1, 2, 15, 16, 17):
        ents = [(DATA_RW + 0x2000 * i, 0x1000) for i in range(count)]
        t("translate/attachments", att=attachments(ents))
    for ents in ([(STREAM_RO, 16)], [(WRITE_ONLY, 16)], [(DATA_RW, 0)], [(DATA_RW + REGION - 8, 16)],
                 [(MASK - 7, 16)], [(0, 0)], [(DATA_RW, 16), (0x30_0000_0000, 16)]):
        t("translate/attachment_coverage", att=attachments(ents))
    t("translate/attachment_fields", att=attachments([(DATA_RW, 16)], bad=0))
    t("translate/attachment_size", att=attachments([(DATA_RW, 16)])[:23])
    for _ in range(700):
        base = rng.choice([STREAM_RO, DATA_RW, WRITE_ONLY, 0x30_0000_0000]) + 4 * rng.below(0x40000)
        end = base + rng.choice([4, 8, 44, 48, 52, 92, 4 * rng.below(64)]) + rng.choice([0, 0, 0, 1, 2])
        heap = rng.choice([0, 0, DATA_RW + 8 * rng.below(0x1000), DATA_RW + rng.below(16)])
        count = rng.choice([0, 0, 1, 7, 1024, 1025]) if heap or rng.below(4) == 0 else 0
        helper = rng.choice([(0, 0, 0)] * 6 + [(1, 0, 0)])
        flags = rng.choice([0] * 8 + [1, 2, 1 << 16, 1 << rng.below(32)])
        ents = [(rng.choice([DATA_RW, STREAM_RO, WRITE_ONLY]) + 0x100 * rng.below(64),
                 rng.choice([0, 255, 256, 0x100])) for _ in range(rng.choice([0, 0, 1, 3, 3, 4]))]
        sp = space() if rng.below(8) else space(rng.choice([USC_BASE, USC_BASE + 8, 0]))
        t("translate/random", payload(flags=flags, base=base, end=end, heap=heap, samplers=count,
                                      helper=helper, ts=rng.choice([(0, 0, 0, 0), (1, 2, 3, 4)])),
          sp=sp, att=attachments(ents))


# ---- submit --------------------------------------------------------------------------------

def gen_submit(c, rng):
    good = STREAM_RO + 0x2000
    for n in list(range(0, 97, 4)) + [45, 46, 47, 49, 50, 51, 16384, 1 << 32]:
        exp = "OK" if n in (4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 48) else None
        if n > 48:
            exp = "Stream"
        submit_case(c, "submit/stream_bytes", payload(base=good, end=good + n), exp)
    submit_case(c, "submit/end_below_base", payload(base=good, end=good - 48),
                "Translate(AddressAlignment)")
    submit_case(c, "submit/end_far_below_base", payload(base=good, end=4),
                "Translate(AddressAlignment)")
    submit_case(c, "submit/end_equal_base", payload(base=good, end=good), "Translate(AddressAlignment)")
    for bit in range(32):
        length = 264 if bit == 19 else 128
        submit_case(c, f"submit/flag/{bit}", payload(length=length, flags=1 << bit, base=good), "Profile")
    submit_case(c, "submit/sampler_count", payload(base=good, samplers=1), "Profile")
    submit_case(c, "submit/sampler_heap", payload(base=good, heap=DATA_RW), "Profile")
    for i in range(4):
        ts = [0, 0, 0, 0]
        ts[i] = 1
        submit_case(c, f"submit/timestamp/{i}", payload(base=good, ts=tuple(ts)), "Profile")
    submit_case(c, "submit/helper", payload(base=good, helper=(1, 0, 0)), "Translate(HelperProgram)")
    submit_case(c, "submit/unmapped", payload(base=0x30_0000_0000, end=0x30_0000_0030),
                "Translate(AddressRange)")
    submit_case(c, "submit/write_only", payload(base=WRITE_ONLY, end=WRITE_ONLY + 48),
                "Translate(AddressRange)")
    submit_case(c, "submit/window", payload(base=good), "Translate(QueueUscAlignment)",
                sp=space(USC_BASE + 4))
    for prior in [(1, 0), (0, 1), (1 << 63, 0)]:
        submit_case(c, "submit/prior", payload(length=152, base=good, prior=prior), "Prior")
    submit_case(c, "submit/prior_before_profile",
                payload(length=152, flags=1 << 16, base=good, prior=(1, 0)), "Prior")
    submit_case(c, "submit/profile_before_stream",
                payload(flags=1 << 16, base=good, end=good + 92), "Profile")
    submit_case(c, "submit/stream_before_translate",
                payload(base=good + 1, end=good + 92), "Stream")
    for _ in range(900):
        base = rng.choice([STREAM_RO, DATA_RW, WRITE_ONLY, 0x30_0000_0000]) + 4 * rng.below(0x40000)
        end = base + rng.choice([4, 8, 44, 48, 48, 52, 92, 4 * rng.below(32)]) - rng.choice([0, 0, 0, 2, 64])
        flags = rng.choice([0] * 10 + [1 << 16, 1 << 17, 1, 1 << rng.below(32)])
        length = rng.choice([128, 128, 128, 88, 152, 200, 264, 64, rng.below(300)])
        prior = rng.choice([(0, 0)] * 6 + [(rng.below(3), rng.below(3))])
        ts = rng.choice([(0, 0, 0, 0)] * 8 + [(rng.below(2), rng.below(2), rng.below(2), rng.below(2))])
        pay = payload(length=max(length, 0), flags=flags, base=base, end=end & MASK, prior=prior, ts=ts,
                      heap=rng.choice([0] * 9 + [DATA_RW]), samplers=rng.choice([0] * 9 + [1]),
                      scs=rng.choice([0] * 5 + [rng.u64()]))
        if rng.below(10) == 0 and len(pay) > 0x40:
            pay = bytearray(pay)
            pay[0x40 + rng.below(min(len(pay), 264) - 0x40)] = 1 + rng.below(255)
            pay = bytes(pay)
        ents = [(DATA_RW + 0x100 * rng.below(64), 0x40) for _ in range(rng.choice([0] * 6 + [1, 2]))]
        submit_case(c, "submit/random", pay, att=attachments(ents))


def gen_mutated(c, rng):
    """Honeykrisp-shaped payloads with one to three flipped bits, sometimes
    truncated, through the submit path and through translate alone."""
    for k in range(2000):
        name, dispatches, extra = rng.choice(MESA_SHAPES)
        base = STREAM_RO + 0x40 * rng.below(0x3000)
        pay = bytearray(payload(length=rng.choice([128, 128, 128, 152, 200, 264]), base=base,
                                end=base + mesa_stream_bytes(dispatches, extra)))
        for _ in range(1 + rng.below(3)):
            pay[rng.below(len(pay))] ^= 1 << rng.below(8)
        if rng.below(8) == 0:
            pay = pay[:rng.below(len(pay) + 1)]
        op = "submit" if k % 4 else "translate"
        submit_case(c, f"{op}/mutated_mesa/{name}", bytes(pay), op=op)


# ---- compute.rs ----------------------------------------------------------------------------

def params(rng, edge=None):
    p = [rng.u64(), rng.u64(), rng.u64(), rng.bits(8), rng.bits(8), rng.u64(), rng.u64(), rng.u64(),
         rng.u64(), rng.choice([0, 0, 1, 0xf5, 1 << 32, MASK, rng.u64()]), rng.bits(1), rng.bits(1)]
    if edge is None:
        # Mostly in range: addresses well below 2^64.
        for i in (0, 1, 5, 6):
            p[i] &= (1 << 48) - 1
    elif edge == "preempt":
        p[0] = MASK - rng.below(0x1500)
        p[6] &= (1 << 48) - 1
    elif edge == "operand":
        p[0] &= (1 << 48) - 1
        p[6] = MASK - rng.below(0x1f100)
    return p


def enc_params(p):
    return (p64(p[0]) + p64(p[1]) + p64(p[2]) + p8(p[3]) + p8(p[4]) + p64(p[5]) + p64(p[6]) + p64(p[7]) +
            p64(p[8]) + p64(p[9]) + p8(p[10]) + p8(p[11]))


def gen_compute(c, rng):
    for k in range(400):
        edge = None if k < 300 else rng.choice(["preempt", "operand"])
        length = rng.choice([480, 480, 480, 0, 479, 481, 600])
        c.add("registers", enc_params(params(rng, edge)) + p32(length) + p8(0xa5), "compute/registers")
    for edge_value in (0x1480, 0x1481, 0x1498, 0x1499):
        p = params(rng)
        p[0] = MASK - edge_value + 1
        c.add("registers", enc_params(p) + p32(480) + p8(0xa5), "compute/registers_edge")
    for off in (0x5, 0xf000, 0xf405, 0x1e400, 0x1e800, 0x1f000):
        for d in (0, 1):
            p = params(rng)
            p[6] = MASK - off + 1 - d
            c.add("registers", enc_params(p) + p32(480) + p8(0xa5), "compute/registers_edge")
    for k in range(600):
        edge = None if k < 450 else rng.choice(["preempt", "operand"])
        p = params(rng, edge)
        cdm = p[1]
        term = rng.choice([cdm, cdm + 4, cdm + 44, cdm - 1 if cdm else 0, rng.u64()]) & MASK
        alias = rng.choice([0x70_0038_0000, rng.u64(), MASK - rng.below(0x800)])
        d = (enc_params(p) + p64(rng.u64()) + p64(rng.u64()) + p64(alias) + p64(term) + p64(rng.u64()) +
             p64(rng.u64()) + p32(rng.bits(32)) + p32(rng.bits(32)) + p32(rng.bits(32)) + p8(rng.bits(1)) +
             p32(rng.bits(32)) + p64(rng.u64()) + p64(rng.u64()) + p64(rng.u64()) + p8(rng.bits(1)) +
             rng.bytes(16) + p64(rng.u64()) + p8(rng.bits(8)) + p32(rng.bits(32)))
        length = rng.choice([0x1000, 0x1000, 0x1000, 0xfff, 0x1010, 0])
        c.add("descriptor", d + p32(length) + p8(rng.choice([0, 0xa5, 0xff])), "compute/descriptor")


# ---- live_boot.rs / resources.rs gates -----------------------------------------------------

def gen_session(c, rng):
    for app in (0, 1):
        for crashed in (0, 1):
            for ggen in (0, 1, 7):
                for cgen in (0, 1, 2, 0xfffffe, 0xffffff, 0x1000000, 0xffffffff):
                    for owner in (0, 1):
                        for outer in (0, 1, 253, 254, 255, 256, 1000):
                            c.add("session", p8(app) + p8(crashed) + p32(ggen) + p32(cgen) + p8(owner) +
                                  p32(outer), "session/grid")


# ---- application_compute.rs owner sequences ------------------------------------------------

VACANT = [0] * 6
INSTALLED = [1, ENTRY, ENTRY_LOW, 4 << 32, 2, GRAPH + CONTROL]
CONTROL_HEADER = bytes([0x00, 0x01, 0x04, 0x00])
BITMAP = p64(1 << 12)


class Owner:
    def __init__(self, storage, ctx, usc, command, registration=VACANT):
        self.head = p64(storage) + p8(ctx) + p64(usc) + command + b"".join(p64(v) for v in registration)
        self.steps = []

    def new(self): self.steps.append(p8(1))
    def reg(self, r): self.steps.append(p8(2) + b"".join(p64(v) for v in r))
    def poke(self, obj, off, data): self.steps.append(p8(3) + p8(obj) + p32(off) + blob(data))
    def next(self, g, ctx, usc, command, storage=0):
        self.steps.append(p8(4) + p32(g) + p64(storage) + p8(ctx) + p64(usc) + command)
    def pub(self, g): self.steps.append(p8(5) + p32(g))
    def done(self, sig, g): self.steps.append(p8(6) + p64(sig & MASK) + p64(sig >> 64) + p32(g))
    def cnt(self): self.steps.append(p8(7))
    def inst(self): self.steps.append(p8(8))
    def cpl(self, sig): self.steps.append(p8(9) + p64(sig & MASK) + p64(sig >> 64))
    def app(self, dispatch, g, flags): self.steps.append(p8(10) + p8(dispatch) + p32(g) + p64(flags & MASK) +
                                                         p64(flags >> 64))

    def counters(self, a, b, d):
        self.poke(1, POINTERS, p32(a))
        self.poke(1, POINTERS + 0x30, p32(b))
        self.poke(1, POINTERS + 0x40, p32(d))

    def firmware_installed(self):
        self.reg(INSTALLED)
        self.poke(1, CONTROL, CONTROL_HEADER)
        self.poke(1, CONTROL + 0x12, BITMAP)

    def firmware_completed(self, g):
        h = heads(g)
        self.counters(h, h, h)
        self.poke(0, 0x400c, p32(1))
        self.poke(0, 0x4094, p32(0))
        self.poke(3, 0, p64(0) + p64(LIST))
        self.poke(4, 0x40, p32(g * 0x100))

    def data(self):
        return self.head + p32(len(self.steps)) + b"".join(self.steps)


def owner_command(base=STREAM_RO + 0x1000, end=None, heap=0, count=0, add3=0, buffers=(0, 0, 0)):
    end = base + 48 if end is None else end
    return p64(base) + p64(end) + p64(heap) + p32(count) + p8(add3) + b"".join(p64(b) for b in buffers)


def storage_value(rng):
    return DRIVER_BASE + 0x4000 * rng.below(0x4000)


def gen_owner(c, rng):
    sig12 = 1 << 12

    def happy(o, gens, rng, corrupt=None):
        o.new(); o.cnt(); o.inst()
        o.firmware_installed(); o.inst()
        o.app(0, 1, 0xc00 | sig12)      # install record
        o.counters(1, 1, 1)
        o.app(1, 1, 0xc00 | sig12)      # dispatch generation 1
        o.cnt()
        o.firmware_completed(1)
        o.cpl(sig12); o.done(sig12, 1); o.done(0xc00, 1)
        for g in range(2, gens + 1):
            base = STREAM_RO + 4 * rng.below(0x100000)
            o.next(g, rng.choice([5, 5, 6, 63]), rng.choice([USC_CONTROL, USC_CONTROL + 8]),
                   owner_command(base, base + rng.choice([48, 44, 8])))
            o.pub(g)
            o.firmware_completed(g)
            o.done(sig12 | rng.bits(12), g)

    for k in range(24):
        o = Owner(storage_value(rng), rng.choice([5, 1, 62, 255]), USC_CONTROL, owner_command())
        happy(o, 1 + k % 6, rng)
        c.add("owner", o.data(), "owner/happy")
    # Jumps to the SKSM first-use and pointer-ring bounds.
    for g in (254, 255, 256, 257, 425, 426, 427, 428, 0x500, 0xfffffe, 0xffffff, 0x1000000):
        for dirty in (None, "entry", "ptr0", "ptr1", "ptr2"):
            o = Owner(storage_value(rng), 5, USC_CONTROL, owner_command())
            o.new(); o.firmware_installed()
            h = heads(g - 1)
            o.counters(h, h, h)
            if dirty == "entry":
                o.poke(2, (g & 255) * 0x200 + 0x40, b"\x01")
            elif dirty:
                i = int(dirty[-1])
                o.poke(1, 0x8000 + ((1 + (g - 1) * 3 + i) % 0x500) * 8, p64(DESC))
            o.next(g, 5, USC_CONTROL, owner_command(STREAM_RO + 0x8000))
            o.cnt()
            o.pub(g); o.cnt()
            o.firmware_completed(g); o.done(1 << 12, g)
            c.add("owner", o.data(), f"owner/bound/{g:#x}/{dirty}")
    # install refusals
    for cmd, reg, name in [
        (owner_command(heap=DATA_RW), VACANT, "sampler_heap"),
        (owner_command(count=1), VACANT, "sampler_count"),
        (owner_command(add3=1, buffers=(1, 2, 3)), VACANT, "add3"),
    ] + [(owner_command(), [1 if i == j else 0 for i in range(6)], f"registration{j}") for j in range(6)]:
        o = Owner(storage_value(rng), 5, USC_CONTROL, cmd, reg)
        o.new(); o.cnt(); o.next(2, 5, USC_CONTROL, owner_command()); o.pub(1); o.done(0, 1); o.inst()
        o.cpl(0); o.app(0, 1, 0)
        c.add("owner", o.data(), f"owner/refuse/{name}")
    for ctx, usc in [(0, USC_CONTROL), (5, 0), (5, USC_CONTROL + 4), (5, 0xffff_fbff_ffff_fff8)]:
        o = Owner(storage_value(rng), ctx, usc, owner_command())
        o.new(); o.cnt()
        c.add("owner", o.data(), "owner/refuse/channel_config")
    # installed() and counter gates, one term at a time
    for term in range(11):
        o = Owner(storage_value(rng), 5, USC_CONTROL, owner_command())
        o.new(); o.firmware_installed()
        reg = list(INSTALLED)
        if term < 6:
            reg[term] ^= 1 if term != 0 else 1
            if term == 4:
                reg[4] = 2 | (1 << 32)  # slot[4] as u32 still 2
            o.reg(reg)
        elif term == 6:
            o.poke(1, CONTROL, bytes([0xff, 0x01, 0x04]))
        elif term == 7:
            o.poke(1, CONTROL, bytes([0x00, 0xff, 0x04]))
        elif term == 8:
            o.poke(1, CONTROL, bytes([0x00, 0x01, 0x05]))
        elif term == 9:
            o.poke(1, CONTROL + 0x12, p64((1 << 12) | 1))
        else:
            o.poke(1, CONTROL + 0x12, p64(1 << 11))
        o.inst()
        o.counters(1, 1, 1)
        o.pub(1); o.cnt()
        o.counters(4, 4, 4)
        o.next(2, 5, USC_CONTROL, owner_command())
        c.add("owner", o.data(), f"owner/installed_term/{term}")
    # APP computes the inner head before any gate: (1 + 3g) overflows u32 (a
    # checked-build panic in Linux) from g = 0x55555555; Linux never gets there.
    for g in (0, 1, 2, 0xffffff, 0x1000000, 0x55555554):
        o = Owner(storage_value(rng), 5, USC_CONTROL, owner_command())
        o.new(); o.firmware_installed()
        o.next(g, 5, USC_CONTROL, owner_command()); o.pub(g); o.done(1 << 12, g)
        o.app(1, g, 0); o.app(0, g, 0)
        c.add("owner", o.data(), f"owner/generation/{g:#x}")
    # complete_at, one condition at a time
    for cond in range(9):
        o = Owner(storage_value(rng), 5, USC_CONTROL, owner_command())
        o.new(); o.firmware_installed(); o.counters(1, 1, 1); o.pub(1)
        o.firmware_completed(1)
        sig = 1 << 12
        if cond == 0: o.poke(4, 0, p32(2))
        elif cond == 1: o.poke(0, 0x400c, p32(2))
        elif cond == 2: o.poke(0, 0x4094, p32(1))
        elif cond == 3: o.poke(3, 0, p64(1))
        elif cond == 4: o.poke(3, 8, p64(LIST + 8))
        elif cond == 5: o.poke(4, 0x40, p32(0x200))
        elif cond == 6: sig = 1 << 11
        elif cond == 7: o.counters(4, 4, 1)
        else: sig = (1 << 12) | (1 << 100)
        o.cpl(sig); o.done(sig, 1)
        c.add("owner", o.data(), f"owner/complete_cond/{cond}")
    # Without an owner, and APP on both paths with arbitrary stamp flags.
    o = Owner(storage_value(rng), 5, USC_CONTROL, owner_command())
    o.cnt(); o.inst(); o.pub(1); o.done(0, 1); o.cpl(0); o.next(2, 5, USC_CONTROL, owner_command())
    o.poke(1, 0, b"\x01"); o.app(0, 1, (1 << 127) | (1 << 12)); o.app(1, 1, MASK)
    c.add("owner", o.data(), "owner/no_owner")
    for flags in (0, 1 << 12, (1 << 128) - 1, 0xc00):
        o = Owner(storage_value(rng), 5, USC_CONTROL, owner_command())
        o.new(); o.app(1, 1, flags); o.app(0, 1, flags); o.app(0, 0, flags)
        o.firmware_installed(); o.counters(1, 1, 1); o.app(0, 1, flags); o.app(1, 1, flags); o.app(1, 2, flags)
        c.add("owner", o.data(), "owner/app")
    # Random sequences around a valid state.
    for _ in range(400):
        o = Owner(storage_value(rng), rng.choice([5, 5, 6, 1]), USC_CONTROL,
                  owner_command(STREAM_RO + 4 * rng.below(0x1000)))
        o.new()
        g = 1
        for _ in range(rng.below(24)):
            k = rng.below(10)
            if k == 0: o.firmware_installed()
            elif k == 1: h = heads(g - 1); o.counters(h, h, h)
            elif k == 2: o.pub(g)
            elif k == 3: o.firmware_completed(g)
            elif k == 4: o.done(1 << 12, g)
            elif k == 5:
                g += rng.choice([1, 1, 1, 2, 0])
                o.next(g, 5, USC_CONTROL, owner_command(STREAM_RO + 4 * rng.below(0x1000)))
            elif k == 6: o.poke(rng.below(5), 4 * rng.below(0xff0), rng.bytes(rng.below(16)))
            elif k == 7: o.app(rng.bits(1), g, rng.u64() | (rng.u64() << 64))
            elif k == 8: o.cpl(rng.u64())
            else: o.cnt(); o.inst()
        c.add("owner", o.data(), "owner/random")


def generate():
    rng = Rng(SEED)
    c = Cases()
    gen_mesa(c, rng)
    gen_parse(c, rng)
    gen_translate(c, rng)
    gen_submit(c, rng)
    gen_mutated(c, rng)
    gen_compute(c, rng)
    gen_session(c, rng)
    gen_owner(c, rng)
    return c


def main(argv):
    c = generate()
    with open(argv[1], "w") as f:
        f.write("\n".join(c.lines) + "\n")
    with open(argv[2], "w") as f:
        json.dump(c.meta, f)
    print(len(c.lines))


if __name__ == "__main__":
    main(sys.argv)
