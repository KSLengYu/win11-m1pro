#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""--get-params end to end against a mock KMD (test/get_params_mock.c).

The mock runs the client's own get-params code (src/g17tc_params.c) against
a KMD built from the KMD's code. This script:

1. takes the identity words of the J813 record that
   integration/agx-wddm-g17-params/run.py publishes as its artifact (step 7),
   from run.py's own case generator and selection predicate -- nothing is
   retyped here;
2. runs the ok case: exactly the winsys's two calls, all 12 checks pass,
   params.bin equals the committed expectation (test/get_params_expected.json,
   SHA-256 and every decoded field; its SHA prefix must be the one committed in
   the suite's README), a second decode of params.bin with run.py's FIELDS
   table equals the receipt's, identity.bin decodes to the receipt's identity;
3. runs one negative case per winsys check (12: query, magic, version,
   identity size, contract version, params size, escape call, reply status,
   chip/generation/variant/revision mismatch): exit code, the one failing
   check, which checks were reached, which calls were made and files written;
   and a decode case whose 616 bytes are all non-zero;
4. with --boot-trace, runs the ok path on the identity words a J813 boot
   measured: the params.bin that boot's hardware should return from this KMD.

Writes OUT/result.json and OUT/<case>/{identity.bin,params.bin,receipt.json,mock.json}.
Exit 0 only if every check passed.
"""
import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys

CHECK_NAMES = [
    "identity_query", "identity_magic", "identity_version", "identity_struct_size",
    "identity_contract_version", "identity_params_blob_size", "get_params_escape_call",
    "get_params_reply_status", "params_chip_id_matches_identity",
    "params_gpu_generation_matches_identity", "params_gpu_variant_matches_identity",
    "params_gpu_revision_matches_identity", "params_vm_layout_well_formed",
]
# struct agxw_adapter_identity (agxw_contract.h, offsets _Static_assert'ed there).
IDENTITY_LAYOUT = ("<IIIIIIIIQII", ["magic", "version", "struct_size", "chip_id", "gpu_generation",
                                    "gpu_variant", "gpu_revision", "contract_version", "features",
                                    "params_blob_size", "submit_private_max_version"])
IDENTITY_HEX = {"magic", "chip_id", "gpu_variant", "gpu_revision", "features"}

results = []


def sha(data):
    return hashlib.sha256(data).hexdigest()


def check(name, ok, detail=""):
    results.append({"name": name, "status": "pass" if ok else "fail", "detail": detail})
    print(f"{name:<44} {'PASS' if ok else 'FAIL'}  {detail}")
    return ok


def load_suite(suite):
    spec = importlib.util.spec_from_file_location("agx_wddm_g17_params_run", suite / "run.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def suite_record(suite, module):
    """The identity words of run.py's artifact row, by run.py's own predicate."""
    source = (suite / "run.py").read_text()
    found = re.findall(r'j813 = next\(i for i, r in enumerate\(rows\) '
                       r'if r\[1\] == "(\w+)" and r\[2\] == (0x[0-9A-Fa-f]+)\)', source)
    if len(found) != 1:
        raise SystemExit("run.py: the step-7 artifact selection is not there exactly once")
    cls, version = found[0][0], int(found[0][1], 16)
    row = next(r for r in module.generate_cases() if r[1] == cls and r[2] == version)
    return row[0], {"id_version": row[2], "id_counts_1": row[3], "core_masks": list(row[4])}


def readme_prefix(suite):
    found = re.findall(r"KMD bytes SHA-256 ([0-9a-f]{8})\.\.\.", (suite / "README.md").read_text())
    if len(found) != 1:
        raise SystemExit("suite README: the committed KMD bytes SHA-256 prefix is not there exactly once")
    return found[0]


def words_arg(w):
    return ",".join(hex(x) for x in [w["id_version"], w["id_counts_1"]] + list(w["core_masks"]))


def words_json(w):
    return {"id_version": f"0x{w['id_version']:08x}", "id_counts_1": f"0x{w['id_counts_1']:08x}",
            "core_masks": [f"0x{m:08x}" for m in w["core_masks"]]}


def read_bits(w):
    """The bits agxw_g17_params_build (and Linux get_g17_id) reads: ID_VERSION
    family and revision, ID_COUNTS_1 dies/clusters/cores. The client's rebuild
    can only give these back (the J813's variant byte 0x02 and ID_COUNTS_1[23:20]
    are not in the reply)."""
    return {"id_version": w["id_version"] & 0xFF00FF00, "id_counts_1": w["id_counts_1"] & 0x000FFFFF,
            "core_masks": list(w["core_masks"])}


def run_case(mock, case, words, out, directory=None):
    d = out / (directory or case)
    shutil.rmtree(d, ignore_errors=True)
    d.mkdir(parents=True)
    rc = subprocess.run([str(mock), "--case", case, "--words", words_arg(words), "--out", str(d)]).returncode

    def read(name, as_json=False):
        p = d / name
        if not p.exists():
            return None
        return json.loads(p.read_text()) if as_json else p.read_bytes()

    return {"rc": rc, "dir": d, "receipt": read("receipt.json", True), "mock": read("mock.json", True),
            "identity": read("identity.bin"), "params": read("params.bin")}


def value(v):
    return int(v, 16) if isinstance(v, str) else v


def check_results(receipt):
    return {c["name"]: c["result"] for c in receipt["checks"]}


def decode_identity(blob):
    fmt, names = IDENTITY_LAYOUT
    vals = dict(zip(names, struct.unpack(fmt, blob)))
    return {k: (hex(v) if k in IDENTITY_HEX else v) for k, v in vals.items()}


def python_decode(blob, fields):
    """run.py's FIELDS table: (name, offset, width)."""
    return {name: int.from_bytes(blob[o:o + w], "little") for name, o, w in fields}


def compare_python_decode(receipt_params, blob, fields):
    """Every field of run.py's table against the receipt; mismatches as text."""
    decoded = python_decode(blob, fields)
    clusters = decoded["num_clusters_total"]
    bad = []
    beyond = 0
    for name, _, _ in fields:
        m = re.fullmatch(r"core_masks\[(\d+)\]", name)
        if m:
            i = int(m.group(1))
            if i < clusters:
                listed = receipt_params["core_masks"]
                if i >= len(listed) or value(listed[i]) != decoded[name]:
                    bad.append(name)
            elif decoded[name]:
                beyond += 1
            continue
        if value(receipt_params[name]) != decoded[name]:
            bad.append(name)
    if beyond != receipt_params["core_masks_nonzero_beyond_clusters"]:
        bad.append("core_masks_nonzero_beyond_clusters")
    return bad, len(fields)


def common(case, r, want_rc):
    rc, receipt, mock = r["rc"], r["receipt"], r["mock"]
    ok = (rc == want_rc and receipt is not None and mock is not None and mock["unexpected"] == 0 and
          receipt["exit_code"] == want_rc and receipt["result"] == ("pass" if want_rc == 0 else "fail"))
    detail = f"exit={rc} (want {want_rc})"
    if mock is not None and mock["unexpected"]:
        detail += f" unexpected calls: {mock['unexpected_why']}"
    return check(f"{case}.exit_code", ok, detail)


def run_ok(mock, out, words, expected, prefix, fields):
    r = run_case(mock, "ok", words, out)
    if not common("ok", r, 0):
        return r
    receipt, mk, params, identity = r["receipt"], r["mock"], r["params"], r["identity"]

    calls = mk["calls"]
    check("ok.calls_are_the_winsys_two",
          len(calls) == 2 and calls[0]["call"] == "D3DKMTQueryAdapterInfo" and calls[0]["type"] == 0 and
          calls[0]["bytes"] == 48 and calls[1]["call"] == "D3DKMTEscape" and calls[1]["type"] == 0 and
          calls[1]["hDevice"] == "0x00000000" and calls[1]["flags"] == 0 and
          calls[1]["hContext"] == "0x00000000" and calls[1]["bytes"] == 640 and
          calls[1]["magic"] == "0x45584741" and calls[1]["version"] == 1 and calls[1]["op"] == 0 and
          calls[1]["payload_size"] == 616 and calls[1]["reserved"] == 0 and
          [c["call"] for c in receipt["calls"]] == ["D3DKMTQueryAdapterInfo", "D3DKMTEscape"],
          "QAI(UMDRIVERPRIVATE, 48) then Escape(DRIVERPRIVATE, hDevice 0, flags 0, 'AGXE' v1 op 0, 616) "
          "and nothing else")
    check("ok.request_admitted_by_kmd_validator",
          receipt["get_params"]["request_admitted_by_shared_validator"] is True, "agxw_escape_validate")
    check("ok.kmt_escape_layout_vs_honeykrisp", mk["kmt_layout_checks"] > 100,
          f"compile_time_checks={mk['kmt_layout_checks']} (D3DKMT_ESCAPE included)")

    psha = sha(params) if params else None
    check("ok.params_bin_is_the_committed_record",
          params is not None and len(params) == expected["params_bytes"] and psha == expected["params_sha256"],
          f"bytes={len(params) if params else None} sha256={psha}")
    check("ok.expectation_matches_suite_readme", expected["params_sha256"].startswith(prefix),
          f"README prefix {prefix}")
    check("ok.params_bin_is_what_the_kmd_published",
          psha == mk["kmd_params_sha256"] == receipt["get_params"]["sha256"],
          "file == mock KMD's G17Params == receipt get_params.sha256")
    check("ok.receipt_params_equal_expectation", receipt["params"] == expected["params"],
          json.dumps(receipt["params"], sort_keys=True) if receipt["params"] != expected["params"] else
          f"{len(expected['params'])} fields")
    bad, n = compare_python_decode(receipt["params"], params, fields) if params else (["no params.bin"], 0)
    check("ok.receipt_decode_equals_run_py_fields", not bad,
          f"{n} fields of run.py FIELDS" + (f"; differ: {bad}" if bad else ""))

    isha = sha(identity) if identity else None
    ident = decode_identity(identity) if identity and len(identity) == 48 else None
    rid = {k: v for k, v in (receipt["identity"] or {}).items() if k not in ("file", "bytes", "sha256")}
    want_id = {k: v for k, v in expected["identity"].items() if k != "bytes"}
    check("ok.identity_bin_decodes_to_receipt",
          ident is not None and ident == rid and isha == receipt["identity"]["sha256"] == mk["kmd_identity_sha256"],
          f"sha256={isha}")
    check("ok.identity_equals_expectation", rid == want_id, "" if rid == want_id else json.dumps(rid))

    results_by_name = check_results(receipt)
    check("ok.all_winsys_checks_pass", all(results_by_name[n] == "pass" for n in CHECK_NAMES) and
          list(results_by_name) == CHECK_NAMES, f"{len(CHECK_NAMES)} checks in winsys order")
    check("ok.vm_layout_equals_expectation", receipt["vm_layout"] == expected["vm_layout"],
          json.dumps(receipt["vm_layout"]))
    rb = receipt["kmd_params_rebuild"]
    check("ok.kmd_params_rebuild_matches", rb["matches"] is True and rb["sha256"] == psha and
          rb["differing_fields"] == [] and rb["identity_words"] == words_json(read_bits(words)),
          f"rebuilt from the reply's measured fields: {rb['identity_words']}")
    check("ok.hardware_dependent_ranges", receipt["hardware_dependent"]["fields"] == expected["hardware_dependent"],
          ", ".join(f"{f['name']}@{f['offset']}+{f['bytes']}" for f in expected["hardware_dependent"]))
    check("ok.files_written", receipt["files"] == {"identity.bin": True, "params.bin": True} and
          receipt["failure"] is None, "identity.bin, params.bin, receipt.json")
    return r


# One negative case per winsys check: (mock case, exit code, failing check,
# its recorded actual value). The first four of the brief's list are
# identity_size, contract_version, params_size and chip_mismatch.
NEGATIVE = [
    ("identity_query", 13, "identity_query", "0xc00000bb"),          # STATUS_NOT_SUPPORTED
    ("identity_magic", 13, "identity_magic", "0x0"),
    ("identity_version", 13, "identity_version", "0x2"),
    ("identity_size", 13, "identity_struct_size", "0x28"),
    ("contract_version", 13, "identity_contract_version", "0x2"),
    ("params_size", 13, "identity_params_blob_size", "0x250"),       # the 592-byte G13/G14 layout
    ("escape_refused", 14, "get_params_escape_call", "0xc00000a3"),  # STATUS_DEVICE_NOT_READY
    ("reply_status", 14, "get_params_reply_status", -5),             # -EIO in a successful reply
    ("chip_mismatch", 15, "params_chip_id_matches_identity", "0x6020"),
    ("generation_mismatch", 15, "params_gpu_generation_matches_identity", "0xe"),
    ("variant_mismatch", 15, "params_gpu_variant_matches_identity", "0x53"),
    ("revision_mismatch", 15, "params_gpu_revision_matches_identity", "0x21"),
    ("vm_layout", 16, "params_vm_layout_well_formed", -1),            # vm_end past 1 << 42
]


def expected_states(failing):
    """The winsys order: the five identity field checks are all evaluated, as
    are the four match checks; anything after a failing group is not reached."""
    i = CHECK_NAMES.index(failing)
    last = 5 if 1 <= i <= 5 else 11 if 8 <= i <= 11 else i
    return {n: "fail" if n == failing else "pass" if j <= last else "not_reached"
            for j, n in enumerate(CHECK_NAMES)}


def run_negative(mock, out, words, case, want_rc, failing, actual):
    r = run_case(mock, case, words, out)
    if not common(case, r, want_rc):
        return
    receipt, mk = r["receipt"], r["mock"]
    res = check_results(receipt)
    want = expected_states(failing)
    entry = next(c for c in receipt["checks"] if c["name"] == failing)
    check(f"{case}.fails_{failing}_only", res == want and entry["actual"] == actual,
          f"actual={entry.get('actual')} expected={entry.get('expected')}" +
          ("" if res == want else f"; states {res}"))
    i = CHECK_NAMES.index(failing)
    escape_issued, identity_file, params_file = i >= 6, i >= 1, i >= 8
    calls = [c["call"] for c in mk["calls"]]
    check(f"{case}.calls_and_files",
          calls == ["D3DKMTQueryAdapterInfo"] + (["D3DKMTEscape"] if escape_issued else []) and
          receipt["get_params"]["requested"] is escape_issued and
          (r["identity"] is not None) == identity_file and (r["params"] is not None) == params_file and
          receipt["files"] == {"identity.bin": identity_file, "params.bin": params_file},
          f"calls={calls} identity.bin={identity_file} params.bin={params_file}")
    if case == "chip_mismatch":
        rb = receipt["kmd_params_rebuild"]
        check(f"{case}.rebuild_names_chip_id", rb["matches"] is False and rb["differing_fields"] == ["chip_id"],
              f"differing_fields={rb['differing_fields']}")


def run_decode_pattern(mock, out, words, fields):
    """Every byte of the reply non-zero, so a decoder that drops or shifts a
    byte of any field differs from run.py's table. The identity matches it;
    its VM window is noise, so the winsys's layout check refuses it (16)."""
    case = "decode_pattern"
    r = run_case(mock, case, words, out)
    if not common(case, r, 16):
        return
    params = r["params"]
    bad, n = compare_python_decode(r["receipt"]["params"], params, fields)
    check(f"{case}.receipt_decode_equals_run_py_fields", all(params) and not bad,
          f"{n} fields, {len(params)} non-zero bytes" + (f"; differ: {bad}" if bad else ""))
    ident = decode_identity(r["identity"])
    rid = {k: v for k, v in r["receipt"]["identity"].items() if k not in ("file", "bytes", "sha256")}
    check(f"{case}.identity_decode", ident == rid, "")


def run_boot_trace(mock, out, trace_path, expected, fields):
    trace = json.loads(Path(trace_path).read_text())
    words = {"id_version": int(trace["id_version"], 16), "id_counts_1": int(trace["id_counts_1"], 16),
             "core_masks": [int(trace[f"core_masks[{i}]"], 16) for i in range(3)]}
    r = run_case(mock, "ok", words, out, "boot_trace")
    if not common("boot_trace", r, 0):
        return None
    params = r["params"]
    committed_path = out / "ok" / "params.bin"  # the committed record, from the ok case
    committed = committed_path.read_bytes() if committed_path.exists() else None
    a = python_decode(params, fields)
    b = python_decode(committed, fields) if committed else {}
    differing = sorted({re.sub(r"\[\d+\]$", "", n) for n in a if a.get(n) != b.get(n)})
    measured = {f["name"] for f in expected["hardware_dependent"]}
    check("boot_trace.differs_only_in_measured_fields", committed is not None and set(differing) <= measured,
          f"differs from the committed record in {differing}")
    rb = r["receipt"]["kmd_params_rebuild"]
    check("boot_trace.rebuild_matches", rb["matches"] is True, "")
    return {"source": str(trace_path), "identity_words": words_json(words),
            "params_sha256": sha(params), "identity_sha256": sha(r["identity"]),
            "differs_from_committed_record_in": differing,
            "params": r["receipt"]["params"]}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--mock", type=Path, required=True)
    ap.add_argument("--suite", type=Path, required=True, help="integration/agx-wddm-g17-params")
    ap.add_argument("--expected", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--boot-trace", type=Path, help="boot-trace.json of a J813 hardware boot (optional)")
    args = ap.parse_args()

    out = args.out
    out.mkdir(parents=True, exist_ok=True)
    suite_mod = load_suite(args.suite)
    row_id, words = suite_record(args.suite, suite_mod)
    prefix = readme_prefix(args.suite)
    expected = json.loads(args.expected.read_text())
    fields = suite_mod.FIELDS

    run_ok(args.mock, out, words, expected, prefix, fields)
    for case, rc, failing, actual in NEGATIVE:
        run_negative(args.mock, out, words, case, rc, failing, actual)
    run_decode_pattern(args.mock, out, words, fields)
    boot = None
    if args.boot_trace is not None:
        boot = run_boot_trace(args.mock, out, args.boot_trace, expected, fields)

    failed = sum(1 for c in results if c["status"] != "pass")
    ok_dir = out / "ok"
    report = {
        "tool": "g17-triangle-client get-params e2e",
        "inputs": {
            "suite_run_py_sha256": sha((args.suite / "run.py").read_bytes()),
            "suite_record": row_id,
            "suite_readme_kmd_sha256_prefix": prefix,
            "identity_words": words_json(words),
            "expected": str(args.expected),
            "expected_sha256": sha(args.expected.read_bytes()),
        },
        "checks": results,
        "artifacts": {
            "committed_record": {
                "params_sha256": sha((ok_dir / "params.bin").read_bytes()) if (ok_dir / "params.bin").exists() else None,
                "identity_sha256": sha((ok_dir / "identity.bin").read_bytes()) if (ok_dir / "identity.bin").exists() else None,
                "receipt": str(ok_dir / "receipt.json"),
            },
            "boot_trace": boot,
        },
        "summary": {"passed": len(results) - failed, "failed": failed},
        "result": "pass" if failed == 0 else "fail",
    }
    (out / "result.json").write_text(json.dumps(report, indent=2) + "\n")
    print(f"get-params e2e: {len(results) - failed} passed, {failed} failed -> {out / 'result.json'}")
    if boot:
        print(f"boot trace {boot['identity_words']['id_version']}: expected params.bin sha256 {boot['params_sha256']}")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
