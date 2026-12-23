# SPDX-License-Identifier: MIT
"""Deterministic case file shared by the Rust reference and the C replay.

Every case is one line: `<id> <op> key=value ...`; values are hex, `-` is
None/empty, lists are `a:b,c:d`. Both engines must consume every key. The
first-job profile below is test input transcribed from public Linux
e50ba38b (graphics_job.rs, graphics_queues.rs, command.rs, drm.rs); it is
not part of the ported encoders.
"""

M8, M16, M32, M64 = 0xFF, 0xFFFF, 0xFFFFFFFF, (1 << 64) - 1
BITS = {"u8": 8, "u16": 16, "u32": 32, "u64": 64}
FW = 0xFFFFFC0000000000
USER = 0x1000000000
GEOMETRY_MASK = (0xFFFFF << 42) | (0xF << 38) | (1 << 32)
TA_SIZE, FRAGMENT_SIZE = 0x9C0, 0x2240
SEED = 0x4731_3745_4E43_0001

# G17pRenderParameters in declaration order (render_desc.rs:101-234).
PARAMS = [
    ("width", "u32"), ("height", "u32"), ("context_base", "u64"), ("context_generation", "u8"),
    ("tilemap", "u64"), ("layermeta", "u64"), ("heapmeta", "u64"), ("tpc", "u64"),
    ("tpc_size", "u64"), ("deflake_1", "u64"), ("deflake_2", "u64"), ("deflake_3", "u64"),
    ("encoder", "u64"), ("ta_status", "u64"), ("fragment_status", "u64"),
    ("store_pipeline_bind", "u64"), ("store_pipeline", "u64"), ("load_pipeline_bind", "u64"),
    ("load_pipeline", "u64"), ("partial_store_pipeline_bind", "u64"),
    ("partial_store_pipeline", "u64"), ("partial_load_pipeline_bind", "u64"),
    ("partial_load_pipeline", "u64"), ("scissor_array", "u64"), ("depth_bias_array", "u64"),
    ("aux_fb", "u64"), ("occlusion_query_base", "u64"), ("depth_buffer", "u64"),
    ("stencil_buffer", "u64"), ("depth_aux_buffer", "u64"), ("stencil_aux_buffer", "u64"),
    ("depth_stride", "u64"), ("stencil_stride", "u64"), ("depth_aux_stride", "u64"),
    ("stencil_aux_stride", "u64"), ("depth_clear_value_bits", "u32"),
    ("stencil_clear_value", "u32"), ("depth_flags", "u64"), ("partial_depth_flags", "u64"),
    ("depth_dimensions", "u64"), ("merge_upper_x_bits", "u32"), ("merge_upper_y_bits", "u32"),
    ("layers", "u16"), ("utile_width", "u8"), ("utile_height", "u8"), ("utile_config", "u64"),
    ("multisample_control", "u64"), ("ppp_control", "u64"), ("tib_blocks", "u64"),
    ("tile_config", "u64"), ("aux_fb_flags", "u64"), ("aux_fb_page_count", "u64"),
    ("cycle", "u64"), ("record_index", "u64"), ("lifecycle", "u64"),
    ("fragment_lifecycle", "u64"), ("sampler_array", "u64"), ("sampler_count", "u32"),
    ("process_empty_tiles", "bool"), ("ta_timestamp_start", "u64"),
    ("ta_timestamp_end", "u64"), ("fragment_timestamp_start", "u64"),
    ("fragment_timestamp_end", "u64"), ("absolute_pointers", "bool"),
    ("bg_resource_prefix", "u64"), ("native_pm_bytes", "bool"),
    ("ta_hardware_buffer_id", "u32"), ("usc_flist_hardware_buffer_id", "u32"),
    ("native_ta_registers", "u32"), ("gpc_perf_state_map", "u32"),
    ("gpc_perf_state_map_low", "u32"), ("gpc_perf_state_control", "u32"),
    ("parameter_buffer", "u64"),
]
assert len(PARAMS) == 73
STAGE = [("resource_flags", "u64"), ("resource_control", "u64"), ("ptc_max", "u32"),
         ("work_key", "u64")]
CONTROLS = [("ta." + n, t) for n, t in STAGE] + [("fragment." + n, t) for n, t in STAGE] + [
    (n, "u64") for n in ("ta_tile_control", "ta_dispatch_control", "fragment_raster_control",
                         "fragment_tile_flags", "store_pipeline_2_bind", "store_pipeline_2",
                         "partial_store_pipeline_2_bind", "partial_store_pipeline_2",
                         "partial_tile_flags")]
OBJECTS = ["record_a", "shared", "record_b", "zero"]
METADATA = [("context_id", "u32"), ("submission_ordinal", "u64"),
            ("command_buffer_state_word", "u32"), ("ta_hardware_buffer_id", "u32"),
            ("submit_sequence", "u64")]
UTILES = [(32, 32), (32, 16), (16, 16)]

# Largest ordinal with ordinal + ordinal / 2 <= u64::MAX (render.rs work_key).
MAX_ORDINAL = 0
_lo, _hi = 0, M64
while _lo < _hi:
    _mid = (_lo + _hi + 1) // 2
    if _mid + _mid // 2 <= M64:
        _lo = _mid
    else:
        _hi = _mid - 1
MAX_ORDINAL = _lo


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


def free(rng, kind):
    """Full-range value of a Rust type, biased toward edges."""
    if kind == "bool":
        return rng.below(2)
    bits = BITS[kind]
    top = (1 << bits) - 1
    roll = rng.below(10)
    if roll < 6:
        return rng.bits(bits)
    if roll < 8:
        return rng.below(0x100) & top
    return rng.pick([0, 1, top, top - 1, 1 << (bits - 1), (1 << (bits - 1)) - 1])


def hexs(value):
    return format(value, "x")


def reglist(registers):
    return "-" if not registers else ",".join(f"{n:x}:{v:x}" for n, v in registers)


class CaseFile:
    def __init__(self):
        self.lines = []
        self.meta = {}

    def add(self, cid, op, cls, fields):
        assert cid not in self.meta and " " not in cid, cid
        parts = [cid, op]
        for key, value in fields.items():
            if value is None:
                value = "-"
            elif isinstance(value, int):
                assert 0 <= value <= M64, (cid, key, value)
                value = hexs(value)
            assert " " not in value and "=" not in value, (cid, key)
            parts.append(f"{key}={value}")
        self.lines.append(" ".join(parts))
        self.meta[cid] = {"op": op, "class": cls}

    def text(self):
        return "\n".join(self.lines) + "\n"


def put_params(fields, p):
    for name, _ in PARAMS:
        fields["p." + name] = p[name]


def put_controls(fields, c):
    for name, _ in CONTROLS:
        fields["c." + name] = c[name]


def put_objects(fields, o):
    for name in OBJECTS:
        fields["o." + name] = o[name]


def put_metadata(fields, m, prefix="m"):
    for name, _ in METADATA:
        fields[f"{prefix}.{name}"] = m[name]


def put_usc(fields, state, prefix):
    for name in ("control", "required_bytes", "allocated_bytes", "statistics"):
        fields[f"u.{prefix}.{name}"] = state[name]


# ---------------- render parameter generation ----------------

def dimension(rng, level):
    roll = rng.below(10)
    if roll < 5:
        return rng.between(1, 16384)
    if roll < 7:
        return rng.pick([1, 2, 31, 32, 33, 63, 64, 255, 256, 257, 1000, 16383, 16384, 16385,
                         32767, 32768])
    if level == "g17p" and roll == 9:
        return rng.between(1, M32)
    return rng.between(1, 32768)


def valid_params(rng, level):
    p = {name: free(rng, kind) for name, kind in PARAMS}
    p["width"], p["height"] = dimension(rng, level), dimension(rng, level)
    p["layers"] = 1 if rng.chance(50) else rng.pick([2, 2047, 2048, rng.between(1, 2048)])
    p["utile_width"], p["utile_height"] = rng.pick(UTILES)
    base = rng.pick([0, USER, rng.bits(48), rng.below(M64 - (1 << 41))])
    p["context_base"] = base
    for name in ("tilemap", "layermeta", "heapmeta", "tpc"):
        p[name] = base + rng.pick([0, rng.below(0x1000), rng.bits(40)])
    for name in ("deflake_1", "deflake_2", "deflake_3"):
        p[name] = USER + rng.pick([0, M32, rng.bits(32), rng.below(0x100000)])
    if p["absolute_pointers"]:
        p["encoder"] = free(rng, "u64")
    else:
        p["encoder"] = USER + rng.pick([0, (1 << 39) - 1, rng.bits(39), rng.below(0x100000)])
    if p["sampler_count"] == M32:  # u32::MAX + 1 panics in Rust: a wrap case only
        p["sampler_count"] = M32 - 1
    return p


def valid_controls(rng):
    c = {name: free(rng, kind) for name, kind in CONTROLS}
    c["ta_dispatch_control"] &= ~1
    c["fragment_tile_flags"] &= ~GEOMETRY_MASK
    return c


def valid_metadata(rng, p):
    return {
        "context_id": rng.between(1, 255),
        "submission_ordinal": rng.pick([0, 1, MAX_ORDINAL, rng.below(MAX_ORDINAL + 1),
                                        rng.below(0x10000)]),
        "command_buffer_state_word": free(rng, "u32"),
        "ta_hardware_buffer_id": p["ta_hardware_buffer_id"],
        "submit_sequence": free(rng, "u64"),
    }


def free_metadata(rng):
    return {name: free(rng, kind) for name, kind in METADATA}


def free_objects(rng):
    return {name: free(rng, "u64") for name in OBJECTS}


def mutate_params(rng, p, name, level):
    """Apply one named fault to render parameters (in place)."""
    if name == "zero_width":
        p["width"] = 0
    elif name == "zero_height":
        p["height"] = 0
    elif name == "layers":
        p["layers"] = rng.pick([0, 2049, M16, rng.between(2049, M16)])
    elif name == "utile":
        while True:
            pair = rng.pick([(16, 32), (8, 8), (64, 64), (0, 0), (32, 8), (16, 8),
                             (rng.bits(8), rng.bits(8))])
            if pair not in UTILES:
                break
        p["utile_width"], p["utile_height"] = pair
    elif name == "before_context":
        if p["context_base"] == 0:
            p["context_base"] = 1 + rng.bits(40)
        fields = ["tilemap", "heapmeta", "tpc"] + (["layermeta"] if level == "g17p" else [])
        p[rng.pick(fields)] = p["context_base"] - 1 - rng.below(min(p["context_base"], 1 << 20))
    elif name == "deflake_low":
        p[rng.pick(["deflake_1", "deflake_2", "deflake_3"])] = rng.pick(
            [0, USER - 1, rng.below(USER)])
    elif name == "deflake_high":
        p[rng.pick(["deflake_1", "deflake_2", "deflake_3"])] = rng.pick(
            [USER + (1 << 32), USER + (1 << 32) + rng.bits(40), M64])
    elif name == "vdm_low":
        p["absolute_pointers"] = 0
        p["encoder"] = rng.pick([0, USER - 1, rng.below(USER)])
    elif name == "vdm_high":
        p["absolute_pointers"] = 0
        p["encoder"] = rng.pick([USER + (1 << 39), USER + (1 << 39) + rng.bits(38), M64])
    elif name == "tile_count":
        p[rng.pick(["width", "height"])] = rng.pick([32769, 32800, M32, rng.between(32769, M32)])
    else:
        raise ValueError(name)


PARAM_FAULTS_G17P = ["zero_width", "zero_height", "layers", "utile", "before_context",
                     "deflake_low", "deflake_high", "vdm_low", "vdm_high"]
PARAM_FAULTS_M5 = PARAM_FAULTS_G17P + ["tile_count"]


VALID_PER_OP = 220   # in-range inputs; every refusing op must accept all of them
FAULT_PER_OP = 120   # one to three injected faults, to exercise refusal order


def plan(rng, op, names, pairs=True):
    """(case id, class, fault names): valid cases, random fault cases, then every
    unordered pair of named faults (class "order") so that the first-failing
    check is compared for each combination."""
    for i in range(VALID_PER_OP + FAULT_PER_OP):
        if i < VALID_PER_OP:
            yield f"rand.{op}.{i:04}", "random", []
        else:
            n = 1 if rng.chance(70) else rng.between(2, 3)
            yield (f"fault.{op}.{i - VALID_PER_OP:04}", "fault",
                   [rng.pick(names) for _ in range(n)])
    if pairs:
        for a in range(len(names)):
            for b in range(a + 1, len(names)):
                yield f"order.{op}.{names[a]}+{names[b]}", "order", [names[a], names[b]]


def random_registers(rng, count):
    return [(free(rng, "u32"), free(rng, "u64")) for _ in range(count)]


# ---------------- the first job (case 1) and later generations (case 2) ----------------

def source_rsrc8():
    """render_desc.rs:238-314, transcribed; run.py checks it against Rust."""
    p = {name: 0 for name, _ in PARAMS}
    p.update(
        width=64, height=64, context_base=0x0000_0010_0000_0000, context_generation=1,
        tilemap=0x0000_0010_001B_0000, layermeta=0x0000_0010_001B_5000,
        heapmeta=0x0000_0010_001B_5000, tpc=0x0000_0010_0024_0000, tpc_size=0x800,
        deflake_1=0x0000_0010_0006_82A0, deflake_2=0x0000_0010_0006_8020,
        deflake_3=0x0000_0010_0006_8000, encoder=0x0000_0010_0001_8000,
        ta_status=0x0000_0010_0007_8000, fragment_status=0x0000_0010_001A_8000,
        store_pipeline_bind=0x8, store_pipeline=0x0000_0100_0199_0640,
        load_pipeline_bind=0x0007_8000_0000_0040, load_pipeline=0x0000_0100_0199_0240,
        scissor_array=0x0000_0100_019A_0000, depth_bias_array=0x0000_0100_01AF_8000,
        aux_fb=0x0000_0100_01AA_8000, depth_clear_value_bits=0x3F80_0000,
        merge_upper_x_bits=0x3CDD_B3D9, merge_upper_y_bits=0x3CDD_B3D9, layers=1,
        utile_width=32, utile_height=32, utile_config=0xA000, multisample_control=0x88,
        ppp_control=0x202, tib_blocks=8, tile_config=0x10280, aux_fb_flags=0xC001,
        aux_fb_page_count=0x10_0000, cycle=0x17_8020, record_index=0x8_0005,
        process_empty_tiles=1, ta_timestamp_start=0xFFFF_FC20_0002_4C68,
        fragment_timestamp_start=0xFFFF_FC20_0002_4C68,
        fragment_timestamp_end=0xFFFF_FC20_0002_4C70)
    return p


def serialize_params(p):
    out = bytearray()
    for name, kind in PARAMS:
        width = 1 if kind == "bool" else BITS[kind] // 8
        out += p[name].to_bytes(width, "little")
    return bytes(out)


# graphics_job.rs:13-38 and graphics_queues.rs:11-21.
JOB_HIGH = 0xFFFF_FC20_C100_0000
JOB_LOW = 0x70_0030_0000
SIGNALS_HIGH = JOB_HIGH + 0x80000
QUEUE_HIGH = 0xFFFF_FC20_C000_0000
ENTRY_HIGH = 0xFFFF_FC20_0039_0000
ENTRY_LOW = 0x70_005F_0000
JOB_LIST = QUEUE_HIGH + 0x20000
CONTROL = QUEUE_HIGH + 0x18000
POINTERS = [0x4000, 0xC000]
ITEMS = [0x8000, 0x10000]
QUEUE_IDS = [10, 11]
CONTEXT_ID = 5          # first execution-context claim (mmu/m5_context.rs; spec 1.2)
USC_REQUIRED = [0x7D4000, 0x934000]   # drm.rs:361-362
USC_CAPACITY = 19 * 0x20_0000         # graphics_usc.rs:12-18
# One valid placement from the 2026-09-12 J813 log (spec 2.2); allocator choices.
PLACEMENT = dict(target=0x10_005F_0000, tpc=0x10_0060_0000, deflake=0x10_0061_0000,
                 ta_status=0x10_0062_0000, fragment_status=0x10_0063_0000,
                 auxiliary=0x10_0064_0000, metrics=0x10_005C_0000, scene=0x10_005D_0000)


def triangle_profile():
    """Final parameters of the 256x256 native triangle (spec 2.1, 5.1)."""
    usc = 0x100_0000_0000
    p = source_rsrc8()
    # graphics_job.rs:437-494 triangle_parameters()
    p.update(
        aux_fb=0x10000288000, aux_fb_flags=0x10C001, aux_fb_page_count=0x100000,
        context_base=USER, cycle=0x220040, deflake_1=0x1000068340, deflake_2=0x1000068040,
        deflake_3=0x1000068000, depth_aux_buffer=0, depth_aux_stride=0, depth_buffer=0,
        depth_clear_value_bits=0x3F800000, depth_dimensions=0, depth_flags=0, depth_stride=0,
        encoder=0x1000018000, fragment_lifecycle=0x4089F4C0508E74C,
        fragment_status=0x1000258000, heapmeta=0x1000261000, width=256, height=256, layers=1,
        lifecycle=0x4089F4C0508E74D, load_pipeline=0x10000170200,
        load_pipeline_bind=0xFFFF800000000040, merge_upper_x_bits=0x3BDDB3D9,
        merge_upper_y_bits=0x3BDDB3D9, multisample_control=0x88, occlusion_query_base=0,
        ppp_control=0x202, record_index=0x80041, stencil_aux_buffer=0, stencil_aux_stride=0,
        stencil_buffer=0, stencil_clear_value=0, stencil_stride=0, store_pipeline=0x10000170400,
        store_pipeline_bind=0, ta_hardware_buffer_id=0, ta_status=0x1000078000, tib_blocks=0,
        tile_config=0x10280, tilemap=0x1000260000, tpc=0x1000288000,
        usc_flist_hardware_buffer_id=1, utile_config=0xA000, utile_height=32, utile_width=32,
        absolute_pointers=0, partial_store_pipeline_bind=0,
        partial_store_pipeline=0x10000170400, partial_load_pipeline_bind=0xFFFF800000000040,
        partial_load_pipeline=0x10000170000, depth_bias_array=0x100002D8000,
        scissor_array=0x10000180000, ta_timestamp_start=JOB_HIGH + 0x38000,
        ta_timestamp_end=JOB_HIGH + 0x38008, fragment_timestamp_start=JOB_HIGH + 0x38000,
        fragment_timestamp_end=JOB_HIGH + 0x38008)
    controls = {
        "ta.resource_flags": 0x4054B, "ta.resource_control": 0x200000001, "ta.ptc_max": 0xC6,
        "ta.work_key": 0x300, "fragment.resource_flags": 0x104054B,
        "fragment.resource_control": 0x200000001, "fragment.ptc_max": 0xCE,
        "fragment.work_key": 0x300, "ta_tile_control": 0x10C08860,
        "ta_dispatch_control": 0x700, "fragment_raster_control": 0x200000FF0200,
        "fragment_tile_flags": 0x200003717F, "store_pipeline_2_bind": 0,
        "store_pipeline_2": 0x10000170400, "partial_store_pipeline_2_bind": 0,
        "partial_store_pipeline_2": 0x10000170400, "partial_tile_flags": 0x200000}
    # command.rs:853-1080 translate_render_command with m5-drm-render.c:280-311
    # (PROCESS_EMPTY_TILES | RSRC_SPEC_HI, 256x256x1, utile 32x32, 1 sample, size 0).
    p.update(
        width=256, height=256, encoder=0x10_0001_8000, layers=1, utile_width=32,
        utile_height=32, utile_config=(32 // 16) << 12 | (32 // 16) << 14 | 0,
        multisample_control=0x88, ppp_control=0x202, tib_blocks=0,
        tile_config=0x280 | 0x10000, depth_dimensions=0, depth_buffer=0, depth_aux_buffer=0,
        depth_stride=0, depth_aux_stride=0, stencil_buffer=0, stencil_aux_buffer=0,
        stencil_stride=0, stencil_aux_stride=0, depth_flags=0, partial_depth_flags=0,
        occlusion_query_base=0, scissor_array=usc + 0x180000, depth_bias_array=usc + 0x2D8000,
        sampler_array=0, sampler_count=0, process_empty_tiles=1,
        merge_upper_x_bits=0x3BDDB3D9, merge_upper_y_bits=0x3BDDB3D9,
        depth_clear_value_bits=0x3F800000, stencil_clear_value=0,
        load_pipeline_bind=0 | ((0x40 | 0xFFFF8000 << 32) & M64), load_pipeline=usc + 0x170200,
        store_pipeline_bind=0, store_pipeline=usc + 0x170400,
        partial_load_pipeline_bind=(0x40 | 0xFFFF8000 << 32) & M64,
        partial_load_pipeline=usc + 0x170000, partial_store_pipeline_bind=0,
        partial_store_pipeline=usc + 0x170400)
    # drm.rs:331-359: strides 0, one sample, 32-bit depth plane, store-2 pairs.
    p.update(depth_stride=0, depth_aux_stride=0, stencil_stride=0, stencil_aux_stride=0,
             aux_fb_flags=0x10C000)
    controls.update({"store_pipeline_2": p["store_pipeline"],
                     "store_pipeline_2_bind": p["store_pipeline_bind"],
                     "partial_store_pipeline_2": p["partial_store_pipeline"],
                     "partial_store_pipeline_2_bind": p["partial_store_pipeline_bind"]})
    # graphics_job.rs:102-114 from_memory and target_memory.rs:46-57 apply().
    t = PLACEMENT
    p.update(context_base=USER, tilemap=t["target"], heapmeta=t["target"] + 0x1000,
             tpc=t["tpc"], deflake_3=t["deflake"], deflake_2=t["deflake"] + 0x40,
             deflake_1=t["deflake"] + 0x340, ta_status=t["ta_status"],
             fragment_status=t["fragment_status"], aux_fb=t["auxiliary"],
             cycle=t["scene"] - USER + 0x40, record_index=(t["metrics"] + 0x40 - USER) | 1,
             ta_hardware_buffer_id=0, usc_flist_hardware_buffer_id=1,
             ta_timestamp_start=JOB_HIGH + 0x38000, ta_timestamp_end=JOB_HIGH + 0x38008,
             fragment_timestamp_start=JOB_HIGH + 0x38000,
             fragment_timestamp_end=JOB_HIGH + 0x38008)
    return p, controls


def job_overrides(generation):
    """graphics_job.rs:225-246 (always) and rebuild_retired_frame 333-361 (g >= 2),
    as (offset in graph[0..0x8000], width, value)."""
    f = 0x4000
    ov = [(0x79C, 4, QUEUE_IDS[1]), (0x7A0, 8, 0x100), (0x7A8, 8, 1), (0x7B0, 1, 1),
          (0x7B1, 1, 1), (0x8A6, 8, SIGNALS_HIGH + 0x4000 + QUEUE_IDS[0] * 4),
          (0x8AE, 8, SIGNALS_HIGH + 0x8000 + QUEUE_IDS[0] * 4), (0x8B6, 4, 0x100),
          (0x8BA, 4, QUEUE_IDS[0]), (0x8C6, 8, (1 << 40) | 1),
          (f + 0x2140, 8, SIGNALS_HIGH + 0x4000 + QUEUE_IDS[1] * 4),
          (f + 0x2148, 8, SIGNALS_HIGH + 0x8000 + QUEUE_IDS[1] * 4), (f + 0x2150, 4, 0x100),
          (f + 0x2154, 4, QUEUE_IDS[1]), (f + 0x215C, 4, 0), (f + 0x2160, 8, (1 << 40) | 1),
          (0x789, 1, 8), (0x85F, 1, 7), (0x892, 4, 0), (0x932, 1, 0), (f + 0x1FB0, 4, 8),
          (f + 0x21CC, 1, 0), (f + 0x222D, 1, 0)]
    if generation >= 2:
        stamp = (generation * 0x100) & M32
        ov += [(0x7A0, 8, stamp), (0x7A8, 8, generation), (0x8B6, 4, stamp),
               (0x8C6, 8, (1 << 40) | generation), (f + 0x2150, 4, stamp),
               (f + 0x2160, 8, (1 << 40) | generation)]
    return ",".join(f"{o:x}:{w:x}:{v:x}" for o, w, v in ov)


def job_fields(generation):
    p, c = triangle_profile()
    fields = {}
    put_params(fields, p)
    put_controls(fields, c)
    put_objects(fields, {"record_a": JOB_HIGH + 0x8000, "shared": JOB_HIGH + 0xC000,
                         "record_b": JOB_HIGH + 0x30080, "zero": JOB_HIGH + 0x30000 + 80 * 0x80})
    meta = {"context_id": CONTEXT_ID, "submission_ordinal": 0, "command_buffer_state_word": 0,
            "ta_hardware_buffer_id": 0, "submit_sequence": 1}
    put_metadata(fields, meta, "mt")
    put_metadata(fields, dict(meta, submit_sequence=0), "mf")
    fields["ta_low"] = JOB_LOW
    fields["fragment_low"] = JOB_LOW + 0x4000
    ta_usc = {"control": JOB_HIGH + 0x1C000, "required_bytes": USC_REQUIRED[0],
              "allocated_bytes": USC_CAPACITY, "statistics": JOB_HIGH + 0x24000}
    put_usc(fields, ta_usc, "ta")
    put_usc(fields, dict(ta_usc, required_bytes=USC_REQUIRED[1],
                         statistics=ta_usc["statistics"] + 0x40), "fragment")
    fields["ov"] = job_overrides(generation)
    return fields


def channel_fields(cfg):
    fields = {}
    for key in ("ring_low", "ring_high", "queue_id", "priority", "install_queue", "gpu_context",
                "channel_control", "update_scheduler", "scheduler_index",
                "channel_stamp_index", "update_context", "owner_context", "extended_command"):
        fields["ch." + key] = cfg[key]
    event = cfg["event"]
    fields["ch.event"] = "-" if event is None else ":".join(hexs(v) for v in event)
    return fields


def queue_configs(stage):
    """graphics_queues.rs:61-80: install and runtime tag-15 records."""
    qid = QUEUE_IDS[stage]
    base = dict(ring_low=ENTRY_LOW + stage * 0x20000, ring_high=ENTRY_HIGH + stage * 0x20000,
                queue_id=qid, priority=2, gpu_context=CONTEXT_ID, channel_control=CONTROL,
                scheduler_index=0, channel_stamp_index=stage, extended_command=0)
    install = channel_fields(dict(base, install_queue=1, event=None, update_scheduler=1,
                                  update_context=0, owner_context=0))
    install.update(data_master=stage, channel_data_master=2, gpu_state_update=None, pb=None)
    runtime = channel_fields(dict(base, install_queue=0, event=(JOB_HIGH + 0x1C000, 1, 1),
                                  update_scheduler=0, update_context=1, owner_context=1))
    runtime.update(data_master=stage, channel_data_master=2, gpu_state_update=0,
                   pb=":".join(hexs(v) for v in (JOB_HIGH + 0xC000, 1, 0, 0))
                   if stage == 0 else None)
    return install, runtime


def sksm_fields(queue, ops):
    fields = {"q.id": queue["id"], "q.priority": queue["priority"],
              "q.current_stamp": queue["current_stamp"], "q.submitted": queue["submitted"],
              "q.previous_stamp": queue["previous_stamp"]}
    fields["barriers"] = "-" if not ops["barriers"] else ",".join(
        ":".join(hexs(v) for v in b) for b in ops["barriers"])
    fields["first_predecessor"] = ops["first_predecessor"]
    fields["implicit_dependency_type"] = ops["implicit_dependency_type"]
    fields["mcache"] = "-" if ops["mcache"] is None else ":".join(hexs(v) for v in ops["mcache"])
    for key in ("flag_bit1", "flag_bit61", "flag_bit63", "qos_byte_32", "qos_class_40",
                "qos_word_48", "rce_kind", "auxiliary"):
        fields[key] = ops[key]
    fields["payload"] = ":".join(hexs(v) for v in ops["payload"])
    fields["event_mask"] = ":".join(hexs(v) for v in ops["event_mask"])
    fields["rce"] = ",".join(f"{a:x}:{t:x}" for a, t in ops["rce"])
    return fields


def queue_entry(stage, generation):
    """graphics_queues.rs:128-156 prepare_entry."""
    qid = QUEUE_IDS[stage]
    low = JOB_LOW + stage * 0x4000
    queue = {"id": qid, "priority": 2, "current_stamp": generation, "submitted": 0,
             "previous_stamp": None if generation == 1 else generation - 1}
    rce = [(0, 0)] * 4
    if stage == 0:
        rce[0] = (low + 0x60, 79)
    else:
        rce = [(low + 0xA0, 87), (low + 0x7C0, 18), (low + 0xEE0, 25), (low + 0x1600, 12)]
    ops = {"barriers": [] if stage == 0 else [(QUEUE_IDS[0], generation, 1)],
           "first_predecessor": 0, "implicit_dependency_type": 1, "mcache": None,
           "flag_bit1": 0, "flag_bit61": 0, "flag_bit63": 0,
           "payload": [JOB_HIGH + stage * 0x4000, QUEUE_HIGH + qid * 0xC0],
           "qos_byte_32": 3, "qos_class_40": 12 if stage == 0 else 24, "qos_word_48": 0xFFFF,
           "event_mask": [0, 0, 0, 0], "rce_kind": 0, "rce": rce,
           "auxiliary": 0x3F_FFFF_FFFF_FFFF}
    return sksm_fields(queue, ops)


def reset_fields(stage):
    """graphics_queues.rs:85-93."""
    return {"uncached_state": QUEUE_HIGH + POINTERS[stage],
            "command_pointer_ring": QUEUE_HIGH + ITEMS[stage], "gpu_va_10": JOB_LIST,
            "word_48": 0, "gpu_va_9c": CONTROL}


PROFILE_GENERATIONS = [1, 2, 3, 4, 5, 255, 256, 257, 425, 426, 427, 0xFFFFFF]


def add_profile(cases):
    cases.add("profile.source_rsrc8", "source_rsrc8", "profile", {})
    cases.add("profile.constants", "constants", "profile", {})
    for generation in PROFILE_GENERATIONS:
        g = f"g{generation}"
        cases.add(f"profile.{g}.job", "job", "profile", job_fields(generation))
        for stage, name in ((0, "ta"), (1, "fragment")):
            cases.add(f"profile.{g}.{name}.sksm", "sksm_entry", "profile",
                      queue_entry(stage, generation))
            cases.add(f"profile.{g}.{name}.kick", "add_kicks_for", "profile",
                      {"dm": stage, "queue_id": QUEUE_IDS[stage], "priority": 2,
                       "first_stamp": generation, "count": 1})
    for stage, name in ((0, "ta"), (1, "fragment")):
        install, runtime = queue_configs(stage)
        cases.add(f"profile.{name}.install_config", "channel_config_for", "profile", install)
        cases.add(f"profile.{name}.runtime_config", "channel_config_for", "profile", runtime)
        cases.add(f"profile.{name}.state_reset", "state_reset", "profile", reset_fields(stage))
    for generation in sorted(set([0] + PROFILE_GENERATIONS + [g - 1 for g in PROFILE_GENERATIONS]
                                 + [852, 853, 854])):
        cases.add(f"profile.pointer_head.{generation:x}", "pointer_head", "profile",
                  {"generation": generation})
    # The predicate the poll loop uses for generation 1 (spec 2.5 F).
    good = {"g.submitted": 2, "g.completed": 2, "g.linked": 0, "g.list": f"0:{JOB_LIST:x}",
            "g.stamps": "100:100", "g.signalled": "c00:0", "list_address": JOB_LIST,
            "stamp": 0x100}
    cases.add("profile.g1.pair_complete", "pair_complete", "profile", good)


# ---------------- random and edge cases (case 3) ----------------

def raw_len(rng, size, small):
    if small:
        return rng.pick([0, 1, size - 1, rng.below(size)])
    return rng.pick([size, size, size + 1, size + rng.below(0x80)])


def add_render(cases, rng):
    for kind in ("g17p_ta_regs", "g17p_frag_regs"):
        for cid, cls, faults in plan(rng, kind, PARAM_FAULTS_G17P):
            p = valid_params(rng, "g17p")
            for fault in faults:
                mutate_params(rng, p, fault, "g17p")
            f = {}
            put_params(f, p)
            cases.add(cid, kind, cls, f)
    for kind in ("g17p_partial_store", "g17p_partial_resume", "g17p_partial_load"):
        for i in range(VALID_PER_OP):
            f = {}
            put_params(f, {name: free(rng, t) for name, t in PARAMS})
            cases.add(f"rand.{kind}.{i:04}", kind, "random", f)
    for kind in ("m5_ta_regs", "m5_frag_regs", "m5_partial_store", "m5_partial_resume",
                 "m5_partial_load"):
        names = PARAM_FAULTS_M5 + ["dispatch_bit", "tile_flags"]
        for cid, cls, faults in plan(rng, kind, names, not kind.startswith("m5_partial")):
            p = valid_params(rng, "m5")
            c = valid_controls(rng)
            for fault in faults:
                if fault == "dispatch_bit":
                    c["ta_dispatch_control"] |= 1
                elif fault == "tile_flags":
                    c["fragment_tile_flags"] |= 1 << rng.pick(
                        [32, 38, 41, 42, 50, 61, rng.between(42, 61)])
                else:
                    mutate_params(rng, p, fault, "m5")
            f = {}
            put_params(f, p)
            put_controls(f, c)
            cases.add(cid, kind, cls, f)

    names = ["deflake_low", "deflake_high", "regs_empty", "regs_many", "raw"]
    for cid, cls, faults in plan(rng, "g17p_ta_desc", names):
        p = valid_params(rng, "g17p")
        regs = random_registers(rng, rng.pick([1, 73, 128, rng.between(1, 128)]))
        small = False
        for fault in faults:
            if fault == "regs_empty":
                regs = []
            elif fault == "regs_many":
                regs = random_registers(rng, rng.between(129, 140))
            elif fault == "raw":
                small = True
            else:
                mutate_params(rng, p, fault, "g17p")
        f = {}
        put_params(f, p)
        put_objects(f, free_objects(rng))
        put_metadata(f, free_metadata(rng))
        f["regs"] = reglist(regs)
        f["raw_len"] = raw_len(rng, TA_SIZE, small)
        cases.add(cid, "g17p_ta_desc", cls, f)

    names = ["zero_width", "zero_height", "layers", "utile", "main_empty", "main_many",
             "partial_many", "raw"]
    for cid, cls, faults in plan(rng, "g17p_frag_desc", names):
        p = valid_params(rng, "g17p")
        lengths = {"main": rng.pick([3, 89, 90, 128, rng.between(3, 128)]),
                   "store": rng.pick([0, 18, 149, rng.between(0, 149)]),
                   "resume": rng.pick([0, 25, 149, rng.between(0, 149)]),
                   "load": rng.pick([0, 12, 149, rng.between(0, 149)])}
        small = False
        for fault in faults:
            if fault == "main_empty":
                lengths["main"] = 0
            elif fault == "main_many":
                lengths["main"] = rng.between(129, 140)
            elif fault == "partial_many":
                lengths[rng.pick(["store", "resume", "load"])] = rng.between(150, 160)
            elif fault == "raw":
                small = True
            else:
                mutate_params(rng, p, fault, "g17p")
        f = {}
        put_params(f, p)
        put_objects(f, free_objects(rng))
        put_metadata(f, free_metadata(rng))
        for name, n in lengths.items():
            f["regs." + name] = reglist(random_registers(rng, n))
        f["raw_len"] = raw_len(rng, FRAGMENT_SIZE, small)
        cases.add(cid, "g17p_frag_desc", cls, f)

    names = PARAM_FAULTS_M5 + ["dispatch_bit", "tile_flags", "context", "pb_mismatch",
                               "ordinal", "low", "raw"]
    for kind, size in (("m5_ta_desc", TA_SIZE), ("m5_frag_desc", FRAGMENT_SIZE)):
        for cid, cls, faults in plan(rng, kind, names):
            p = valid_params(rng, "m5")
            c = valid_controls(rng)
            m = valid_metadata(rng, p)
            limit = M64 - size
            low = rng.pick([0, limit, rng.below(limit + 1), JOB_LOW])
            small = False
            for fault in faults:
                if fault == "dispatch_bit":
                    c["ta_dispatch_control"] |= 1
                elif fault == "tile_flags":
                    c["fragment_tile_flags"] |= 1 << rng.pick([32, 38, 42, 52, 61])
                elif fault == "context":
                    m["context_id"] = rng.pick([0, 256, M32, rng.between(256, M32)])
                elif fault == "pb_mismatch":
                    m["ta_hardware_buffer_id"] = p["ta_hardware_buffer_id"] ^ rng.between(1, M32)
                elif fault == "ordinal":
                    m["submission_ordinal"] = rng.pick([MAX_ORDINAL + 1, M64,
                                                        rng.between(MAX_ORDINAL + 1, M64)])
                elif fault == "low":
                    low = rng.pick([limit + 1, M64, M64 - 0x5F, rng.between(limit + 1, M64)])
                elif fault == "raw":
                    small = True
                else:
                    mutate_params(rng, p, fault, "m5")
            f = {}
            put_params(f, p)
            put_controls(f, c)
            put_objects(f, free_objects(rng))
            put_metadata(f, m)
            f["low"] = low
            f["raw_len"] = raw_len(rng, size, small)
            cases.add(cid, kind, cls, f)


def usc_state(rng):
    allocated = rng.pick([0x1000, USC_CAPACITY, M64 & ~0xFFF, (rng.bits(64) & ~0xFFF) or 0x1000])
    return {"control": rng.pick([FW, 0xFFFF_FFFF_FFFF_FF40, FW + (rng.below((M64 - 0x80 - FW) >> 6) << 6)]),
            "required_bytes": rng.pick([1, allocated, rng.between(1, allocated)]),
            "allocated_bytes": allocated,
            "statistics": rng.pick([FW, 0xFFFF_FFFF_FFFF_FF80, FW + (rng.below((M64 - 0x40 - FW) >> 6) << 6)])}


USC_FAULTS = ["control_low", "control_align", "control_overflow", "stats_low", "stats_align",
              "stats_overflow", "required_zero", "required_big", "allocated_align"]


def mutate_usc(rng, s, fault):
    if fault == "control_low":
        s["control"] = rng.pick([0, FW - 0x40, rng.below(FW) & ~0x3F])
    elif fault == "control_align":
        s["control"] |= rng.between(1, 0x3F)
    elif fault == "control_overflow":
        s["control"] = rng.pick([0xFFFF_FFFF_FFFF_FF80, 0xFFFF_FFFF_FFFF_FFC0])
    elif fault == "stats_low":
        s["statistics"] = rng.pick([0, FW - 0x40])
    elif fault == "stats_align":
        s["statistics"] |= rng.between(1, 0x3F)
    elif fault == "stats_overflow":
        s["statistics"] = 0xFFFF_FFFF_FFFF_FFC0
    elif fault == "required_zero":
        s["required_bytes"] = 0
    elif fault == "required_big":
        if s["allocated_bytes"] == M64 & ~0xFFF:
            s["allocated_bytes"] -= 0x1000
        s["required_bytes"] = s["allocated_bytes"] + rng.between(1, 0xFFF)
    else:
        s["allocated_bytes"] |= rng.between(1, 0xFFF)


def add_render_small(cases, rng):
    names = (["ta_len", "fragment_len"] + ["ta." + f for f in USC_FAULTS]
             + ["fragment." + f for f in USC_FAULTS])
    for cid, cls, faults in plan(rng, "m5_usc", names):
        ta, fr = usc_state(rng), usc_state(rng)
        ta_len, fr_len = TA_SIZE + rng.below(3) * 0x40, FRAGMENT_SIZE + rng.below(3) * 0x40
        for fault in faults:
            if fault == "ta_len":
                ta_len = rng.below(TA_SIZE)
            elif fault == "fragment_len":
                fr_len = rng.below(FRAGMENT_SIZE)
            else:
                stage, name = fault.split(".")
                mutate_usc(rng, ta if stage == "ta" else fr, name)
        f = {"ta_len": ta_len, "fragment_len": fr_len}
        put_usc(f, ta, "ta")
        put_usc(f, fr, "fragment")
        cases.add(cid, "m5_usc", cls, f)
    for cid, cls, faults in plan(rng, "metrics_record", ["any"], False):
        if not faults:
            value = rng.pick([USER + (rng.below(1 << 26) << 6), USER, USER + (1 << 32) - 0x40])
        else:
            value = rng.pick([USER + (1 << 32), USER - 1, 0, M64, USER + (1 << 32) + 0x40,
                              USER + (rng.below(1 << 26) << 6) + rng.between(1, 0x3F),
                              rng.below(USER), USER + (1 << 32) + (rng.bits(40) << 6)])
        cases.add(cid, "metrics_record", cls, {"scene_metrics": value})
    for cid, cls, faults in plan(rng, "pb_descriptor", ["page_list", "page_count"]):
        page_list = rng.pick([rng.between(1, (1 << 35) - 1) << 7, 0x80, ((1 << 35) - 1) << 7])
        page_count = rng.pick([1, 48, (1 << 22) - 1, rng.between(1, (1 << 22) - 1)])
        for fault in faults:
            if fault == "page_list":
                page_list = rng.pick([0, 1 << 42, M64, page_list | rng.between(1, 0x7F),
                                      (1 << 42) + (rng.bits(20) << 7)])
            else:
                page_count = rng.pick([0, 1 << 22, M32, rng.between(1 << 22, M32)])
        cases.add(cid, "pb_descriptor", cls, {"page_list": page_list, "page_count": page_count})
    names = ["width", "height", "layers", "utile", "clusters", "overflow"]
    for cid, cls, faults in plan(rng, "target_layout", names):
        uw, uh = rng.pick(UTILES)
        f = {"width": rng.pick([1, 16384, rng.between(1, 16384)]),
             "height": rng.pick([1, 16384, rng.between(1, 16384)]),
             "layers": rng.pick([1, 1, 2, 2048, rng.between(1, 2048)]),
             "utile_width": uw, "utile_height": uh,
             "clusters": rng.pick([1, 1, 2, rng.between(1, 64), rng.between(1, 1 << 16)])}
        for fault in faults:
            if fault in ("width", "height"):
                f[fault] = rng.pick([0, 16385, M32, rng.between(16385, M32)])
            elif fault == "layers":
                f["layers"] = rng.pick([0, 2049, M16])
            elif fault == "utile":
                f["utile_width"], f["utile_height"] = rng.pick([(16, 32), (8, 8), (0, 0),
                                                                (rng.bits(8), 7)])
            elif fault == "clusters":
                f["clusters"] = 0
            else:  # tpc_bytes multiplication overflows usize (64-bit)
                f.update(width=16384, height=16384, layers=2048, utile_width=16, utile_height=16,
                         clusters=rng.pick([1 << 30, M32, rng.between(1 << 30, M32)]))
        cases.add(cid, "target_layout", cls, f)
    for cid, cls, faults in plan(rng, "deflake", ["page_len", "width", "height"]):
        f = {"page_len": 0x4000,
             "width": rng.pick([1, 2, 3, 16384, rng.between(1, 16384)]),
             "height": rng.pick([1, 2, 3, 16384, rng.between(1, 16384)])}
        for fault in faults:
            if fault == "page_len":
                f["page_len"] = rng.pick([0, 0x3FFF, 0x4001, 0x8000])
            else:
                f[fault] = rng.pick([0, 16385, M32, rng.between(16385, M32)])
        cases.add(cid, "deflake", cls, f)


def random_channel(rng):
    cfg = dict(
        ring_low=rng.pick([1, (1 << 28) - 1, rng.between(1, (1 << 28) - 1)]) << 14,
        ring_high=FW + (rng.pick([0, (M64 - FW) >> 14, rng.below(((M64 - FW) >> 14) + 1)]) << 14),
        queue_id=rng.between(0, 127), priority=rng.between(0, 3),
        install_queue=rng.below(2), gpu_context=rng.between(1, 255),
        event=None if rng.chance(40) else (
            FW + (rng.below(((M64 - FW) >> 3) + 1) << 3), free(rng, "u64"), free(rng, "u32")),
        channel_control=FW + (rng.below(((M64 - FW) >> 3) + 1) << 3),
        update_scheduler=rng.below(2), scheduler_index=free(rng, "u32"),
        channel_stamp_index=free(rng, "u32"), update_context=rng.below(2),
        owner_context=free(rng, "u32"), extended_command=rng.below(2))
    return cfg


def fw8(rng):
    return FW + (rng.below(((M64 - FW) >> 3) + 1) << 3)


def add_channel(cases, rng):
    names = ["dm", "cdm", "pb_dm", "qid", "prio", "ctx", "ring_low", "ring_high", "control",
             "event", "pb_addr"]
    for cid, cls, faults in plan(rng, "channel_config_for", names):
        cfg = random_channel(rng)
        dm, cdm = rng.between(0, 2), rng.between(0, 2)
        gsu = None if rng.chance(50) else free(rng, "u64")
        pb = None
        if rng.chance(40):
            dm = 0
            pb = (fw8(rng), free(rng, "u64"), free(rng, "u32"), free(rng, "u32"))
        for fault in faults:
            if fault == "dm":
                dm = rng.pick([3, M32, rng.between(3, M32)])
            elif fault == "cdm":
                cdm = rng.pick([3, M32, rng.between(3, M32)])
            elif fault == "pb_dm":
                pb = pb or (fw8(rng), 1, 0, 0)
                dm = rng.between(1, 2)
            elif fault == "qid":
                cfg["queue_id"] = rng.between(128, 255)
            elif fault == "prio":
                cfg["priority"] = rng.between(4, 255)
            elif fault == "ctx":
                cfg["gpu_context"] = 0
            elif fault == "ring_low":
                cfg["ring_low"] = rng.pick([0, 1 << 42, M64 & ~0x3FFF, cfg["ring_low"] | 0x2000,
                                            cfg["ring_low"] | rng.between(1, 0x3FFF)])
            elif fault == "ring_high":
                cfg["ring_high"] = rng.pick([FW - 0x4000, 0, cfg["ring_high"] | 0x8,
                                             cfg["ring_high"] | 0x2000, cfg["ring_high"] | 1])
            elif fault == "control":
                cfg["channel_control"] = rng.pick([FW - 8, 0, cfg["channel_control"] | 4])
            elif fault == "event":
                cfg["event"] = (rng.pick([FW - 8, 1, FW | 2]), 0, 0)
            else:
                pb = (rng.pick([FW - 8, 0, FW | 4]), 1, 2, 3)
                dm = 0
        f = channel_fields(cfg)
        f.update(data_master=dm, channel_data_master=cdm, gpu_state_update=gsu,
                 pb=None if pb is None else ":".join(hexs(v) for v in pb))
        cases.add(cid, "channel_config_for", cls, f)
    names = ["queue_id", "priority", "gpu_context", "ring_low", "control"]
    for cid, cls, faults in plan(rng, "channel_config", names):
        cfg = random_channel(rng)
        for fault in faults:
            if fault == "queue_id":
                cfg["queue_id"] = rng.between(128, 255)
            elif fault == "priority":
                cfg["priority"] = rng.between(4, 255)
            elif fault == "gpu_context":
                cfg["gpu_context"] = 0
            elif fault == "ring_low":
                cfg["ring_low"] = rng.pick([0, 1 << 42])
            else:
                cfg["channel_control"] = FW - 8
        cases.add(cid, "channel_config", cls, channel_fields(cfg))


def addr32(rng):
    return rng.pick([0, ((1 << 38) - 1) << 5, rng.below(1 << 38) << 5])


def add_sksm(cases, rng):
    stamp40 = lambda: rng.pick([0, 1, (1 << 40) - 1, rng.bits(40), rng.below(0x200)])
    names = ["qid", "prio", "stamp", "full", "deps", "qos", "rce_kind", "rce_tag", "mc_index",
             "mc_count", "mc_addr", "dep_qid", "dep_stamp", "dep_kind", "pred_stamp",
             "pred_kind", "rce_addr"]
    for cid, cls, faults in plan(rng, "sksm_entry", names):
        queue = {"id": rng.between(0, 127), "priority": rng.between(0, 3),
                 "current_stamp": stamp40(), "submitted": rng.pick([0, 255, rng.below(256)]),
                 "previous_stamp": None if rng.chance(50) else stamp40()}
        n = rng.pick([0, 1, 31, rng.between(0, 31)])
        ops = {"barriers": [(rng.between(0, 127), stamp40(), rng.between(0, 3)) for _ in range(n)],
               "first_predecessor": stamp40(), "implicit_dependency_type": rng.between(0, 3),
               "mcache": None if rng.chance(60) else (addr32(rng), rng.between(0, 63),
                                                      rng.pick([1, 64, rng.between(1, 64)])),
               "flag_bit1": rng.below(2), "flag_bit61": rng.below(2), "flag_bit63": rng.below(2),
               "payload": [free(rng, "u64"), free(rng, "u64")], "qos_byte_32": free(rng, "u8"),
               "qos_class_40": rng.between(0, 31), "qos_word_48": free(rng, "u16"),
               "event_mask": [free(rng, "u64") for _ in range(4)], "rce_kind": rng.between(0, 3),
               "rce": [(addr32(rng), rng.between(0, 0x7F)) for _ in range(4)],
               "auxiliary": free(rng, "u64")}
        for fault in faults:
            if fault == "qid":
                queue["id"] = rng.between(128, 255)
            elif fault == "prio":
                queue["priority"] = rng.between(4, 255)
            elif fault == "stamp":
                queue["current_stamp"] = rng.pick([1 << 40, M64, rng.between(1 << 40, M64)])
            elif fault == "full":
                queue["submitted"] = rng.pick([256, M32, rng.between(256, M32)])
            elif fault == "deps":
                ops["barriers"] = [(0, 0, 0)] * rng.between(32, 40)
            elif fault == "qos":
                ops["qos_class_40"] = rng.between(32, 255)
            elif fault == "rce_kind":
                ops["rce_kind"] = rng.between(4, 255)
            elif fault == "rce_tag":
                k = rng.below(4)
                ops["rce"][k] = (ops["rce"][k][0], rng.between(0x80, 0xFF))
            elif fault in ("mc_index", "mc_count", "mc_addr"):
                a, idx, cnt = ops["mcache"] or (0, 0, 1)
                if fault == "mc_index":
                    idx = rng.between(64, 255)
                elif fault == "mc_count":
                    cnt = rng.pick([0, 65, 255])
                else:
                    a = rng.pick([a | rng.between(1, 31), 1 << 43, M64])
                ops["mcache"] = (a, idx, cnt)
            elif fault in ("dep_qid", "dep_stamp", "dep_kind"):
                if not ops["barriers"]:
                    ops["barriers"] = [(rng.between(0, 127), stamp40(), rng.between(0, 3))]
                k = rng.below(len(ops["barriers"]))
                q, s, kind = ops["barriers"][k]
                if fault == "dep_qid":
                    q = rng.between(128, 255)
                elif fault == "dep_stamp":
                    s = rng.pick([1 << 40, M64])
                else:
                    kind = rng.between(4, 255)
                ops["barriers"][k] = (q, s, kind)
            elif fault == "pred_stamp":
                if queue["previous_stamp"] is None:
                    ops["first_predecessor"] = rng.pick([1 << 40, M64])
                else:
                    queue["previous_stamp"] = rng.pick([1 << 40, M64])
            elif fault == "pred_kind":
                ops["implicit_dependency_type"] = rng.between(4, 255)
            elif fault == "rce_addr":
                k = rng.below(4)
                ops["rce"][k] = (rng.pick([ops["rce"][k][0] | rng.between(1, 31), 1 << 43, M64]),
                                 ops["rce"][k][1])
        cases.add(cid, "sksm_entry", cls, sksm_fields(queue, ops))
    for kind in ("add_kicks_for", "add_kicks"):
        for cid, cls, faults in plan(rng, kind, ["qid", "prio", "stamp", "count"]):
            f = {"queue_id": rng.between(0, 127), "priority": rng.between(0, 3),
                 "first_stamp": stamp40(), "count": rng.pick([1, 256, rng.between(1, 256)])}
            for fault in faults:
                if fault == "qid":
                    f["queue_id"] = rng.between(128, 255)
                elif fault == "prio":
                    f["priority"] = rng.between(4, 255)
                elif fault == "stamp":
                    f["first_stamp"] = rng.pick([1 << 40, M64])
                else:
                    f["count"] = rng.pick([0, 257, M16, rng.between(257, M16)])
            if kind == "add_kicks_for":
                f["dm"] = rng.between(0, 2)
            cases.add(cid, kind, cls, f)


def add_small(cases, rng):
    for i in range(VALID_PER_OP):
        cases.add(f"rand.state_reset.{i:04}", "state_reset", "random",
                  {"uncached_state": free(rng, "u64"), "command_pointer_ring": free(rng, "u64"),
                   "gpu_va_10": free(rng, "u64"), "word_48": free(rng, "u32"),
                   "gpu_va_9c": free(rng, "u64")})
    for i in range(VALID_PER_OP):
        g = rng.pick([rng.below(0x55555555), rng.below(0x1000000), rng.below(0x1000)])
        cases.add(f"rand.pointer_head.{i:04}", "pointer_head", "random", {"generation": g})
    for g in (0x55555555, 0x55555556, 0xAAAAAAAA, M32):
        cases.add(f"wrap.pointer_head.{g:x}", "pointer_head", "wrap", {"generation": g})


def pair_case(rng, valid):
    stamp = rng.between(1, 0xFFFFFF) << 8
    la = rng.pick([JOB_LIST, rng.between(1, M64)])
    c = {"submitted": 2, "completed": 2, "linked": 0, "list": [0, la], "stamps": [stamp, stamp],
         "signalled": [0xC00 | (rng.bits(64) if rng.chance(50) else 0), rng.bits(64)]}
    if not valid:
        c = {"submitted": free(rng, "u32"), "completed": free(rng, "u32"),
             "linked": free(rng, "u32"), "list": [free(rng, "u64"), free(rng, "u64")],
             "stamps": [free(rng, "u32"), free(rng, "u32")],
             "signalled": [free(rng, "u64"), free(rng, "u64")]}
        stamp, la = free(rng, "u32"), free(rng, "u64")
    return c, la, stamp


def pair_fields(c, la, stamp):
    return {"g.submitted": c["submitted"], "g.completed": c["completed"], "g.linked": c["linked"],
            "g.list": ":".join(hexs(v) for v in c["list"]),
            "g.stamps": ":".join(hexs(v) for v in c["stamps"]),
            "g.signalled": ":".join(hexs(v) for v in c["signalled"]),
            "list_address": la, "stamp": stamp}


def compute_fields(c, la, qid, stamp):
    return {"cc.submitted": c["submitted"], "cc.completed": c["completed"],
            "cc.linked": c["linked"], "cc.list": ":".join(hexs(v) for v in c["list"]),
            "cc.stamp": c["stamp"], "cc.signalled": ":".join(hexs(v) for v in c["signalled"]),
            "list_address": la, "queue_id": qid, "stamp": stamp}


def add_completion(cases, rng):
    base, la, stamp = pair_case(rng, True)
    edits = [
        ("valid", {}), ("list_address_zero", {"la": 0}), ("stamp_zero", {"stamp": 0}),
        ("stamp_low_byte", {"stamp": stamp | 1}), ("stamp_ff", {"stamp": 0xFFFFFFFF}),
        ("stamp_max_ok", {"stamp": 0xFFFFFF00}), ("submitted_1", {"submitted": 1}),
        ("submitted_3", {"submitted": 3}), ("completed_1", {"completed": 1}),
        ("both_3", {"submitted": 3, "completed": 3}), ("linked_1", {"linked": 1}),
        ("list0", {"list": [1, la]}), ("list1", {"list": [0, la ^ 1]}),
        ("stamp0_mismatch", {"stamps": [stamp ^ 0x100, stamp]}),
        ("stamp1_mismatch", {"stamps": [stamp, stamp ^ 0x200]}),
        ("signal_400_only", {"signalled": [0x400, 0]}), ("signal_800_only", {"signalled": [0x800, 0]}),
        ("signal_high_word", {"signalled": [0, 0xC00]}), ("signal_exact", {"signalled": [0xC00, 0]}),
        ("signal_all", {"signalled": [M64, M64]}),
    ]
    for name, edit in edits:
        c = {k: (list(v) if isinstance(v, list) else v) for k, v in base.items()}
        l2, s2 = edit.get("la", la), edit.get("stamp", stamp)
        for k, v in edit.items():
            if k not in ("la", "stamp"):
                c[k] = v
        if name == "stamp_max_ok":
            c["stamps"] = [s2, s2]
        cases.add(f"edge.pair_complete.{name}", "pair_complete", "edge", pair_fields(c, l2, s2))
    for i in range(VALID_PER_OP):
        c, l2, s2 = pair_case(rng, rng.chance(40))
        cases.add(f"rand.pair_complete.{i:04}", "pair_complete", "random", pair_fields(c, l2, s2))

    def compute_valid(qid):
        s = rng.between(1, 0xFFFFFF) << 8
        la2 = rng.between(1, M64)
        sig = [rng.bits(64) if rng.chance(50) else 0, rng.bits(64) if rng.chance(50) else 0]
        if qid < 128:
            sig[qid // 64] |= 1 << (qid % 64)
        return {"submitted": 1, "completed": 1, "linked": 0, "list": [0, la2], "stamp": s,
                "signalled": sig}, la2, s

    for qid in (0, 1, 10, 11, 63, 64, 65, 126, 127, 128, 200, 255):
        c, l2, s2 = compute_valid(qid)
        cases.add(f"edge.compute_complete.qid{qid}", "compute_complete", "edge",
                  compute_fields(c, l2, qid, s2))
        if qid < 128:
            c["signalled"][qid // 64] &= ~(1 << (qid % 64))
            c["signalled"][1 - qid // 64] = M64
            cases.add(f"edge.compute_complete.qid{qid}_other_word", "compute_complete", "edge",
                      compute_fields(c, l2, qid, s2))
    for name, key, value in (("submitted2", "submitted", 2), ("completed0", "completed", 0),
                             ("linked1", "linked", 1), ("stamp_mismatch", "stamp", 0x200)):
        c, l2, s2 = compute_valid(5)
        c[key] = value if key != "stamp" else s2 ^ value
        cases.add(f"edge.compute_complete.{name}", "compute_complete", "edge",
                  compute_fields(c, l2, 5, s2))
    for name, l2, s2 in (("la0", 0, 0x100), ("stamp0", 1, 0), ("stamp_low", 1, 0x180)):
        c, _, _ = compute_valid(5)
        c["list"] = [0, l2]
        c["stamp"] = s2
        cases.add(f"edge.compute_complete.{name}", "compute_complete", "edge",
                  compute_fields(c, l2, 5, s2))
    for i in range(VALID_PER_OP):
        qid = rng.pick([rng.between(0, 127), rng.between(0, 255)])
        if rng.chance(50):
            c, l2, s2 = compute_valid(qid)
        else:
            c = {"submitted": free(rng, "u32"), "completed": free(rng, "u32"),
                 "linked": free(rng, "u32"), "list": [free(rng, "u64"), free(rng, "u64")],
                 "stamp": free(rng, "u32"), "signalled": [free(rng, "u64"), free(rng, "u64")]}
            l2, s2 = free(rng, "u64"), free(rng, "u32")
        cases.add(f"rand.compute_complete.{i:04}", "compute_complete", "random",
                  compute_fields(c, l2, qid, s2))


def add_wrap(cases, rng):
    """Inputs where kernel Rust (overflow checks) panics; C must equal release Rust."""
    for i in range(2):
        p = valid_params(rng, "g17p")
        p["sampler_count"] = M32
        f = {}
        put_params(f, p)
        put_objects(f, free_objects(rng))
        put_metadata(f, free_metadata(rng))
        f["regs"] = reglist(random_registers(rng, 73))
        f["raw_len"] = TA_SIZE
        cases.add(f"wrap.g17p_ta_desc.sampler_max.{i}", "g17p_ta_desc", "wrap", f)
    for i in range(2):
        p = valid_params(rng, "m5")
        p["sampler_count"] = M32
        f = {}
        put_params(f, p)
        put_controls(f, valid_controls(rng))
        put_objects(f, free_objects(rng))
        put_metadata(f, valid_metadata(rng, p))
        f["low"] = JOB_LOW
        f["raw_len"] = TA_SIZE
        cases.add(f"wrap.m5_ta_desc.sampler_max.{i}", "m5_ta_desc", "wrap", f)
    for n in (1, 2):
        p = valid_params(rng, "g17p")
        f = {}
        put_params(f, p)
        put_objects(f, free_objects(rng))
        put_metadata(f, free_metadata(rng))
        f["regs.main"] = reglist(random_registers(rng, n))
        for name in ("store", "resume", "load"):
            f["regs." + name] = reglist(random_registers(rng, 3))
        f["raw_len"] = FRAGMENT_SIZE
        cases.add(f"wrap.g17p_frag_desc.main{n}", "g17p_frag_desc", "wrap", f)


def generate():
    rng = Rng(SEED)
    cases = CaseFile()
    add_profile(cases)
    add_render(cases, rng)
    add_render_small(cases, rng)
    add_channel(cases, rng)
    add_sksm(cases, rng)
    add_small(cases, rng)
    add_completion(cases, rng)
    add_wrap(cases, rng)
    return cases
