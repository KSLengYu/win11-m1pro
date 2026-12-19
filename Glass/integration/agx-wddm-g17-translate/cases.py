# SPDX-License-Identifier: MIT
"""Deterministic case file shared by the Rust reference and the C replay.

Every case is one line: `<id> <op> key=value ...`; integers are hex, byte
strings are hex (`-` is empty or, for `va`/`fa`, an absent attachment
command), lists are `a:b:c,d:e:f`. Both engines must consume every key.

Ops: parse (UapiRenderCommand::parse), attachments (UapiAttachmentList::parse),
window (QueueUscWindow::validate), translate (translate_render_command), depth
(validate_m5_reference_depth), admit (drm.rs admit_reference_render), submit
(the drm.rs M5Queue::submit render path), barrier (UapiCommandParser's rule
for the only command of a submit) and job (submit, then the retained job's
placements, TA and fragment records and graphics_job.rs overrides: stage 1,
drivers/AppleAgxWddm/FAILURE-MODES-stage1-tib.md).

Two render layouts meet here. Linux m5 reads prior_vdm/prior_cdm at
0x100/0x108 and a G18 suffix at 272 behind flag bit 21; asahi_drm.h (Mesa
cd05d39; Linux e50ba38 g18/uapi/command.rs), which the KMD parses, has
ts_frag_end_copies at 0x100..0x140, prior_vdm/prior_cdm at 0x140/0x148, ray
queries to 448 and the G18 suffix at 448 behind bit 25. Families exercise both
(run.py classifies every difference).

The address space is a list of regions `base:size:perm` (perm bit 0 read,
bit 1 write); covers() is true when one region holds the whole range with
the needed permission. The window is `win=base:user_start:user_end`.

The triangle inputs (command bytes, `triangle_parameters()` profile and
controls) come from core/agxw_agx3_job.c through run.py's job shim; nothing
here transcribes them.
"""
import importlib.util
from pathlib import Path

M8, M16, M32, M64 = 0xFF, 0xFFFF, 0xFFFFFFFF, (1 << 64) - 1
SEED = 0x4731_3754_524E_0001
# Linux m5's view, and asahi_drm.h's (what the KMD parses).
RENDER_SIZE, G18_SIZE = 272, 352
UAPI_RENDER_SIZE, UAPI_G18_SIZE = 448, 528
MESA_RENDER_SIZE, PRIOR_RENDER_SIZE = 320, 336  # drm_asahi_cmd_render, ..._with_prior
G18_FLAG, G18_HEADER_FLAG = 1 << 21, 1 << 25
SCRATCH, PET, NO_CLUSTER, RSRC_HI, DBIAS_INT = 1 << 0, 1 << 1, 1 << 2, 1 << 4, 1 << 18
RENDER_FLAGS = 0x40017
USER_END = (1 << 42) - 0x8000
DRIVER_BASE = 0x10_0000_0000
USC_BASE = 0x100_0000_0000
WINDOW = 1 << 32
R, W, RW = 1, 2, 3
UTILES = [(32, 32), (32, 16), (16, 16)]
# drm.rs admit_reference_render sample layouts: samples -> (uw, uh, sample_size, msctl)
LAYOUTS = {1: (32, 32, None, None), 2: (32, 32, 8, 0x44CC), 4: (32, 16, 8, 0xEAA26E26)}

# UapiRenderCommand::parse offsets shared by both layouts (name, offset, width).
BASE_LAYOUT = [
    ("flags", 0x00, 4), ("depth_dimensions", 0x04, 4), ("vdm", 0x08, 8),
    ("vh_binary", 0x10, 4), ("vh_config", 0x14, 4), ("vh_data", 0x18, 8),
    ("fh_binary", 0x20, 4), ("fh_config", 0x24, 4), ("fh_data", 0x28, 8),
    ("scissor", 0x30, 8), ("dbias", 0x38, 8), ("oq", 0x40, 8),
    ("d_base", 0x48, 8), ("d_cbase", 0x50, 8), ("d_stride", 0x58, 4), ("d_cstride", 0x5C, 4),
    ("s_base", 0x60, 8), ("s_cbase", 0x68, 8), ("s_stride", 0x70, 4), ("s_cstride", 0x74, 4),
    ("zls", 0x78, 8), ("msctl", 0x80, 8), ("heap", 0x88, 8), ("ppp", 0x90, 4),
    ("width", 0x94, 2), ("height", 0x96, 2), ("layers", 0x98, 2), ("samplers", 0x9A, 2),
    ("uw", 0x9C, 1), ("uh", 0x9D, 1), ("samples", 0x9E, 1), ("ss", 0x9F, 1),
    ("mx", 0xA0, 4), ("my", 0xA4, 4),
    ("bg", 0xA8, 4), ("bg_spec", 0xAC, 4), ("eot", 0xB0, 4), ("eot_spec", 0xB4, 4),
    ("pbg", 0xB8, 4), ("pbg_spec", 0xBC, 4), ("peot", 0xC0, 4), ("peot_spec", 0xC4, 4),
    ("dclear", 0xC8, 4), ("sclear", 0xCC, 4),
    ("vts0", 0xD0, 4), ("vts1", 0xD4, 4), ("vts2", 0xD8, 4), ("vts3", 0xDC, 4),
    ("fts0", 0xE0, 4), ("fts1", 0xE4, 4), ("fts2", 0xE8, 4), ("fts3", 0xEC, 4),
    ("eot_hi", 0xF0, 4), ("peot_hi", 0xF4, 4), ("bg_hi", 0xF8, 4), ("pbg_hi", 0xFC, 4),
]
BASE_NAMES = {name for name, _, _ in BASE_LAYOUT}
# Past 0x100 the layouts differ: tsc_lo/tsc_hi are ts_frag_end_copies[0..1]
# (m5's prior_vdm/prior_cdm), prior_vdm/prior_cdm are asahi_drm.h's, g18_* the
# asahi_drm.h suffix words (bit 25) and m5g18_* m5's (bit 21). Fields that
# overlap another layout's are never set in the same command.
EXT_LAYOUT = [("tsc_lo", 0x100, 8), ("tsc_hi", 0x108, 8), ("prior_vdm", 0x140, 8),
              ("prior_cdm", 0x148, 8)]
LAYOUT = BASE_LAYOUT + EXT_LAYOUT + \
    [(f"g18_{i}", UAPI_RENDER_SIZE + 4 * i, 4) for i in range(20)] + \
    [(f"m5g18_{i}", RENDER_SIZE + 4 * i, 4) for i in range(20)]
FIELD = {name: (offset, width) for name, offset, width in LAYOUT}
TIMESTAMP_FIELDS = [f"vts{i}" for i in range(4)] + [f"fts{i}" for i in range(4)]

# G17pRenderParameters / M5RenderControls serialization widths (Rust order).
PARAMS = [
    ("width", 4), ("height", 4), ("context_base", 8), ("context_generation", 1), ("tilemap", 8),
    ("layermeta", 8), ("heapmeta", 8), ("tpc", 8), ("tpc_size", 8), ("deflake_1", 8),
    ("deflake_2", 8), ("deflake_3", 8), ("encoder", 8), ("ta_status", 8), ("fragment_status", 8),
    ("store_pipeline_bind", 8), ("store_pipeline", 8), ("load_pipeline_bind", 8),
    ("load_pipeline", 8), ("partial_store_pipeline_bind", 8), ("partial_store_pipeline", 8),
    ("partial_load_pipeline_bind", 8), ("partial_load_pipeline", 8), ("scissor_array", 8),
    ("depth_bias_array", 8), ("aux_fb", 8), ("occlusion_query_base", 8), ("depth_buffer", 8),
    ("stencil_buffer", 8), ("depth_aux_buffer", 8), ("stencil_aux_buffer", 8),
    ("depth_stride", 8), ("stencil_stride", 8), ("depth_aux_stride", 8),
    ("stencil_aux_stride", 8), ("depth_clear_value_bits", 4), ("stencil_clear_value", 4),
    ("depth_flags", 8), ("partial_depth_flags", 8), ("depth_dimensions", 8),
    ("merge_upper_x_bits", 4), ("merge_upper_y_bits", 4), ("layers", 2), ("utile_width", 1),
    ("utile_height", 1), ("utile_config", 8), ("multisample_control", 8), ("ppp_control", 8),
    ("tib_blocks", 8), ("tile_config", 8), ("aux_fb_flags", 8), ("aux_fb_page_count", 8),
    ("cycle", 8), ("record_index", 8), ("lifecycle", 8), ("fragment_lifecycle", 8),
    ("sampler_array", 8), ("sampler_count", 4), ("process_empty_tiles", "bool"),
    ("ta_timestamp_start", 8), ("ta_timestamp_end", 8), ("fragment_timestamp_start", 8),
    ("fragment_timestamp_end", 8), ("absolute_pointers", "bool"), ("bg_resource_prefix", 8),
    ("native_pm_bytes", "bool"), ("ta_hardware_buffer_id", 4),
    ("usc_flist_hardware_buffer_id", 4), ("native_ta_registers", 4), ("gpc_perf_state_map", 4),
    ("gpc_perf_state_map_low", 4), ("gpc_perf_state_control", 4), ("parameter_buffer", 8),
]
assert len(PARAMS) == 73
STAGE = [("resource_flags", 8), ("resource_control", 8), ("ptc_max", 4), ("work_key", 8)]
CONTROLS = [("ta." + n, w) for n, w in STAGE] + [("fragment." + n, w) for n, w in STAGE] + [
    (n, 8) for n in ("ta_tile_control", "ta_dispatch_control", "fragment_raster_control",
                     "fragment_tile_flags", "store_pipeline_2_bind", "store_pipeline_2",
                     "partial_store_pipeline_2_bind", "partial_store_pipeline_2",
                     "partial_tile_flags")]


def width_of(w):
    return 1 if w == "bool" else w


PARAMS_BYTES = sum(width_of(w) for _, w in PARAMS)
CONTROLS_BYTES = sum(w for _, w in CONTROLS)


class Rng:
    """splitmix64: identical on every Python version."""

    def __init__(self, seed):
        self.state = seed & M64

    def next(self):
        self.state = (self.state + 0x9E3779B97F4A7C15) & M64
        z = self.state
        z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & M64
        z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & M64
        return z ^ (z >> 31)

    def bits(self, n):
        return self.next() & ((1 << n) - 1)

    def below(self, n):
        return self.next() % n if n > 0 else 0

    def between(self, lo, hi):
        return lo + self.below(hi - lo + 1)

    def pick(self, seq):
        return seq[self.below(len(seq))]

    def chance(self, percent):
        return self.below(100) < percent


def decode(blob, spec):
    out, at = {}, 0
    for name, w in spec:
        w = width_of(w)
        out[name] = int.from_bytes(blob[at:at + w], "little")
        at += w
    assert at == len(blob), (at, len(blob))
    return out


def encode(values, spec):
    return b"".join(values[name].to_bytes(width_of(w), "little") for name, w in spec)


def random_profile(rng, base):
    p = dict(base)
    for name, w in PARAMS:
        if rng.chance(70):
            p[name] = rng.below(2) if w == "bool" else rng.bits(8 * w)
    if rng.chance(50):
        p["bg_resource_prefix"] = rng.bits(17) << 47
    return p


def random_controls(rng, base):
    c = dict(base)
    for name, w in CONTROLS:
        if rng.chance(70):
            c[name] = rng.bits(8 * w)
    return c


def npot(v):
    r = 1
    while r < v:
        r <<= 1
    return r


def ceil_div(a, b):
    return -(-a // b)


def depth_sizes(width, height, samples, bytes_per_sample):
    """Python transcription of validate_m5_reference_depth's sizes (checked:
    every admission case must be accepted, every short one refused)."""
    sw = width * (2 if samples == 4 else 1)
    sh = height * (2 if samples > 1 else 1)
    tw, th = {4: (64, 64), 2: (128, 64), 1: (128, 128)}[bytes_per_sample]
    if sw >= tw and sh >= th:
        data = ceil_div(sw, tw) * ceil_div(sh, th) * 0x4000
    else:
        data = ceil_div(npot(sw) * npot(sh) * bytes_per_sample, 128) * 128
    meta = ceil_div(ceil_div(npot(sw), 16) * ceil_div(npot(sh), 16) * 8, 128) * 128
    return sw, sh, data, meta


class Cmd:
    """One render command plus everything the translator reads."""

    def __init__(self, fields, length, regions, profile, controls, win=None, va=None, fa=None):
        self.f = dict(fields)
        self.length = length
        self.extra = {}
        self.regions = list(regions)
        self.profile = profile
        self.controls = controls
        self.win = win or (USC_BASE, DRIVER_BASE, USER_END)
        self.va = va
        self.fa = fa

    def copy(self):
        def dup(v):
            return v if v is None or isinstance(v, (bytes, bytearray)) else list(v)
        c = Cmd(self.f, self.length, self.regions, self.profile, self.controls, self.win,
                dup(self.va), dup(self.fa))
        c.extra = dict(self.extra)
        return c

    def payload(self):
        raw = bytearray(max(self.length, UAPI_G18_SIZE, max(self.extra, default=0) + 1))
        for name, value in self.f.items():
            offset, width = FIELD[name]
            raw[offset:offset + width] = (value & ((1 << (8 * width)) - 1)).to_bytes(width, "little")
        for offset, value in self.extra.items():
            raw[offset] = value
        return bytes(raw[:self.length])


def hexb(b):
    return b.hex() if b else "-"


def attachment_bytes(entries):
    """entries: (address, size[, reserved_lo, reserved_hi])."""
    if entries is None:
        return None
    if isinstance(entries, (bytes, bytearray)):
        return bytes(entries)
    out = b""
    for e in entries:
        lo, hi = (e[2], e[3]) if len(e) > 2 else (0, 0)
        out += (e[0].to_bytes(8, "little") + e[1].to_bytes(8, "little") +
                lo.to_bytes(4, "little") + hi.to_bytes(4, "little"))
    return out


class CaseFile:
    def __init__(self):
        self.lines = []
        self.meta = {}

    def add(self, cid, op, cls, fields, expect=None):
        assert cid not in self.meta and " " not in cid, cid
        parts = [cid, op]
        for key, value in fields.items():
            if value is None:
                value = "-"
            elif isinstance(value, int):
                assert 0 <= value <= M64, (cid, key, value)
                value = format(value, "x")
            assert " " not in value and "=" not in value, (cid, key)
            parts.append(f"{key}={value}")
        self.lines.append(" ".join(parts))
        self.meta[cid] = {"op": op, "class": cls}
        if expect is not None:
            self.meta[cid]["expect"] = expect

    def text(self):
        return "\n".join(self.lines) + "\n"

    def job(self, cid, cls, cmd, enc, generation, expect=None):
        """The "job" op: the submit fields, then what agxw_agx3_job.c /
        graphics_job.rs do with the result at the job E2E's placements
        (integration/agx-wddm-g17-job X_*, the 2026-09-12 J813 log's) for
        `generation`. `enc` is the encoders harness's cases module: its
        graphics_job.rs transcription (PLACEMENT, from_memory, the
        encode_descriptors / rebuild_retired_frame overrides) is reused, not
        copied."""
        pl, user, high = enc.PLACEMENT, enc.USER, enc.JOB_HIGH
        # graphics_job.rs:102-114 from_memory, target_memory.rs:46-57 apply().
        own = [user, pl["target"], pl["target"] + 0x1000, pl["tpc"], pl["deflake"],
               pl["deflake"] + 0x40, pl["deflake"] + 0x340, pl["ta_status"], pl["fragment_status"],
               pl["auxiliary"], pl["scene"] - user + 0x40, (pl["metrics"] + 0x40 - user) | 1, 0, 1,
               high + 0x38000, high + 0x38008, high + 0x38000, high + 0x38008]
        f = {"payload": hexb(cmd.payload())}
        va, fa = attachment_bytes(cmd.va), attachment_bytes(cmd.fa)
        f["va"] = "-" if va is None else va.hex()
        f["fa"] = "-" if fa is None else fa.hex()
        f["win"] = "%x:%x:%x" % cmd.win
        f["profile"] = encode(cmd.profile, PARAMS).hex()
        f["controls"] = encode(cmd.controls, CONTROLS).hex()
        f["regions"] = ",".join("%x:%x:%x" % r for r in cmd.regions) or "-"
        f["own"] = ":".join(format(v, "x") for v in own)
        f["obj"] = "%x:%x:%x:%x" % (high + 0x8000, high + 0xC000, high + 0x30080, high + 0x32800)
        f["mt"] = "%x:0:0:0:1" % enc.CONTEXT_ID
        f["mf"] = "%x:0:0:0:0" % enc.CONTEXT_ID
        f["low"] = "%x:%x" % (enc.JOB_LOW, enc.JOB_LOW + 0x4000)
        f["usc"] = "%x:%x:%x" % (high + 0x1C000, enc.USC_CAPACITY, high + 0x24000)
        f["ov"] = enc.job_overrides(generation)
        self.add(cid, "job", cls, f, expect)

    def command(self, cid, op, cls, cmd, expect=None):
        f = {"payload": hexb(cmd.payload())}
        if op in ("translate", "submit"):
            va, fa = attachment_bytes(cmd.va), attachment_bytes(cmd.fa)
            f["va"] = "-" if va is None else va.hex()
            f["fa"] = "-" if fa is None else fa.hex()
            f["win"] = "%x:%x:%x" % cmd.win
            f["profile"] = encode(cmd.profile, PARAMS).hex()
        if op == "submit":
            f["controls"] = encode(cmd.controls, CONTROLS).hex()
        if op in ("translate", "submit", "depth"):
            f["regions"] = ",".join("%x:%x:%x" % r for r in cmd.regions) or "-"
        if op in ("translate", "submit", "depth", "admit") and cmd.va is not None and \
                len(attachment_bytes(cmd.va)) > 0xFFFF:
            raise AssertionError(cid)
        assert len(cmd.payload()) <= 0xFFFF, cid
        self.add(cid, op, cls, f, expect)


# ---- Base commands ---------------------------------------------------------------------------

def triangle_cmd(tri):
    fields = {}
    raw = tri["command"]
    for name, offset, width in BASE_LAYOUT:
        if offset + width <= len(raw):
            fields[name] = int.from_bytes(raw[offset:offset + width], "little")
    cmd = Cmd(fields, len(raw), [], tri["profile"], tri["controls"])
    for offset in range(0x100, len(raw)):
        if raw[offset]:
            cmd.extra[offset] = raw[offset]
    cmd.regions = triangle_regions(fields)
    return cmd


def triangle_regions(f):
    """The pages the triangle reads: VDM, scissor, depth bias and the BG/EOT
    programs in the queue's USC window."""
    return [(f["vdm"] & ~0x3FFF, 0x4000, R), (f["scissor"] & ~0x3FFF, 0x4000, R),
            (f["dbias"] & ~0x3FFF, 0x4000, R), (USC_BASE + 0x170000, 0x1000, R)]


def rich_cmd(tri, rng):
    """Every optional translate feature on: layers, MSAA, Z/S with compression
    and array strides, samplers, occlusion query, attachments, high words."""
    f = {name: 0 for name in BASE_NAMES}
    f.update(flags=PET | RSRC_HI | DBIAS_INT, width=1920, height=1080, layers=4, uw=32, uh=16,
             samples=4, ss=8, vdm=0x18_0000_0004, scissor=0x18_0001_0008,
             dbias=0x18_0002_0010, oq=0x18_0003_0018,
             d_base=0x20_0000_0000, d_stride=(3 << 14) | 1, d_cbase=0x21_0000_0000,
             d_cstride=1 << 14, s_base=0x22_0000_0000, s_stride=1,
             zls=0x0408_8044, msctl=0xEAA26E26, heap=0x24_0000_0000, samplers=16,
             ppp=0x202, mx=0x3BDDB3D9, my=0x3BDDB3D9,
             bg=0x170205, eot=0x170400, pbg=0x170001, peot=0x170407,
             bg_spec=0x40, eot_spec=0x8, pbg_spec=0x41, peot_spec=0x9,
             bg_hi=0xFFFF8000, eot_hi=0x12345678, pbg_hi=0xFFFF8001, peot_hi=0x9ABCDEF0,
             dclear=0x3F800000, sclear=0x3AB, depth_dimensions=0x0437077F,
             vts0=1, vts1=0x40, vts2=1, vts3=0x48, fts0=2, fts1=0x80, fts2=2, fts3=0x88)
    regions = [
        (0x18_0000_0000, 0x4000, R), (0x18_0001_0000, 0x4000, R), (0x18_0002_0000, 0x4000, R),
        (0x18_0003_0000, 0x4000, W),
        (0x20_0000_0000, 0x10000 * 3 + 1, RW), (0x21_0000_0000, 0x100 * 3 + 1, RW),
        (0x22_0000_0000, 0x4000 * 3 + 1, RW), (0x24_0000_0000, 16 * 8, R),
        (USC_BASE + 0x170000, 0x1000, R), (0x30_0000_0000, 0x10000, W),
    ]
    va = [(0x30_0000_0000 + i * 0x1000, 0x1000) for i in range(3)]
    fa = [(0x30_0000_8000 + i * 0x800, 0x800) for i in range(2)]
    return Cmd(f, MESA_RENDER_SIZE, regions, tri["profile"], tri["controls"], va=va, fa=fa)


def admission_cmd(tri, samples=1, width=256, height=256, depth=None, stencil=None,
                  flags=PET | RSRC_HI, ss=None, clear=0x3F800000, transfers=True,
                  stride=0, short=None):
    """A payload inside the drm.rs envelope. depth in (None, 'z32', 'z32c',
    'z16'); stencil in (None, 's8', 's8c'). short=('depth'|'dmeta'|'stencil'|
    'smeta') makes that region one byte too small."""
    base = triangle_cmd(tri)
    f = base.f
    uw, uh, layout_ss, msctl = LAYOUTS[samples]
    f.update(flags=flags, width=width, height=height, layers=1, samples=samples, uw=uw, uh=uh,
             ss=layout_ss if layout_ss is not None else (4 if ss is None else ss),
             msctl=msctl if msctl is not None else 0x88)
    regions = triangle_regions(f)
    zls = 0
    planes = []
    if depth:
        bps = 2 if depth == "z16" else 4
        planes.append(("d", bps, depth.endswith("c"), 0x88000, 0x44, 0x40_0000_0000))
        if depth == "z16":
            zls |= 2 << 25
    if stencil:
        planes.append(("s", 1, stencil.endswith("c"), 0x44000, 0x110, 0x48_0000_0000))
    for prefix, bps, compressed, xfer, comp, address in planes:
        _, _, data, meta = depth_sizes(width, height, samples, bps)
        f[prefix + "_base"] = address
        f[prefix + "_stride"] = stride
        regions.append((address, data - (1 if short == ("depth" if prefix == "d" else "stencil")
                                         else 0), RW))
        if compressed:
            f[prefix + "_cbase"] = address + 0x1_0000_0000
            regions.append((address + 0x1_0000_0000,
                            meta - (1 if short == ("dmeta" if prefix == "d" else "smeta") else 0),
                            RW))
            zls |= comp
        if transfers:
            zls |= xfer
    f["zls"] = zls
    f["depth_dimensions"] = ((width - 1) | ((height - 1) << 16)) if planes else 0
    f["dclear"] = clear
    base.regions = regions
    return base


# ---- Case families ---------------------------------------------------------------------------

def add_triangle(cases, tri):
    t = triangle_cmd(tri)
    for op in ("parse", "admit", "depth", "translate", "submit"):
        cases.command(f"triangle.{op}", op, "triangle", t, expect="OK")
    # The same command at every payload length a userspace might send
    # (320: Mesa cd05d39 on M5; 336: with exact-prior words; 448: the triangle
    # client and ..._with_ray_query; 528: with the G18 suffix).
    for length in (240, 256, 272, 320, 336, 352, 448, 528, 1000):
        c = t.copy()
        c.length = length
        for op in ("parse", "translate", "submit"):
            cases.command(f"triangle.len{length}.{op}", op, "triangle", c, expect="OK")


def add_admission(cases, tri):
    """The drm.rs admission envelope: every sample layout, Z/S format and
    compression choice, around the AIL tile and 16-sample boundaries."""
    sizes = [(1, 1), (7, 9), (15, 16), (16, 15), (16, 16), (63, 64), (64, 64), (65, 63),
             (127, 129), (128, 128), (256, 256), (1000, 37), (1920, 1080), (4096, 4096),
             (16384, 16384), (16384, 1), (1, 16384)]
    planes = [(None, None), ("z32", None), ("z32c", None), ("z16", None), (None, "s8"),
              (None, "s8c"), ("z32", "s8"), ("z32c", "s8c"), ("z16", "s8"), ("z16", "s8c")]
    n = 0
    for samples in (1, 2, 4):
        for width, height in sizes:
            sw = width * (2 if samples == 4 else 1)
            sh = height * (2 if samples > 1 else 1)
            for depth, stencil in planes:
                compressed = (depth or "").endswith("c") or (stencil or "").endswith("c")
                if compressed and (sw < 16 or sh < 16):
                    expect = "ERR:Depth(ZlsFields)"
                else:
                    expect = "OK"
                c = admission_cmd(tri, samples, width, height, depth, stencil)
                cid = f"admission.{samples}x.{width}x{height}.{depth}.{stencil}"
                cases.command(cid + ".submit", "submit", "admission", c, expect=expect)
                cases.command(cid + ".admit", "admit", "admission", c, expect="OK")
                cases.command(cid + ".depth", "depth", "admission", c,
                              expect=expect.replace("Depth(", "").rstrip(")")
                              if expect != "OK" else "OK")
                n += 1
                if expect == "OK" and (depth or stencil):
                    for short in ("depth", "dmeta", "stencil", "smeta"):
                        if (short in ("depth", "dmeta") and not depth) or \
                           (short in ("stencil", "smeta") and not stencil) or \
                           (short == "dmeta" and not depth.endswith("c")) or \
                           (short == "smeta" and not stencil.endswith("c")):
                            continue
                        s = admission_cmd(tri, samples, width, height, depth, stencil, short=short)
                        cases.command(f"{cid}.short_{short}.submit", "submit", "admission", s,
                                      expect="ERR:Depth(AddressRange)")
    # Envelope edges (single changes on an admitted Z32+S8 1x command).
    for name, change in [
        ("no_transfers", dict(transfers=False)), ("nan_clear", dict(clear=0x7F800001)),
        ("inf_clear", dict(clear=0x7F800000)), ("neg_nan_clear", dict(clear=0xFFC00000)),
        ("neg_clear", dict(clear=0xBF800000)), ("stride_page", dict(stride=0x4001)),
        ("stride_bad", dict(stride=2)), ("dbias_int", dict(flags=PET | RSRC_HI | DBIAS_INT)),
        ("flags_zero", dict(flags=0)), ("ss32", dict(ss=32)), ("ss33", dict(ss=33)),
        ("ss255", dict(ss=255)), ("ss0", dict(ss=0)),
    ]:
        c = admission_cmd(tri, 1, 640, 480, "z32", "s8", **change)
        cases.command(f"admission.edge.{name}.submit", "submit", "admission", c)
        cases.command(f"admission.edge.{name}.translate", "translate", "admission", c)
    return n


def add_mesa(cases, tri):
    """FAILURE-MODEL 34: the admission envelope as Mesa cd05d39 sends it on M5
    (the 320-byte drm_asahi_cmd_render, bytes 256..319 zero, no prior words).
    add_admission already sends the same commands at 448 bytes."""
    sizes = [(1, 1), (16, 16), (64, 64), (127, 129), (256, 256), (1920, 1080), (16384, 16384)]
    planes = [(None, None), ("z32", None), ("z32c", None), ("z16", None), (None, "s8"),
              (None, "s8c"), ("z32", "s8"), ("z32c", "s8c"), ("z16", "s8c")]
    for samples in (1, 2, 4):
        for width, height in sizes:
            sw = width * (2 if samples == 4 else 1)
            sh = height * (2 if samples > 1 else 1)
            for depth, stencil in planes:
                compressed = (depth or "").endswith("c") or (stencil or "").endswith("c")
                expect = "ERR:Depth(ZlsFields)" if compressed and (sw < 16 or sh < 16) else "OK"
                c = admission_cmd(tri, samples, width, height, depth, stencil)
                c.length = MESA_RENDER_SIZE
                cid = f"mesa320.{samples}x.{width}x{height}.{depth}.{stencil}"
                cases.command(cid + ".submit", "submit", "mesa", c, expect=expect)
                cases.command(cid + ".parse", "parse", "mesa", c, expect="OK")


def add_prior(cases, tri):
    """FAILURE-MODEL 32: the 336-byte drm_asahi_cmd_render_with_prior. Zero
    ordinals are admitted; any nonzero one is refused on the submit path."""
    t = triangle_cmd(tri)
    for vdm, cdm in [(0, 0), (1, 0), (0, 1), (5, 7), (M64, 0), (0, M64), (M64, M64),
                     (1 << 32, 0), (0, 1 << 63)]:
        for length in (PRIOR_RENDER_SIZE, UAPI_RENDER_SIZE):
            c = t.copy()
            c.f.update(prior_vdm=vdm, prior_cdm=cdm)
            c.length = length
            for op in ("parse", "translate", "submit"):
                cases.command(f"prior.{length}.{vdm:x}.{cdm:x}.{op}", op, "prior", c)


def add_barriers(cases, rng):
    """FAILURE-MODEL 35: the barrier rule for a submit's only hardware command."""
    values = [0, 1, 2, 3, 0x7FFF, 0x8000, 0xFFFE, 0xFFFF] + [rng.bits(16) for _ in range(4)]
    for vdm in values:
        for cdm in values:
            cases.add(f"barrier.{vdm:x}.{cdm:x}", "barrier", "barrier", {"vdm": vdm, "cdm": cdm})


def sweep_values(width, base, rng):
    top = (1 << (8 * width)) - 1
    vals = {0, 1, 2, 3, 4, 7, 8, 0x10, 0x20, 0x7F, 0x80, 0xFF, top, top - 1, top >> 1,
            (top >> 1) + 1, base ^ 1, (base + 1) & top, (base - 1) & top, rng.bits(8 * width),
            rng.bits(8 * width) & 0xFF}
    if width >= 2:
        vals |= {0x7FF, 0x800, 0x801, 0x3FFF, 0x4000, 0x4001, 0x8000, 2048, 2049, 16384, 16385}
    if width >= 4:
        vals |= {0x7F800000, 0x7F800001, 0xFFFFFFF8, 0xFFFFFFFC, 0x170000, 0x170207,
                 (base + 4) & top, (base | 0x3FFF) & top}
    if width == 8:
        vals |= {M32, 1 << 32, 1 << 63, M64 - 7, M64 - 3, (base + 8) & top, (base - 8) & top,
                 (base + 0x4000) & top, (base + 2) & top, (base + 0x3FF8) & top}
    return sorted(v & top for v in vals)


def add_sweeps(cases, tri, rng):
    """Single-field mutations of valid commands."""
    bases = [("rich", rich_cmd(tri, rng), "translate"),
             ("triangle", triangle_cmd(tri), "submit"),
             ("zs", admission_cmd(tri, 2, 300, 200, "z32c", "s8c"), "submit")]
    for label, base, op in bases:
        for name, offset, width in BASE_LAYOUT + EXT_LAYOUT:
            current = base.f.get(name, 0)
            for v in sweep_values(width, current, rng):
                if v == current:
                    continue
                c = base.copy()
                c.f[name] = v
                c.length = max(c.length, UAPI_RENDER_SIZE if name in ("prior_vdm", "prior_cdm")
                               else MESA_RENDER_SIZE)
                cases.command(f"sweep.{label}.{name}.{v:x}", op, "mutation", c)
        for bit in range(32):
            for mode in ("or", "only"):
                c = base.copy()
                c.f["flags"] = (c.f["flags"] | (1 << bit)) if mode == "or" else (1 << bit)
                c.length = max(c.length, UAPI_G18_SIZE)
                cases.command(f"sweep.{label}.flagbit{bit}.{mode}", op, "mutation", c)
                if label == "rich":
                    cases.command(f"sweep.{label}.flagbit{bit}.{mode}.submit", "submit",
                                  "mutation", c)


def add_parse(cases, tri, rng):
    """Payload lengths, the G18 flag and the zero-tail rules."""
    t = triangle_cmd(tri)
    for flags in (0, PET, G18_FLAG, G18_HEADER_FLAG, G18_FLAG | G18_HEADER_FLAG, M32):
        for length in list(range(0, 9)) + [239, 240, 241, 255, 256, 257, 271, 272, 273, 300,
                                            319, 320, 321, 335, 336, 337, 351, 352, 353, 447,
                                            448, 449, 527, 528, 529, 1000]:
            c = t.copy()
            c.f["flags"] = flags
            c.length = length
            cases.command(f"parse.len.{flags:x}.{length}", "parse", "boundary", c)
            if length in (4, 272, 320, 336, 352, 448, 528):
                cases.command(f"parse.len.{flags:x}.{length}.translate", "translate", "boundary", c)
    # A 1..3-byte payload whose zero-extended flags carry bit 21 is not G18.
    for raw in (b"\x00\x00\x20", b"\x00\x00", b"\x02", b"\x12\x00\x20\x00"):
        cases.add(f"parse.short.{raw.hex()}", "parse", "boundary", {"payload": raw.hex()})
    # A nonzero byte at each offset past the shared prefix, three flag states:
    # ts copies, prior words, ray queries, the G18 suffix and the tail of both
    # layouts. The submit op on the plain flags shows which of them the KMD admits.
    for flags in (PET | RSRC_HI, G18_FLAG, G18_HEADER_FLAG):
        for offset in range(256, 560):
            c = t.copy()
            c.f["flags"] = flags
            c.length = 560
            c.extra[offset] = 0x5A
            cases.command(f"parse.tail.{flags:x}.{offset}", "parse", "boundary", c)
            if flags == PET | RSRC_HI and offset % 4 == 0:
                c.f["flags"] = t.f["flags"]
                cases.command(f"parse.tail.submit.{offset}", "submit", "boundary", c)
    # G18 resource words are read only with the flag (m5: bit 21 at 272;
    # asahi_drm.h: bit 25 at 448).
    for i in range(20):
        c = t.copy()
        c.f["flags"] = G18_FLAG | PET
        c.f[f"m5g18_{i}"] = 0x1000 + i
        c.length = G18_SIZE
        cases.command(f"parse.g18word.m5.{i}", "parse", "boundary", c)
        c = t.copy()
        c.f["flags"] = G18_HEADER_FLAG | PET
        c.f[f"g18_{i}"] = 0x1000 + i
        c.length = UAPI_G18_SIZE
        cases.command(f"parse.g18word.uapi.{i}", "parse", "boundary", c)
    for i in range(150):
        c = t.copy()
        for name, offset, width in BASE_LAYOUT:
            if name != "flags":
                c.f[name] = rng.bits(8 * width)
        c.f["flags"] = rng.bits(32) & ~(G18_FLAG | G18_HEADER_FLAG)
        c.length = rng.pick([272, 320, 336, 352, 448, 600])
        cases.command(f"parse.random.{i}", "parse", "random", c, expect="OK")


def add_attachments(cases, rng):
    ok = [(0x30_0000_0000 + 0x1000 * i, 0x1000) for i in range(16)]
    shapes = {
        "empty": b"", "one": attachment_bytes(ok[:1]), "sixteen": attachment_bytes(ok),
        "seventeen": attachment_bytes(ok + ok[:1]),
        "len1": b"\x01", "len23": bytes(23), "len25": bytes(25), "len409": bytes(409),
        "len408": bytes(408), "len384_zero": bytes(384),
        "res0_lo": attachment_bytes([(1, 2, 1, 0)]), "res0_hi": attachment_bytes([(1, 2, 0, 1)]),
        "res7": attachment_bytes(ok[:7] + [(1, 2, 0x80000000, 0)] + ok[8:]),
        "res15": attachment_bytes(ok[:15] + [(1, 2, 0, M32)]),
        "res17": attachment_bytes(ok + [(1, 2, 1, 0)]),
        "max": attachment_bytes([(M64, M64)] * 3),
    }
    for name, raw in shapes.items():
        cases.add(f"attachments.{name}", "attachments", "boundary", {"raw": hexb(raw)})
    for i in range(60):
        n = rng.between(0, 17)
        entries = [(rng.bits(64), rng.bits(64), 0 if rng.chance(90) else rng.bits(32),
                    0 if rng.chance(90) else rng.bits(32)) for _ in range(n)]
        raw = attachment_bytes(entries)
        if rng.chance(15):
            raw = raw[:max(0, len(raw) - rng.between(1, 5))]
        cases.add(f"attachments.random.{i}", "attachments", "fuzz", {"raw": hexb(raw)})


def add_window(cases, rng):
    G = WINDOW
    wins = {
        "default": (USC_BASE, DRIVER_BASE, USER_END), "base_zero": (0, 0, G),
        "misaligned": (USC_BASE + 0x1000, DRIVER_BASE, USER_END),
        "misaligned_hi": (USC_BASE | (1 << 31), DRIVER_BASE, USER_END),
        "below_start": (G, 2 * G, USER_END), "at_start": (2 * G, 2 * G, USER_END),
        "end_exact": (USC_BASE, 0, USC_BASE + G), "end_short": (USC_BASE, 0, USC_BASE + G - 1),
        "top": (M64 - G + 1, 0, M64), "overflow": ((M64 >> 32) << 32, 0, M64),
        "end_le_base": (USC_BASE, 0, USC_BASE),
    }
    for name, w in wins.items():
        cases.add(f"window.{name}", "window", "boundary", {"win": "%x:%x:%x" % w})
    for i in range(50):
        base = rng.pick([rng.bits(64), rng.bits(42) << 32 & M64, rng.bits(10) << 32])
        start = rng.pick([0, base, (base - 1) & M64, (base + 1) & M64, rng.bits(64)])
        end = rng.pick([M64, (base + G) & M64, (base + G - 1) & M64, rng.bits(64)])
        cases.add(f"window.random.{i}", "window", "fuzz", {"win": "%x:%x:%x" % (base, start, end)})


def add_boundaries(cases, tri, rng):
    """Range limits and address rules on the rich and triangle bases."""
    rich = rich_cmd(tri, rng)
    tri_cmd = triangle_cmd(tri)

    def both(name, change, bases=(("rich", rich, "translate"), ("tri", tri_cmd, "submit"))):
        for label, base, op in bases:
            c = base.copy()
            change(c)
            cases.command(f"bound.{label}.{name}", op, "boundary", c)
            if op == "submit":
                cases.command(f"bound.{label}.{name}.translate", "translate", "boundary", c)

    def setf(**kw):
        return lambda c: c.f.update(kw)

    for v in (0, 1, 2, 16383, 16384, 16385, 0xFFFF):
        both(f"width{v}", setf(width=v))
        both(f"height{v}", setf(height=v))
    for v in (0, 1, 2, 2047, 2048, 2049, 0xFFFF):
        both(f"layers{v}", setf(layers=v))
    for uw in (0, 8, 16, 32, 64, 255):
        for uh in (0, 8, 16, 32, 64):
            both(f"utile{uw}x{uh}", setf(uw=uw, uh=uh))
    for s in (0, 1, 2, 3, 4, 5, 8, 16, 255):
        both(f"samples{s}", setf(samples=s))
    # Tile buffer: utile bytes 32768 is accepted, more is refused; blocks round up.
    for uw, uh, samples in [(32, 32, 1), (32, 32, 2), (32, 16, 4), (16, 16, 4), (16, 16, 1)]:
        cap = 32768 // (uw * uh * samples)
        for ss in sorted({0, 1, 2, 3, cap - 1, cap, cap + 1, 255} - {-1}):
            if 0 <= ss <= 255:
                both(f"tib.{uw}x{uh}x{samples}.ss{ss}", setf(uw=uw, uh=uh, samples=samples, ss=ss),
                     bases=(("rich", rich, "translate"),))
    # Address alignment and range around the region edges.
    for field, align, region_index in (("vdm", 4, 0), ("scissor", 8, 1), ("dbias", 8, 2),
                                       ("oq", 8, 3)):
        base_addr, size, _ = rich.regions[region_index]
        for v in sorted({0, 1, 2, 4, 8, base_addr, base_addr + size - align, base_addr + size - 4,
                         base_addr + size - 8, base_addr + size, base_addr - align, M64 - 7,
                         M64 - 3, M64 & ~(align - 1), 1 << 63}):
            both(f"{field}.{v:x}", setf(**{field: v & M64}), bases=(("rich", rich, "translate"),))
        for perm in (0, R, W, RW):
            def change(c, i=region_index, p=perm):
                b, s, _ = c.regions[i]
                c.regions[i] = (b, s, p)
            both(f"{field}.perm{perm}", change, bases=(("rich", rich, "translate"),))
    # ZLS: each rule, strides and the layered size edge.
    for plane in ("d", "s"):
        for name, change in [
            ("base0_cbase", {plane + "_base": 0}),
            ("base0_only_stride", {plane + "_base": 0, plane + "_cbase": 0,
                                   plane + "_cstride": 0, plane + "_stride": 1}),
            ("base0_only_cstride", {plane + "_base": 0, plane + "_cbase": 0,
                                    plane + "_stride": 0, plane + "_cstride": 1 << 14}),
            ("cbase0_cstride", {plane + "_cbase": 0, plane + "_cstride": 1 << 14}),
            ("stride0", {plane + "_stride": 0}),
            ("stride2", {plane + "_stride": 2}), ("stride3fff", {plane + "_stride": 0x3FFF}),
            ("stride4000", {plane + "_stride": 0x4000}), ("stride4001", {plane + "_stride": 0x4001}),
            ("stridemax", {plane + "_stride": 0xFFFFC001}),
            ("cstride1", {plane + "_cstride": 1, plane + "_cbase": 0x2F_0000_0000}),
            ("cstride2000", {plane + "_cstride": 0x2000, plane + "_cbase": 0x2F_0000_0000}),
            ("cstridemax", {plane + "_cstride": 0xFFFFC000, plane + "_cbase": 0x2F_0000_0000}),
            ("base_top", {plane + "_base": M64 - 0x100}),
            ("cbase_top", {plane + "_cbase": M64 - 0x80, plane + "_cstride": 0}),
        ]:
            both(f"zls.{plane}.{name}", setf(**change), bases=(("rich", rich, "translate"),))
        for layers in (1, 2, 3, 4, 5, 2048):
            both(f"zls.{plane}.layers{layers}", setf(layers=layers),
                 bases=(("rich", rich, "translate"),))
    # Samplers.
    for count, heap in [(0, 0), (0, 0x24_0000_0000), (1, 0), (1, 0x24_0000_0000),
                        (16, 0x24_0000_0000), (17, 0x24_0000_0000), (16, 0x24_0000_0004),
                        (1024, 0x24_0000_0000), (1025, 0x24_0000_0000), (1025, 0),
                        (0xFFFF, 0x24_0000_0001), (16, M64 - 0x7F), (16, M64 & ~7)]:
        both(f"sampler.{count}.{heap:x}", setf(samplers=count, heap=heap),
             bases=(("rich", rich, "translate"),))
    # Helper programs: each word.
    for name in ("vh_binary", "vh_config", "vh_data", "fh_binary", "fh_config", "fh_data"):
        both(f"helper.{name}", setf(**{name: 1}))
        both(f"helper.{name}.top", setf(**{name: 1 << (8 * FIELD[name][1] - 1)}))
    # USC programs: tags and the window.
    for prog in ("bg", "eot", "pbg", "peot"):
        for tag in (0, 1, 7, 8, 0x170000, 0x170007, 0x170FF8, 0x170FFC, 0x171000, 0xFFFFFFF8,
                    0xFFFFFFFF):
            both(f"program.{prog}.{tag:x}", setf(**{prog: tag}))
    for name, win in [("misaligned", (USC_BASE + 8, DRIVER_BASE, USER_END)),
                      ("start", (USC_BASE, USC_BASE + 1, USER_END)),
                      ("end", (USC_BASE, DRIVER_BASE, USC_BASE + WINDOW - 1)),
                      ("overflow", ((M64 >> 32) << 32, 0, M64)),
                      ("top", (M64 - 2 * WINDOW + 1, 0, M64))]:
        def change(c, w=win):
            c.win = w
            c.regions.append((w[0] + 0x170000, 0x1000, R))
        both(f"window.{name}", change)
    # Attachments.
    for name, va, fa in [
        ("none", None, None), ("empty", [], []), ("sixteen", [(0x30_0000_0000, 0x10)] * 16, None),
        ("zero_size", [(0x30_0000_0000, 0)], None), ("edge", [(0x30_0000_FFF0, 0x10)], None),
        ("over_edge", [(0x30_0000_FFF0, 0x11)], None), ("wrap", [(M64 - 0xF, 0x10)], None),
        ("wrap1", [(M64, 1)], None), ("frag_bad", None, [(0x40_0000_0000, 8)]),
        ("vert_bad_frag_bad", [(0x41_0000_0000, 8)], [(0x40_0000_0000, 8)]),
        ("seventeen", [(0x30_0000_0000, 0x10)] * 17, None),
        ("reserved", [(0x30_0000_0000, 0x10, 1, 0)], None),
        ("frag_reserved", None, [(0x30_0000_0000, 0x10, 0, 1)]),
        ("len23", bytes(23), None), ("frag_len25", None, bytes(25)),
        ("len409_and_frag_bad", bytes(409), [(0x40_0000_0000, 8)]),
    ]:
        def change(c, v=va, f=fa):
            c.va, c.fa = v, f
        both(f"attach.{name}", change)
    # Resource words with and without RSRC_SPEC_HI, random prefixes.
    for i in range(24):
        c = rich.copy()
        c.f["flags"] = rng.pick([PET, PET | RSRC_HI, 0, RSRC_HI | DBIAS_INT])
        for name in ("bg_spec", "eot_spec", "pbg_spec", "peot_spec", "bg_hi", "eot_hi",
                     "pbg_hi", "peot_hi"):
            c.f[name] = rng.bits(32)
        c.profile = dict(c.profile, bg_resource_prefix=rng.bits(64))
        cases.command(f"bound.rsrc.{i}", "translate", "boundary", c, expect="OK")


# Named faults for refusal-order pairs; each is applied to a valid command.
def _region(c, index, value):
    c.regions[index] = value


FAULTS = [
    ("unknown_flag", lambda c: c.f.update(flags=c.f["flags"] | (1 << 3))),
    ("probe_flag", lambda c: c.f.update(flags=c.f["flags"] | (1 << 31))),
    ("scratch_flag", lambda c: c.f.update(flags=c.f["flags"] | SCRATCH)),
    ("width0", lambda c: c.f.update(width=0)),
    ("height_big", lambda c: c.f.update(height=16385)),
    ("layers0", lambda c: c.f.update(layers=0)),
    ("layers_big", lambda c: c.f.update(layers=2049)),
    ("utile", lambda c: c.f.update(uw=16, uh=32)),
    ("samples3", lambda c: c.f.update(samples=3)),
    ("tilebuffer", lambda c: c.f.update(ss=255)),
    ("vdm_align", lambda c: c.f.update(vdm=c.f["vdm"] + 2)),
    ("vdm_zero", lambda c: c.f.update(vdm=0)),
    ("vdm_unmapped", lambda c: c.f.update(vdm=0x7F_0000_0000)),
    ("scissor_zero", lambda c: c.f.update(scissor=0)),
    ("scissor_unmapped", lambda c: c.f.update(scissor=0x7F_0001_0000)),
    ("dbias_align", lambda c: c.f.update(dbias=0x18_0002_0014)),
    ("dbias_unmapped", lambda c: c.f.update(dbias=0x7F_0002_0000)),
    ("oq_align", lambda c: c.f.update(oq=0x18_0003_001C)),
    ("oq_unmapped", lambda c: c.f.update(oq=0x7F_0003_0000)),
    ("depth_fields", lambda c: c.f.update(d_base=0, d_stride=1)),
    ("depth_stride", lambda c: c.f.update(d_base=0x20_0000_0000, d_stride=2)),
    ("depth_unmapped", lambda c: c.f.update(d_base=0x7F_1000_0000)),
    ("stencil_cstride", lambda c: c.f.update(s_cbase=0x23_0000_0000, s_cstride=0x2000)),
    ("stencil_unmapped", lambda c: c.f.update(s_base=0x7F_2000_0000, s_stride=1)),
    ("sampler_count", lambda c: c.f.update(samplers=1025, heap=0x24_0000_0000)),
    ("sampler_pair", lambda c: c.f.update(heap=0, samplers=4)),
    ("sampler_align", lambda c: c.f.update(heap=0x24_0000_0004, samplers=4)),
    ("sampler_unmapped", lambda c: c.f.update(heap=0x7F_3000_0000, samplers=4)),
    ("helper", lambda c: c.f.update(fh_data=1)),
    ("window_align", lambda c: setattr(c, "win", (USC_BASE + 0x4000, DRIVER_BASE, USER_END))),
    ("window_range", lambda c: setattr(c, "win", (USC_BASE, DRIVER_BASE, USC_BASE))),
    ("program_zero", lambda c: c.f.update(pbg=0)),
    ("program_unmapped", lambda c: c.f.update(peot=0x200000)),
    ("vertex_unmapped", lambda c: setattr(c, "va", [(0x7F_4000_0000, 8)])),
    ("fragment_empty", lambda c: setattr(c, "fa", [(0x30_0000_0000, 0)])),
    ("vertex_reserved", lambda c: setattr(c, "va", [(0x30_0000_0000, 8, 0, 1)])),
    ("fragment_size", lambda c: setattr(c, "fa", bytes(47))),
    ("tail", lambda c: (setattr(c, "length", 400), c.extra.__setitem__(300, 1))),
    ("g18_short", lambda c: (c.f.update(flags=c.f["flags"] | G18_FLAG),
                             setattr(c, "length", RENDER_SIZE))),
    ("g18u_short", lambda c: (c.f.update(flags=c.f["flags"] | G18_HEADER_FLAG),
                              setattr(c, "length", UAPI_RENDER_SIZE))),
    ("prior", lambda c: (c.f.update(prior_vdm=1), setattr(c, "length", PRIOR_RENDER_SIZE))),
    ("timestamp", lambda c: c.f.update(vts1=8)),
    ("oq_set", lambda c: c.f.update(oq=0x18_0003_0018)),
]


def add_pairs(cases, tri, rng):
    rich = rich_cmd(tri, rng)
    zs = admission_cmd(tri, 1, 640, 480, "z32c", "s8c")
    for c in (zs,):
        c.regions += [r for r in rich.regions if r not in c.regions]
        c.va, c.fa = list(rich.va), list(rich.fa)
    for label, base, op in (("rich", rich, "translate"), ("zs", zs, "submit")):
        for i, (a, fa) in enumerate(FAULTS):
            for b, fb in FAULTS[i:]:
                c = base.copy()
                fa(c)
                if b != a:
                    fb(c)
                cases.command(f"pair.{label}.{a}.{b}", op, "pair", c)


def random_space_address(rng, align, used):
    """A fresh aligned address in the user range, away from the fixed map."""
    while True:
        a = (0x80_0000_0000 + rng.bits(36) * 0x40) & ~(align - 1)
        a += rng.below(0x40 // align) * align if align < 0x40 else 0
        if a not in used:
            used.add(a)
            return a


def random_translate(rng, tri):
    """A random command translate_render_command accepts."""
    used = set()
    f = {name: rng.bits(8 * width) for name, _, width in BASE_LAYOUT}
    regions = []
    f["flags"] = rng.pick([0, PET, RSRC_HI, DBIAS_INT, PET | RSRC_HI, PET | RSRC_HI | DBIAS_INT])
    f["width"] = rng.pick([1, 16384, rng.between(1, 16384), rng.between(1, 4096)])
    f["height"] = rng.pick([1, 16384, rng.between(1, 16384), rng.between(1, 4096)])
    f["layers"] = rng.pick([1, 1, 2, 2048, rng.between(1, 2048), rng.between(1, 8)])
    f["uw"], f["uh"] = rng.pick(UTILES)
    f["samples"] = rng.pick([1, 2, 4])
    cap = min(255, 32768 // (f["uw"] * f["uh"] * f["samples"]))
    f["ss"] = rng.pick([0, cap, rng.between(0, cap)])
    for k in ("vh_binary", "vh_config", "vh_data", "fh_binary", "fh_config", "fh_data"):
        f[k] = 0

    def mapped(address, size, perm):
        regions.append((address, size + rng.pick([0, 0, 1, rng.below(0x10000)]),
                        perm | (rng.below(4) if rng.chance(30) else 0)))

    f["vdm"] = random_space_address(rng, 4, used)
    mapped(f["vdm"], 4, R)
    f["scissor"] = random_space_address(rng, 8, used)
    mapped(f["scissor"], 8, R)
    f["dbias"] = 0 if rng.chance(30) else random_space_address(rng, 8, used)
    if f["dbias"]:
        mapped(f["dbias"], 8, R)
    f["oq"] = 0 if rng.chance(40) else random_space_address(rng, 8, used)
    if f["oq"]:
        mapped(f["oq"], 8, W)
    extra = f["layers"] - 1
    for p in ("d", "s"):
        if rng.chance(35):
            f[p + "_base"] = f[p + "_cbase"] = f[p + "_stride"] = f[p + "_cstride"] = 0
            continue
        f[p + "_base"] = random_space_address(rng, 1, used)
        if f["layers"] > 1 or rng.chance(50):
            f[p + "_stride"] = (rng.pick([0, 1, rng.bits(18), (1 << 18) - 1]) << 14) | 1
        else:
            f[p + "_stride"] = 0
        stride = f[p + "_stride"]
        layer = 0 if stride == 0 else ((stride >> 14) + 1) * 0x4000
        mapped(f[p + "_base"], layer * extra + 1, RW)
        if rng.chance(50):
            f[p + "_cbase"] = random_space_address(rng, 1, used)
            f[p + "_cstride"] = rng.pick([0, rng.bits(18), (1 << 18) - 1]) << 14
            mapped(f[p + "_cbase"], ((f[p + "_cstride"] >> 14) + 1) * 0x80 * extra + 1, RW)
        else:
            f[p + "_cbase"] = f[p + "_cstride"] = 0
    if rng.chance(40):
        f["samplers"], f["heap"] = 0, 0
    else:
        f["samplers"] = rng.pick([1, 1024, rng.between(1, 1024)])
        f["heap"] = random_space_address(rng, 8, used)
        mapped(f["heap"], f["samplers"] * 8, R)
    base = rng.pick([USC_BASE, rng.between(0x10, 0x3FE) << 32])
    win = (base, rng.pick([0, DRIVER_BASE if base >= DRIVER_BASE else 0, base]),
           rng.pick([USER_END, base + WINDOW, M64]))
    for prog in ("bg", "eot", "pbg", "peot"):
        f[prog] = rng.pick([rng.bits(32) or 1, rng.between(1, 7), 0xFFFFFFFF, 0x170200])
        mapped(base + (f[prog] & ~7), 4, R)
    lists = []
    for _ in range(2):
        if rng.chance(30):
            lists.append(None)
            continue
        entries = []
        for _ in range(rng.pick([0, 1, 16, rng.between(0, 16)])):
            size = rng.pick([1, 8, rng.bits(20) + 1])
            address = random_space_address(rng, 1, used)
            entries.append((address, size))
            mapped(address, size, W)
        lists.append(entries)
    profile = tri["profile"] if rng.chance(40) else random_profile(rng, tri["profile"])
    c = Cmd(f, RENDER_SIZE, regions, profile, tri["controls"], win, lists[0], lists[1])
    last = max((o + w for n, o, w in BASE_LAYOUT if f.get(n)), default=0)
    c.length = rng.pick([RENDER_SIZE, MESA_RENDER_SIZE, PRIOR_RENDER_SIZE, 352, 448, 1000,
                         max(last, rng.between(last, RENDER_SIZE))])
    return c


def random_submit(rng, tri):
    """A random command inside the drm.rs envelope."""
    samples = rng.pick([1, 2, 4])
    width = rng.pick([1, 16, 16384, rng.between(1, 16384), rng.between(1, 300)])
    height = rng.pick([1, 16, 16384, rng.between(1, 16384), rng.between(1, 300)])
    sw = width * (2 if samples == 4 else 1)
    sh = height * (2 if samples > 1 else 1)
    big = sw >= 16 and sh >= 16
    depth = rng.pick([None, "z32", "z16"] + (["z32c"] if big else []))
    stencil = rng.pick([None, "s8"] + (["s8c"] if big else []))
    clear = rng.pick([0, 0x3F800000, rng.bits(31) % 0x7F800001, 0x80000000 | rng.bits(23)])
    c = admission_cmd(tri, samples, width, height, depth, stencil,
                      flags=rng.pick([0, PET, RSRC_HI, PET | RSRC_HI, PET | RSRC_HI | DBIAS_INT]),
                      ss=rng.between(0, 32), clear=clear, transfers=rng.chance(70),
                      stride=rng.pick([0, 1, (rng.bits(18) << 14) | 1]))
    for k in ("ppp", "mx", "my", "sclear", "bg_spec", "eot_spec", "pbg_spec", "peot_spec",
              "bg_hi", "eot_hi", "pbg_hi", "peot_hi"):
        c.f[k] = rng.bits(8 * FIELD[k][1])
    if samples == 1:
        c.f["msctl"] = rng.bits(64)
    if rng.chance(50):
        c.f["dbias"] = 0
    if rng.chance(40):
        c.va = [(0x30_0000_0000 + 0x100 * i, 0x100) for i in range(rng.between(0, 16))]
        c.regions.append((0x30_0000_0000, 0x1000, W))
    if rng.chance(50):
        c.profile = random_profile(rng, tri["profile"])
    if rng.chance(50):
        c.controls = random_controls(rng, tri["controls"])
    c.length = rng.pick([RENDER_SIZE, MESA_RENDER_SIZE, 352, 448])
    return c


def add_random(cases, tri, rng):
    for i in range(700):
        cases.command(f"random.translate.{i}", "translate", "random", random_translate(rng, tri),
                      expect="OK")
    for i in range(500):
        c = random_submit(rng, tri)
        cases.command(f"random.submit.{i}", "submit", "random", c, expect="OK")
        if i % 5 == 0:
            cases.command(f"random.submit.{i}.translate", "translate", "random", c, expect="OK")


def add_fuzz(cases, tri, rng):
    t = triangle_cmd(tri)
    ops = ["parse", "translate", "submit", "depth", "admit"]
    for i in range(400):
        length = rng.pick([rng.below(8), rng.between(230, 280), rng.between(300, 460),
                           rng.below(600), 272, 320, 336, 352, 448, 528])
        raw = bytes(rng.bits(8) if rng.chance(60) else 0 for _ in range(length))
        c = t.copy()
        c.f, c.extra, c.length = {}, {k: v for k, v in enumerate(raw) if v}, length
        if rng.chance(40):
            c.regions = [(rng.bits(48) & ~0xFFF, rng.bits(40), rng.below(4))
                         for _ in range(rng.below(6))]
            c.win = (rng.bits(10) << 32, rng.pick([0, rng.bits(42)]), rng.pick([USER_END, M64]))
        cases.command(f"fuzz.bytes.{i}", rng.pick(ops), "fuzz", c)
    for i in range(700):
        if rng.chance(50):
            c = random_translate(rng, tri)
            op = "translate"
        else:
            c = random_submit(rng, tri)
            op = rng.pick(["submit", "submit", "translate", "depth"])
        raw = bytearray(c.payload())
        for _ in range(rng.between(1, 3)):
            if raw:
                at = rng.below(min(len(raw), RENDER_SIZE))
                raw[at] ^= 1 << rng.below(8)
        c.f, c.extra = {}, {k: v for k, v in enumerate(raw) if v}
        if rng.chance(20) and c.regions:
            del c.regions[rng.below(len(c.regions))]
        cases.command(f"fuzz.flip.{i}", op, "fuzz", c)


class Generated:
    def __init__(self, cases):
        self.cases = cases

    def text(self):
        return self.cases.text()

    @property
    def meta(self):
        return self.cases.meta


# ---- Stage 1 (0.19.19.0): tib_blocks per submit ----------------------------------------------

def encoders_cases():
    path = Path(__file__).resolve().parents[1] / "agx-wddm-g17-encoders" / "cases.py"
    spec = importlib.util.spec_from_file_location("g17_encoders_cases", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def hk_cube_cmd(tri, ss):
    """Honeykrisp's offscreen cube pass on G17G as Mesa d1556edd9b0 fills it
    (hk_queue.c asahi_fill_vdm_command; side note j813-g17-4b-translate-gap.md):
    256x256 BGRA8 (sample_size_B 8), one sample, no depth, the 320-byte
    drm_asahi_cmd_render. Addresses, USC offsets and resource specs are
    placeholders in Mesa's M5 layout (data heap 0x40_0000_0000, USC 2^40)."""
    f = {name: 0 for name in BASE_NAMES}
    f.update(flags=PET | RSRC_HI, vdm=0x40_0000_8000, scissor=0x40_0001_0000,
             dbias=0x40_0001_0040, msctl=0x88, ppp=0x202, width=256, height=256, layers=1,
             uw=32, uh=32, samples=1, ss=ss, mx=0x3BDDB3D9, my=0x3BDDB3D9,
             bg=0x18_0004, bg_spec=0x40, eot=0x18_0404, pbg=0x18_0804, pbg_spec=0x40,
             peot=0x18_0C04, dclear=0x3F80_0000, sclear=0x300, bg_hi=0xFFFF_8000,
             pbg_hi=0xFFFF_8000)
    regions = [(0x40_0000_8000 & ~0x3FFF, 0x4000, R), (0x40_0001_0000 & ~0x3FFF, 0x4000, R),
               (USC_BASE + 0x18_0000, 0x1000, R)]
    return Cmd(f, MESA_RENDER_SIZE, regions, tri["profile"], tri["controls"])


STAGE1_GENERATIONS = range(1, 6)
# sample_size_B -> tib_blocks at 1x 32x32: ceil(ss * 1024 / 2048).
STAGE1_SAMPLE_SIZES = {0: 0, 8: 4, 10: 5, 16: 8, 32: 16}


def add_stage1(cases, tri):
    """FAILURE-MODES-stage1-tib.md failure mode 12: payload to TA and fragment
    bytes, C against the unchanged Linux Rust. The job E2E's own payloads (the
    triangle, and the cube shape: the triangle with sample_size_B 8) for every
    generation it runs, whose Rust bytes are pinned in
    integration/agx-wddm-g17-job/stage1-linux-descriptors.json; and
    Honeykrisp's cube payload at sample_size_B 8, 16 and 32 (tib 4, 8, 16),
    the last two of which the job refuses, though the encoding must still match."""
    enc = encoders_cases()
    triangle = triangle_cmd(tri)
    for ss in sorted(STAGE1_SAMPLE_SIZES):
        c = triangle.copy()
        c.f["ss"] = ss
        cases.command(f"stage1.triangle.ss{ss}.submit", "submit", "stage1", c, expect="OK")
    cube = triangle.copy()
    cube.f["ss"] = 8
    for shape, cmd in (("triangle", triangle), ("cube", cube)):
        for generation in STAGE1_GENERATIONS:
            cases.job(f"stage1.job.{shape}.g{generation}", "stage1", cmd, enc, generation, expect="OK")
    for ss in (8, 16, 32):
        c = hk_cube_cmd(tri, ss)
        for op in ("parse", "translate", "submit"):
            cases.command(f"stage1.hkcube.ss{ss}.{op}", op, "stage1", c, expect="OK")
        cases.job(f"stage1.hkcube.ss{ss}.job", "stage1", c, enc, 1, expect="OK")


def generate(triangle):
    """triangle: {"command": bytes, "profile": bytes, "controls": bytes} from the job shim."""
    tri = {"command": triangle["command"], "profile": decode(triangle["profile"], PARAMS),
           "controls": decode(triangle["controls"], CONTROLS)}
    rng = Rng(SEED)
    cases = CaseFile()
    add_triangle(cases, tri)
    add_admission(cases, tri)
    add_mesa(cases, tri)
    add_prior(cases, tri)
    add_barriers(cases, rng)
    add_parse(cases, tri, rng)
    add_attachments(cases, rng)
    add_window(cases, rng)
    add_boundaries(cases, tri, rng)
    add_sweeps(cases, tri, rng)
    add_pairs(cases, tri, rng)
    add_random(cases, tri, rng)
    add_fuzz(cases, tri, rng)
    add_stage1(cases, tri)
    return Generated(cases)
