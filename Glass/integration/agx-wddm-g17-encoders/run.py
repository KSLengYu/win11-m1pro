#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Differential E2E: production C G17 job encoders vs the unchanged public Linux Rust."""
import argparse
import collections
import gzip
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
CORE = ROOT / "drivers/AppleAgxWddm/core"
REVISION = "e50ba38b24140fc0751b811ea093c8f843bcec76"
DEFAULT_LINUX = "/path/to/worktree/linux"
M5 = "drivers/gpu/drm/asahi/m5"
# SHA-256 of `git show e50ba38b:drivers/gpu/drm/asahi/m5/<file>`.
REFERENCE_SHA = {
    "render_desc.rs": "13ee5cc7d1789139a2e1bc84195e8545c31292b0d79ee5a699e97611cedfa937",
    "render.rs": "9f8700ac29dd63c12e412c07cff13c3543c8dc0888594e46060f79116c58fee8",
    "render_target.rs": "f2f8e75dbabc4f2633d115913a7e82d50820edff1c328f0650e2daf45d8e3ed5",
    "channel.rs": "83c4f19c4b47dcbdaf26dbf2a0c5f29bcad5463995099d701da69edab0c1b705",
    "sksm.rs": "52a502ca62855c37306e5b8ed06a153c67406f61b6abbb7708ef6d7bdbdd1899",
    "submission.rs": "53223fb17075d20d1b67f1630cc95fe8cf228d61e9be5d41401b89f737f60be8",
    "completion.rs": "4db22874f842c04d983c56331819d3cfd850f649e1146ff3119206ce0c6a6d60",
}
ENCODERS = [CORE / "agxw_agx3_render.c", CORE / "agxw_agx3_sksm.c"]
HEADERS = [CORE / "agxw_agx3_render.h", CORE / "agxw_agx3_sksm.h"]
MIN_CASES = 9000
MIN_VALID_PER_OP = 200
SANITIZED = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-g", "-fsanitize=address,undefined",
             "-fno-sanitize-recover=undefined", "-fno-omit-frame-pointer"]
STRICT = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-pedantic", "-Wvla", "-Wconversion",
          "-Wsign-conversion", "-Wshadow", "-ffreestanding", "-O2"]
ALLOWED_IMPORTS = {"memset", "memcpy", "memmove", "bzero", "__bzero", "__memset_chk",
                   "__memcpy_chk", "__stack_chk_fail", "__stack_chk_guard"}

C1 = "Common("
EXPECTED = {  # (op) -> statuses that must each be produced at least once
    "g17p_ta_regs": ["OK", "ERR:ZeroDimensions", "ERR:LayerCountOutOfRange",
                     "ERR:UtileDimensions", "ERR:AddressBeforeContext",
                     "ERR:UserAddressOutOfRange", "ERR:VdmAddressOutOfRange"],
    "g17p_frag_regs": ["OK", "ERR:ZeroDimensions", "ERR:LayerCountOutOfRange",
                       "ERR:UtileDimensions"],
    "g17p_ta_desc": ["OK", "ERR:BufferTooSmall", "ERR:UserAddressOutOfRange"],
    "g17p_frag_desc": ["OK", "ERR:BufferTooSmall", "ERR:ZeroDimensions",
                       "ERR:LayerCountOutOfRange", "ERR:UtileDimensions"],
    "m5_ta_regs": ["OK"] + [f"ERR:{C1}{e})" for e in (
        "ZeroDimensions", "LayerCountOutOfRange", "UtileDimensions", "AddressBeforeContext",
        "UserAddressOutOfRange", "VdmAddressOutOfRange")] + [
        "ERR:TileCountOutOfRange", "ERR:OverlappingTileFlags", "ERR:DispatchBitAlreadySet"],
    "m5_frag_regs": ["OK"] + [f"ERR:{C1}{e})" for e in (
        "ZeroDimensions", "LayerCountOutOfRange", "UtileDimensions")] + [
        "ERR:TileCountOutOfRange", "ERR:OverlappingTileFlags"],
    "m5_ta_desc": ["OK"] + [f"ERR:{C1}{e})" for e in (
        "ZeroDimensions", "LayerCountOutOfRange", "UtileDimensions", "AddressBeforeContext",
        "UserAddressOutOfRange", "VdmAddressOutOfRange", "BufferTooSmall",
        "ArithmeticOverflow")] + [
        "ERR:TileCountOutOfRange", "ERR:OverlappingTileFlags", "ERR:DispatchBitAlreadySet",
        "ERR:InvalidContext", "ERR:OwnershipMismatch"],
    "m5_frag_desc": ["OK"] + [f"ERR:{C1}{e})" for e in (
        "ZeroDimensions", "LayerCountOutOfRange", "UtileDimensions", "BufferTooSmall",
        "ArithmeticOverflow")] + [
        "ERR:TileCountOutOfRange", "ERR:OverlappingTileFlags", "ERR:InvalidContext",
        "ERR:OwnershipMismatch"],
    "m5_usc": ["OK", "ERR:Common(BufferTooSmall)", "ERR:InvalidUscState"],
    "metrics_record": ["OK", "ERR:OwnershipMismatch"],
    "pb_descriptor": ["OK", "ERR:OwnershipMismatch"],
    "target_layout": ["OK", "NONE"],
    "deflake": ["OK", "NONE"],
    "channel_config": ["OK", "ERR:QueueId", "ERR:Priority", "ERR:Context", "ERR:Address"],
    "channel_config_for": ["OK", "ERR:QueueId", "ERR:Priority", "ERR:Address", "ERR:Context",
                           "ERR:DataMaster"],
    "sksm_entry": ["OK", "ERR:QueueId", "ERR:Priority", "ERR:Stamp", "ERR:QueueFull",
                   "ERR:Dependencies", "ERR:DependencyType", "ERR:Address", "ERR:Mcache",
                   "ERR:Rce", "ERR:Qos"],
    "add_kicks_for": ["OK", "ERR:QueueId", "ERR:Priority", "ERR:Stamp", "ERR:AddCount"],
    "add_kicks": ["OK", "ERR:QueueId", "ERR:Priority", "ERR:Stamp", "ERR:AddCount"],
}
UNREACHABLE = {
    "M5RenderBuildError::SharedRegisterLayout":
        "render.rs rewrites fixed render_desc register lists; no input changes their "
        "length or order, so this refusal cannot be produced (ported unchanged).",
}

# Each mutant is a plausible porting mistake; every one must change some case.
MUTANTS = [
    ("ta_register_constant", "render", "0x1c051, UINT64_C(0x003a0012006b0003)",
     "0x1c051, UINT64_C(0x003a0012006b0002)"),
    ("register_order", "render",
     "    reg(out, &i, 0x10111, deflake_1);\n    reg(out, &i, 0x1c9b0, deflake_1);",
     "    reg(out, &i, 0x1c9b0, deflake_1);\n    reg(out, &i, 0x10111, deflake_1);"),
    ("usc_id_zero_extended", "render", "UINT64_C(0xffffffff00000000)", "UINT64_C(0)"),
    ("user_offset_boundary", "render", "address - G17P_USER_BASE > UINT32_MAX",
     "address - G17P_USER_BASE >= UINT32_MAX"),
    ("vdm_offset_boundary", "render", "address - G17P_USER_BASE >= G17P_VDM_USER_WINDOW_SIZE",
     "address - G17P_USER_BASE > G17P_VDM_USER_WINDOW_SIZE"),
    ("lifecycle_not_truncated", "render", "put_u64(raw, 0x08ce, (uint64_t)(uint32_t)p->lifecycle);",
     "put_u64(raw, 0x08ce, p->lifecycle);"),
    ("fragment_refusal_side_effect", "render",
     "    memset(raw, 0, AGXW_G17_FRAGMENT_DESCRIPTOR_SIZE);\n    if ((e = geometry(p, &g)) != 0)\n        return e;",
     "    if ((e = geometry(p, &g)) != 0)\n        return e;\n    memset(raw, 0, AGXW_G17_FRAGMENT_DESCRIPTOR_SIZE);"),
    ("third_16020_kept", "render",
     "return AGXW_G17_RENDER_SHARED_REGISTER_LAYOUT;\n                skip = 1;",
     "return AGXW_G17_RENDER_SHARED_REGISTER_LAYOUT;\n                skip = 0;"),
    ("work_key_check_order", "render",
     "    if (metadata->context_id == 0 || metadata->context_id > 255)\n        return AGXW_G17_RENDER_INVALID_CONTEXT;\n    if (metadata->ta_hardware_buffer_id != p->ta_hardware_buffer_id)\n        return AGXW_G17_RENDER_OWNERSHIP_MISMATCH;",
     "    if (metadata->ta_hardware_buffer_id != p->ta_hardware_buffer_id)\n        return AGXW_G17_RENDER_OWNERSHIP_MISMATCH;\n    if (metadata->context_id == 0 || metadata->context_id > 255)\n        return AGXW_G17_RENDER_INVALID_CONTEXT;"),
    ("usc_range_size", "render", "firmware_range(state->control, 0x80)",
     "firmware_range(state->control, 0x40)"),
    ("tpc_ignores_clusters", "render", "!checked_mul(t, layers, &t) || !checked_mul(t, clusters, &t) ||",
     "!checked_mul(t, layers, &t) ||"),
    ("deflake_sign_bit", "render", "put_u32(page, 0x9dc, y | UINT32_C(0x80000000));",
     "put_u32(page, 0x9dc, y);"),
    ("valid_mask_special_case", "sksm", "valid = count == 32 ? UINT32_MAX", "valid = count == 31 ? UINT32_MAX"),
    ("sksm_check_order", "sksm",
     "    if (operands->barrier_count >= 32)\n        return AGXW_G17_SKSM_DEPENDENCIES;\n    if (operands->qos_class_40 > 31)\n        return AGXW_G17_SKSM_QOS;",
     "    if (operands->qos_class_40 > 31)\n        return AGXW_G17_SKSM_QOS;\n    if (operands->barrier_count >= 32)\n        return AGXW_G17_SKSM_DEPENDENCIES;"),
    ("queue_after_no_wrap", "sksm", "(queue->current_stamp + 1) & STAMP_MASK",
     "queue->current_stamp + 1"),
    ("event_none_sentinel", "sksm", "put64(out, 0x3e, UINT64_MAX);", "put64(out, 0x3e, 0);"),
    ("pb_none_fill_short", "sksm", "memset(out + 0x76, 0xff, 0x86 - 0x76);",
     "memset(out + 0x76, 0xff, 0x85 - 0x76);"),
    ("u128_high_word_ignored", "sksm", "c->signalled[queue_id / 64]", "c->signalled[0]"),
    ("pointer_ring_size", "sksm", "(1u + generation * 3u) % AGXW_G17_GRAPHICS_POINTER_COUNT",
     "(1u + generation * 3u) % 0x4ffu"),
    ("kick_count_boundary", "sksm", "count == 0 || count > 256", "count == 0 || count >= 256"),
]


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def le(hexs, offset, width):
    return int.from_bytes(bytes.fromhex(hexs[2 * offset:2 * (offset + width)]), "little")


def load_results(path):
    out = collections.OrderedDict()
    for line in Path(path).read_text().splitlines():
        cid, status, payload = line.split(" ")
        assert cid not in out, f"duplicate result {cid}"
        out[cid] = (status, payload)
    return out


def anchors(results, cases):
    """Spec 2.4 values, checked on the reference output of the first-job profile."""
    H, L, QH = cases.JOB_HIGH, cases.JOB_LOW, cases.QUEUE_HIGH
    job = results["profile.g1.job"][1]
    f = 0x4000
    checks = [
        ("TA selector", job, 0, 4, 0), ("TA submit sequence", job, 4, 8, 1),
        ("TA context id", job, 0xC, 4, 5), ("TA scheduler", job, 0x10, 8, H + 0x8000),
        ("TA PB hw id", job, 0x18, 4, 0), ("TA PM", job, 0x20, 8, H + 0xC000),
        ("TA scene 1", job, 0x28, 8, H + 0x30080), ("TA scene zero", job, 0x30, 8, H + 0x32800),
        ("TA boundaries 0x38", job, 0x38, 2, 79), ("TA 0x3a", job, 0x3A, 2, 82),
        ("TA 0x3c", job, 0x3C, 2, 82), ("TA work ordinal", job, 0x48, 4, 0),
        ("TA first register", job, 0x60, 4, 0x01748), ("TA first value", job, 0x64, 8, 1),
        ("TA program alias", job, 0x760, 8, L + 0x60),
        ("TA register header", job, 0x768, 4, (82 * 12) << 16 | 82),
        ("TA tpc", job, 0x780, 8, cases.PLACEMENT["tpc"]), ("TA tpc size", job, 0x788, 8, 0x800),
        ("TA byte 0x789", job, 0x789, 1, 8), ("TA queue 0x79c", job, 0x79C, 4, 11),
        ("TA stamp 0x7a0", job, 0x7A0, 8, 0x100), ("TA 0x7a8", job, 0x7A8, 8, 1),
        ("TA deflake", job, 0x7D6, 4, cases.PLACEMENT["deflake"] + 0x340 - cases.USER),
        ("TA 0x85f", job, 0x85F, 1, 7), ("TA 0x876", job, 0x876, 4, 0xFFFFFFFF),
        ("TA 0x892", job, 0x892, 4, 0), ("TA 0x8c6", job, 0x8C6, 8, (1 << 40) | 1),
        ("TA 0x932", job, 0x932, 1, 0), ("TA USC control", job, 0x934, 8, H + 0x1C000),
        ("TA 0x93c", job, 0x93C, 1, 1), ("TA USC required", job, 0x93D, 8, 0x7D4000),
        ("TA USC statistics", job, 0x945, 8, H + 0x24000), ("TA generation", job, 0x94D, 1, 1),
        ("FRG selector", job, f, 4, 1), ("FRG submit sequence", job, f + 4, 8, 0),
        ("FRG context id", job, f + 0xC, 4, 5), ("FRG scheduler", job, f + 0x20, 8, H + 0x8000),
        ("FRG PM", job, f + 0x28, 8, H + 0xC000), ("FRG scene", job, f + 0x30, 8, H + 0x30080),
        ("FRG scene zero", job, f + 0x38, 8, H + 0x32800),
        ("FRG tilemap", job, f + 0x40, 8, cases.PLACEMENT["target"]),
        ("FRG samples", job, f + 0x50, 4, 1), ("FRG tiles", job, f + 0x78, 8, 64),
        ("FRG 0x80", job, f + 0x80, 2, 87), ("FRG 0x82", job, f + 0x82, 2, 89),
        ("FRG 0x84", job, f + 0x84, 2, 89), ("FRG 0x88", job, f + 0x88, 2, 90),
        ("FRG 0x90", job, f + 0x90, 4, 1), ("FRG main alias", job, f + 0x7A0, 8, L + 0x40A0),
        ("FRG main header", job, f + 0x7A8, 4, (90 * 12) << 16 | 90),
        ("FRG store alias", job, f + 0xEC0, 8, L + 0x47C0),
        ("FRG store header", job, f + 0xEC8, 4, (18 * 12) << 16 | 18),
        ("FRG resume alias", job, f + 0x15E0, 8, L + 0x4EE0),
        ("FRG resume header", job, f + 0x15E8, 4, (25 * 12) << 16 | 25),
        ("FRG load alias", job, f + 0x1D00, 8, L + 0x5600),
        ("FRG load header", job, f + 0x1D08, 4, (12 * 12) << 16 | 12),
        ("FRG 0x1fb0", job, f + 0x1FB0, 4, 8), ("FRG 0x2150", job, f + 0x2150, 4, 0x100),
        ("FRG 0x2154", job, f + 0x2154, 4, 11), ("FRG 0x2160", job, f + 0x2160, 8, (1 << 40) | 1),
        ("FRG 0x21cc", job, f + 0x21CC, 1, 0), ("FRG USC control", job, f + 0x21CE, 8, H + 0x1C000),
        ("FRG USC required", job, f + 0x21D7, 8, 0x934000),
        ("FRG USC statistics", job, f + 0x21DF, 8, H + 0x24040),
        ("FRG generation", job, f + 0x21E7, 1, 1), ("FRG 0x222d", job, f + 0x222D, 1, 0),
    ]
    job2 = results["profile.g2.job"][1]
    checks += [("g2 TA stamp", job2, 0x7A0, 8, 0x200), ("g2 TA 0x7a8", job2, 0x7A8, 8, 2),
               ("g2 TA 0x8b6", job2, 0x8B6, 4, 0x200), ("g2 TA 0x8c6", job2, 0x8C6, 8, (1 << 40) | 2),
               ("g2 FRG 0x2150", job2, f + 0x2150, 4, 0x200),
               ("g2 FRG 0x2160", job2, f + 0x2160, 8, (1 << 40) | 2)]
    ta, fr = results["profile.g1.ta.sksm"][1], results["profile.g1.fragment.sksm"][1]
    checks += [
        ("SKSM TA header", ta, 0, 8, 0x1000_2800_0000_0004),
        ("SKSM FRG header", fr, 0, 8, 0x1000_2C00_0000_0004),
        ("SKSM TA descriptor", ta, 0x10, 8, H), ("SKSM TA queue", ta, 0x18, 8, QH + 10 * 0xC0),
        ("SKSM FRG descriptor", fr, 0x10, 8, H + 0x4000),
        ("SKSM FRG queue", fr, 0x18, 8, QH + 11 * 0xC0),
        ("SKSM TA valid/qos", ta, 0x20, 8, 1 | 3 << 32 | 12 << 40 | 0xFFFF << 48),
        ("SKSM FRG valid/qos", fr, 0x20, 8, 3 | 3 << 32 | 24 << 40 | 0xFFFF << 48),
        ("SKSM TA predecessor", ta, 0x28, 8, 10 << 40),
        ("SKSM FRG barrier", fr, 0x28, 8, 1 | 10 << 40),
        ("SKSM FRG predecessor", fr, 0x30, 8, 11 << 40),
        ("SKSM TA kinds", ta, 0x180, 8, 1), ("SKSM FRG kinds", fr, 0x180, 8, 5),
        ("SKSM TA RCE", ta, 0x150, 8, ((L + 0x60) >> 5) | 79 << 43),
        ("SKSM FRG RCE0", fr, 0x150, 8, ((L + 0x40A0) >> 5) | 87 << 43),
        ("SKSM FRG RCE3", fr, 0x168, 8, ((L + 0x5600) >> 5) | 12 << 43),
        ("SKSM TA aux", ta, 0x178, 8, 0x3F_FFFF_FFFF_FFFF), ("SKSM TA offset", ta, 0x200, 4, 0x200),
    ]
    for g, offset in ((255, 0x1FE00), (256, 0), (257, 0x200)):
        checks.append((f"SKSM g{g} offset", results[f"profile.g{g}.ta.sksm"][1], 0x200, 4, offset))
    kick = results["profile.g1.ta.kick"][1]
    checks.append(("TA kick bytes", kick, 0, 21, int.from_bytes(bytes.fromhex(
        "0e000000" "0a00" "0100" "02" "0100000000000000" "00000000"), "little")))
    ins, run = results["profile.ta.install_config"][1], results["profile.ta.runtime_config"][1]
    frun = results["profile.fragment.runtime_config"][1]
    checks += [
        ("tag", ins, 0, 4, 15), ("ring low", ins, 8, 8, cases.ENTRY_LOW),
        ("ring high", ins, 0x10, 8, cases.ENTRY_HIGH), ("queue", ins, 0x18, 2, 10),
        ("install", ins, 0x1A, 4, 1), ("priority", ins, 0x1E, 4, 2), ("dm", ins, 0x22, 4, 0),
        ("context", ins, 0x32, 4, 5), ("no event ts", ins, 0x3E, 8, (1 << 64) - 1),
        ("no event index", ins, 0x46, 4, 0xFFFFFFFF), ("control", ins, 0x4A, 8, cases.CONTROL),
        ("update scheduler", ins, 0x52, 4, 1), ("channel dm", ins, 0x5E, 4, 2),
        ("no PB event", ins, 0x76, 16, (1 << 128) - 1),
        ("runtime gsu flag", run, 0x26, 4, 1), ("runtime gsu", run, 0x2A, 8, 0),
        ("runtime event", run, 0x36, 8, H + 0x1C000), ("runtime ts", run, 0x3E, 8, 1),
        ("runtime index", run, 0x46, 4, 1), ("runtime update ctx", run, 0x62, 4, 1),
        ("runtime owner", run, 0x66, 4, 1), ("runtime PB", run, 0x6E, 8, H + 0xC000),
        ("runtime PB ts", run, 0x76, 8, 1), ("FRG runtime dm", frun, 0x22, 4, 1),
        ("FRG runtime stamp index", frun, 0x5A, 4, 1),
        ("FRG runtime no PB", frun, 0x76, 16, (1 << 128) - 1),
    ]
    reset = results["profile.ta.state_reset"][1]
    checks += [("reset +0", reset, 0, 8, QH + 0x4000), ("reset +8", reset, 8, 8, QH + 0x8000),
               ("reset +0x10", reset, 0x10, 8, cases.JOB_LIST), ("reset +0x24", reset, 0x24, 4, 0xFFFFFFFF),
               ("reset +0x28", reset, 0x28, 4, 4), ("reset +0x44", reset, 0x44, 4, 0xFFFFFFFF),
               ("reset +0x9c", reset, 0x9C, 8, cases.CONTROL)]
    for g, head in ((0, 1), (1, 4), (426, 0x4FF), (427, 2)):
        checks.append((f"pointer head {g}", results[f"profile.pointer_head.{g:x}"][1], 0, 4, head))
    checks.append(("pair complete g1", results["profile.g1.pair_complete"][1], 0, 1, 1))
    failed = []
    for name, payload, offset, width, value in checks:
        got = le(payload, offset, width)
        if got != value:
            failed.append(f"{name}: +{offset:#x} = {got:#x}, spec {value:#x}")
    return len(checks), failed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--linux", type=Path, default=Path(DEFAULT_LINUX),
                        help="any git clone containing commit " + REVISION)
    parser.add_argument("--no-mutants", action="store_true", help="skip mutation testing")
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    cc = os.environ.get("CC", "clang")
    rustc = os.environ.get("RUSTC", "rustc")
    harness = [HERE / n for n in ("FAILURE-MODEL.md", "README.md", "run.py", "cases.py",
                                  "reference.rs", "replay.c")]
    report = {
        "result": "incomplete",
        "scope": "offline byte equality of the C G17 job encoders with the unchanged public "
                 "Linux Rust; not hardware qualification",
        "linux_reference": {"repository": str(args.linux), "revision": REVISION, "files": {}},
        "sources": {str(p.relative_to(ROOT)): sha(p) for p in harness + ENCODERS + HEADERS
                    if p.is_file()},
        "commands": [], "failures": [],
    }

    def run(command, log, timeout=600, check=True, cwd=ROOT):
        command = [str(c) for c in command]
        report["commands"].append(command)
        with (out / log).open("wb") as handle:
            rc = subprocess.run(command, cwd=cwd, stdout=handle, stderr=subprocess.STDOUT,
                                timeout=timeout).returncode
        if check and rc != 0:
            raise RuntimeError(f"{command[0]} failed ({rc}); see {log}")
        return rc

    def capture(command):
        return subprocess.run([str(c) for c in command], capture_output=True, text=True,
                              check=True).stdout.strip()

    try:
        # 1. Reference sources, byte-exact at the pinned commit.
        ref = out / "reference"
        (ref / "m5").mkdir(parents=True)
        commit = capture(["git", "-C", args.linux, "rev-parse", "--verify",
                          REVISION + "^{commit}"])
        assert commit == REVISION, "pinned commit not found"
        for name, expected in REFERENCE_SHA.items():
            data = subprocess.run(["git", "-C", str(args.linux), "show", f"{REVISION}:{M5}/{name}"],
                                  capture_output=True, check=True).stdout
            actual = hashlib.sha256(data).hexdigest()
            report["linux_reference"]["files"][name] = {"sha256": actual, "pinned": expected}
            assert actual == expected, f"{name}: SHA-256 {actual} != pinned {expected}"
            (ref / "m5" / name).write_bytes(data)
        shutil.copyfile(HERE / "reference.rs", ref / "reference.rs")
        report["toolchain"] = {"rustc": capture([rustc, "-vV"]),
                               "clang": capture([cc, "--version"]).splitlines()[0],
                               "python": sys.version.split()[0], "host": platform.platform()}

        # 2. Builds: Rust with and without overflow checks; C sanitized and strict.
        for mode, checks in (("checked", "on"), ("wrapping", "off")):
            run([rustc, "--edition=2021", "-O", "-C", f"overflow-checks={checks}",
                 ref / "reference.rs", "-o", out / f"reference-{mode}"], f"rust-{mode}-build.log")
        run([cc] + SANITIZED + ["-I", CORE, HERE / "replay.c"] + ENCODERS + ["-o", out / "replay"],
            "c-build.log")
        imports = {}
        for source in ENCODERS:
            obj = out / (source.stem + ".o")
            run([cc] + STRICT + ["-c", source, "-o", obj], f"strict-{source.stem}.log")
            names = capture(["nm", "-u", obj]).split()
            if platform.system() == "Darwin":  # Mach-O prefixes C symbols with one '_'
                names = [n[1:] if n.startswith("_") else n for n in names]
            imports[source.name] = sorted(set(names))
            extra = set(names) - ALLOWED_IMPORTS
            assert not extra, f"{source.name} imports {sorted(extra)}"
        # clang-cl front end for both Windows targets (no SDK: a two-function
        # <string.h> stand-in), and the aarch64 Windows frame sizes.
        shim = out / "msvc-shim"
        shim.mkdir()
        (shim / "string.h").write_text("#pragma once\n#include <stddef.h>\n"
                                       "void *memset(void *, int, size_t);\n"
                                       "void *memcpy(void *, const void *, size_t);\n")
        for target in ("aarch64-pc-windows-msvc", "x86_64-pc-windows-msvc"):
            run([cc, "--driver-mode=cl", f"--target={target}", "/std:c11", "/W4", "/WX", "/Zs",
                 "/X", "-imsvc", shim, "--"] + ENCODERS, f"clang-cl-{target}.log")
        frames = {}
        for source in ENCODERS:
            run([cc, "--target=aarch64-pc-windows-msvc", "-std=c11", "-ffreestanding", "-O2",
                 "-fstack-usage", "-isystem", shim, "-c", source, "-o",
                 out / (source.stem + ".obj")], f"stack-{source.stem}.log", cwd=out)
            for line in (out / (source.stem + ".su")).read_text().splitlines():
                where, size, _ = line.split("\t")
                frames[where.rsplit(":", 1)[-1]] = int(size)
        report["build"] = {"sanitized_flags": SANITIZED, "strict_flags": STRICT,
                           "encoder_imports": imports,
                           "clang_cl": ["/std:c11", "/W4", "/WX", "/Zs"],
                           "aarch64_windows_frames": dict(sorted(frames.items(),
                                                                 key=lambda kv: -kv[1])[:8])}

        # 3. One case file for every engine.
        spec = importlib.util.spec_from_file_location("g17_cases", HERE / "cases.py")
        cases = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cases)
        generated = cases.generate()
        case_file = out / "cases.txt"
        case_file.write_text(generated.text())
        meta = generated.meta

        # 4. Engines.
        engines = {"rust_checked": out / "reference-checked", "rust_wrapping": out / "reference-wrapping",
                   "c": out / "replay"}
        results = {}
        for name, binary in engines.items():
            run([binary, case_file, out / f"results-{name}.txt"], f"{name}.log")
            results[name] = load_results(out / f"results-{name}.txt")
            assert list(results[name]) == list(meta), f"{name}: case set or order differs"
        expected, checked, actual = (results["rust_wrapping"], results["rust_checked"],
                                     results["c"])

        # 5. Comparison.
        failures = report["failures"]
        per_case, statuses = {}, collections.defaultdict(collections.Counter)
        for cid, info in meta.items():
            want, got, strict = expected[cid], actual[cid], checked[cid]
            statuses[info["op"]][got[0]] += 1
            if got != want:
                offset = next((i // 2 for i in range(0, min(len(got[1]), len(want[1])), 2)
                               if got[1][i:i + 2] != want[1][i:i + 2]), None)
                failures.append({"case": cid, "op": info["op"], "rust": want[0], "c": got[0],
                                 "first_byte": offset})
            if info["class"] == "wrap":
                if strict[0] != "PANIC" or want[0] == "PANIC":
                    failures.append({"case": cid, "reason": "wrap case must panic only when checked"})
            elif strict != want:
                failures.append({"case": cid, "reason": "checked and wrapping Rust differ"})
            if want[0].startswith(("BADCASE", "PANIC", "CVIOLATION")) or \
               got[0].startswith(("BADCASE", "PANIC", "CVIOLATION")):
                failures.append({"case": cid, "reason": f"invalid status {want[0]} / {got[0]}"})
            if info["class"] == "random" and want[0] not in ("OK",):
                failures.append({"case": cid, "reason": f"in-range input refused: {want[0]}"})
            payload = bytes.fromhex(got[1]) if got[1] != "-" else b""
            per_case[cid] = {"op": info["op"], "class": info["class"], "status": got[0],
                             "bytes": len(payload), "sha256": hashlib.sha256(payload).hexdigest()}
        by_op = collections.Counter(m["op"] for m in meta.values())
        valid = collections.Counter(m["op"] for m in meta.values() if m["class"] == "random")
        for op, count in valid.items():
            if count < MIN_VALID_PER_OP:
                failures.append({"reason": f"{op}: only {count} in-range random cases"})
        if len(meta) < MIN_CASES:
            failures.append({"reason": f"only {len(meta)} cases (minimum {MIN_CASES})"})
        missing = [f"{op}:{s}" for op, wanted in EXPECTED.items() for s in wanted
                   if statuses[op][s] == 0]
        for op in ("pair_complete", "compute_complete"):
            outcomes = {actual[c][1] for c, m in meta.items() if m["op"] == op}
            if outcomes != {"00", "01"}:
                missing.append(f"{op}: outcomes {sorted(outcomes)}")
        failures += [{"reason": f"refusal path never exercised: {m}"} for m in missing]

        # 6. Independent anchors: Python's transcriptions and the spec values.
        rsrc8 = cases.serialize_params(cases.source_rsrc8()).hex()
        if expected["profile.source_rsrc8"][1] != rsrc8:
            failures.append({"reason": "cases.py source_rsrc8 transcription differs from Rust"})
        anchor_count, anchor_failed = anchors(expected, cases)
        failures += [{"reason": "spec anchor " + a} for a in anchor_failed]
        heads = {g: le(expected[f"profile.pointer_head.{g:x}"][1], 0, 4)
                 for g in [0] + cases.PROFILE_GENERATIONS + [g - 1 for g in cases.PROFILE_GENERATIONS]}
        ring = {}
        for g in cases.PROFILE_GENERATIONS:
            slots = [(heads[g - 1] + i) % 0x500 for i in range(3)]
            if slots != [(1 + (g - 1) * 3 + i) % 0x500 for i in range(3)] or \
               heads[g] != (slots[2] + 1) % 0x500:
                failures.append({"reason": f"item ring identity fails at generation {g}"})
            ring[str(g)] = {"items": slots, "producer": heads[g],
                            "sksm_offset": le(expected[f"profile.g{g}.ta.sksm"][1], 0x200, 4)}

        # 7. First-job artifacts (identical on both sides; written from the C output).
        artifacts = out / "first-job"
        artifacts.mkdir()
        manifest = {}
        for cid in [c for c in meta if c.startswith("profile.") and meta[c]["op"] != "pointer_head"]:
            data = bytes.fromhex(actual[cid][1]) if actual[cid][1] != "-" else b""
            path = artifacts / (cid[len("profile."):] + ".bin")
            path.write_bytes(data)
            manifest[path.name] = {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
        report["first_job"] = {"directory": str(artifacts), "files": manifest}

        # 8. Mutation testing: every plausible porting mistake must be caught.
        mutants = []
        if not args.no_mutants:
            sources = {"render": CORE / "agxw_agx3_render.c", "sksm": CORE / "agxw_agx3_sksm.c"}
            for name, target, old, new in MUTANTS:
                work = out / "mutants" / name
                work.mkdir(parents=True)
                for p in ENCODERS + HEADERS:
                    shutil.copyfile(p, work / p.name)
                text = sources[target].read_text()
                assert text.count(old) == 1, f"mutant {name}: anchor not unique"
                (work / sources[target].name).write_text(text.replace(old, new))
                built = run([cc, "-std=c11", "-O1", "-w", "-I", work, HERE / "replay.c",
                             work / "agxw_agx3_render.c", work / "agxw_agx3_sksm.c", "-o",
                             work / "replay"], f"mutant-{name}-build.log", check=False) == 0
                rc = run([work / "replay", case_file, work / "results.txt"],
                         f"mutant-{name}.log", check=False) if built else None
                differing = []
                if rc == 0:
                    mutated = load_results(work / "results.txt")
                    differing = [c for c in meta if mutated.get(c) != expected[c]]
                killed = built and (rc != 0 or bool(differing))
                mutants.append({"name": name, "file": sources[target].name, "built": built,
                                "exit": rc, "differing_cases": len(differing),
                                "first": differing[0] if differing else None, "killed": killed})
                if not built:
                    failures.append({"reason": f"mutant did not build: {name}"})
                elif not killed:
                    failures.append({"reason": f"mutant survived: {name}"})
                (work / "results.txt").unlink(missing_ok=True)

        # 9. Receipt.
        compressed = {}
        for name in list(engines) + ["cases"]:
            path = out / ("cases.txt" if name == "cases" else f"results-{name}.txt")
            compressed[name] = {"sha256": sha(path)}
            with path.open("rb") as src, gzip.open(str(path) + ".gz", "wb") as dst:
                shutil.copyfileobj(src, dst)
            path.unlink()
        report.update({
            "minimums": {"cases": MIN_CASES, "in_range_random_per_op": MIN_VALID_PER_OP},
            "cases": {"total": len(meta), "seed": hex(cases.SEED),
                      "by_class": dict(collections.Counter(m["class"] for m in meta.values())),
                      "by_op": dict(by_op), "in_range_random_by_op": dict(valid),
                      "statuses": {op: dict(c) for op, c in sorted(statuses.items())},
                      "wrap_cases": [c for c, m in meta.items() if m["class"] == "wrap"]},
            "files": compressed,
            "coverage": {"required": sum(len(v) for v in EXPECTED.values()), "missing": missing,
                         "unreachable": UNREACHABLE},
            "anchors": {"checked": anchor_count, "failed": anchor_failed},
            "item_ring": ring,
            "mutants": {"total": len(mutants), "killed": sum(m["killed"] for m in mutants),
                        "detail": mutants},
            "per_case": per_case,
        })
        report["result"] = "passed" if not failures else "failed"
    except Exception as error:
        report["result"] = "failed"
        report["error"] = f"{type(error).__name__}: {error}"
        raise
    finally:
        (out / "result.json").write_text(json.dumps(report, indent=1) + "\n")
        summary = {"result": report["result"], "cases": report.get("cases", {}).get("total"),
                   "failures": len(report["failures"]),
                   "mutants_killed": report.get("mutants", {}).get("killed"),
                   "receipt": str(out / "result.json")}
        print(("PASS " if report["result"] == "passed" else "FAIL ") + json.dumps(summary))
    sys.exit(0 if report["result"] == "passed" else 1)


if __name__ == "__main__":
    main()
