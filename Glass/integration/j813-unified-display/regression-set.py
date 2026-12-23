#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The unified (AURA8171) driver's offline regression set: every workflow that gates a build of this branch.

usage: regression-set.py <prefix> [name ...]
Writes build/<prefix>/<name>/ (+ .stdout) and build/<prefix>/regression.json in this checkout, and EXITS NON-ZERO
unless every workflow passed its gate. A gate is read from the exit status AND regression.json: a workflow passes
when it exited 0 with PASS (or, for one with a named expected failure, its baseline holds) AND it ran at least one
case or check; a workflow that ran nothing fails the run (coordinator's ruling, 2026-11-18;
regression-set-selftest.py shows the runner failing). Offline only:
compiles and runs models (and the paging workflow's bare-metal replay under qemu); touches nothing outside build/.

The set:
- 26 workflows gated 0240a50, tonight's armed start (build/stageE/final-0240a50/regression.json in the takeover
  worktree). That runner was a scratch file. This is the same list, the same commands and the same counts.
- 27 from producer step S1: agx-wddm-g17-paging joins (coordinator's ruling, 2026-11-17). Proof (i) (a standard
  primary's pages never mapped zero-copy) is proven by reading the source; not yet pinned by any case. Its first case,
  C1.14, will live there, and a case a step adds must gate that step's build.
  It gates on its recorded baseline, not on PASS (EXPECTED_FAILURES below; ruling (b), 2026-11-18).
- 28 from producer step S1: the driver's own host gate, drivers/AppleAgxWddm/tests/run-host-tests.sh (dead since
  df52231, repaired on codex/j813-harness-repair, merged at 54508f7). It writes result.json with 66 cases (33 plain
  suites, 31 sanitizer runs, 2 kernel-safety checks) and exits non-zero on any failure, on zero suites, or when its
  named m1n1 input commit is missing. Baselines (recorded by the repair worker): PASS 66 of 66 at 0240a50's driver
  source, at 283bf55 and at bfe7212.
- Cumulative from S1 on: every step's new cases are in the set too (S1's in j813-present-recopy and in the S1 entry
  below).
- 29 on codex/j813-r1-fast (0.20.3.0, design A0): integration/j813-display-record-flush joins (harness entry H-U3).
External inputs, read only: the Mu tree (mu-unified) and the Mesa tree (ownership), as for 0240a50; the asahi
workspace's pinned WDK/SDK headers (g17-paging).
"""
import concurrent.futures as cf
import json
import subprocess
import sys
import time
from pathlib import Path

W = Path(__file__).resolve().parents[2]
I = W / "integration"
MU = "/path/to/aurora-silicon/j813-worktrees/j813-mu-unified"
MESA = "/path/to/worktree/j813-g17-windows"
ASAHI = "/path/to/aurora-silicon/asahi-workspace"
M1N1 = "/path/to/aurora-silicon/m1n1"  # the host gate's named input commit lives here (read only)


def flows(o):
    return {
        "native": ["python3", I / "j813-unified-display/build.py", "--out", o / "native"],
        "mu-unified": ["python3", I / "j813-unified-display/run.py", "--mu", MU, "--out", o / "mu-unified"],
        "transaction": ["python3", I / "j813-unified-display/transaction-run.py", "--out", o / "transaction"],
        "waits": ["python3", I / "j813-unified-display/waits-run.py", "--out", o / "waits"],
        "standard": ["python3", I / "j813-primary-ownership/run-standard.py", "--out", o / "standard"],
        "ownership": ["python3", I / "j813-primary-ownership/run.py", "--mesa", MESA, "--out", o / "ownership"],
        "provisioning": ["python3", I / "j813-primary-ownership/run-provision.py", "--out", o / "provisioning"],
        "embedded-owner": ["python3", I / "j813-embedded-owner/run.py", "--out", o / "embedded-owner"],
        "quiesce": ["python3", I / "j813-embedded-owner/quiesce-run.py", o / "quiesce"],
        "scanout-verify": ["python3", I / "j813-primary-scanout/verify.py", "--out", o / "scanout-verify", "--mutations"],
        "first-compute": ["python3", I / "agx-wddm-g17-first-compute/run.py", "--output", o / "first-compute", "--no-mutants"],
        "g17-boot": ["python3", I / "agx-wddm-g17-boot/run.py", "--output", o / "g17-boot"],
        "g17-render-start": ["python3", I / "agx-wddm-g17-render-start/run.py", "--output", o / "g17-render-start"],
        "g17-compute-km": ["python3", I / "agx-wddm-g17-compute-km/run.py", "--output", o / "g17-compute-km", "--no-mutants"],
        "g17-ring": ["python3", I / "agx-wddm-g17-ring/run.py", "--output", o / "g17-ring", "--no-mutants"],
        "g17-target-lifecycle": ["python3", I / "agx-wddm-g17-target-lifecycle/run.py", "--output", o / "g17-target-lifecycle", "--mutants"],
        "g17-job": ["python3", I / "agx-wddm-g17-job/run.py", "--output", o / "g17-job"],
        "g17-refusal": ["python3", I / "agx-wddm-g17-refusal/run.py", "--output", o / "g17-refusal"],
        "standard-scanout": ["python3", I / "j813-primary-ownership/run-standard-scanout.py", "--out", o / "standard-scanout"],
        "full-start": ["python3", I / "j813-unified-display/full-start-run.py", "--out", o / "full-start"],
        "no-producer": ["python3", I / "j813-no-producer/run-no-producer.py", "--out", o / "no-producer"],
        "power": ["python3", I / "j813-unified-power/run.py", "--out", o / "power"],
        "cadence": ["python3", I / "j813-unified-display/cadence-run.py", "--out", o / "cadence"],
        "vidpn-shape": ["python3", I / "j813-unified-display/vidpn-shape-run.py", "--out", o / "vidpn-shape"],
        "present-recopy": ["python3", I / "j813-present-recopy/run-present-recopy.py", "--out", o / "present-recopy"],
        "ram-overlap": ["python3", I / "j813-unified-display/ram-overlap-run.py", "--out", o / "ram-overlap"],
        # 27th, from producer S1 (see the docstring).
        "g17-paging": ["python3", I / "agx-wddm-g17-paging/run.py", "--output", o / "g17-paging", "--workspace", ASAHI],
        # 28th, from producer S1: the driver's own host gate (66 cases: 33 plain suites, 31 sanitizer runs and
        # 2 kernel-safety checks),
        # repaired on codex/j813-harness-repair and merged (9e7978a).
        "agxw-host": ["sh", W / "drivers/AppleAgxWddm/tests/run-host-tests.sh", "--out", o / "agxw-host", "--m1n1-git", M1N1],
        # 29th, from 0.20.3.0 (design A0, harness entry H-U3): the J813 owner's record writes and their key flushes
        # (AppleDisplayDirectSessionPlatform.c), which no other workflow reaches.
        "record-flush": ["python3", I / "j813-display-record-flush/run.py", "--out", o / "record-flush"],
    }


# A named expected failure: a workflow that gates on "no change against its recorded baseline" instead of PASS
# (coordinator's ruling (b), 2026-11-18). It is not a skipped case: the workflow runs whole, and the gate holds only
# if exactly this case fails, with exactly these failure lines, every other case passes, and every trap self-test
# failed loudly. Any other failure, or this case failing in another way, is a stop.
EXPECTED_FAILURES = {
    "g17-paging": {
        "case": "compute_routing_through_the_miniport",
        "reason": "949b637 (2026-11-10, cold compute ownership and lazy graphics) replaced, on purpose, the refusal "
                  "of a compute before any render (F71) that this case asserts; it stays failing as a marker. "
                  "Baseline at 0240a50's driver source with the repaired harness (bfcddf6): 58 cases, 57 pass. "
                  "Re-pinned after call 1 got a valid v5 private (a1906d6): the same five lines, 58 cases, 1114 "
                  "checks, result.json sha256 a4ddb135c4717b003a23d2f5472ac52cd8e232fa23f41283f31d4e00f9a90d5b "
                  "(call 1 stops at the cold-compute job open, VM_NOT_PUBLISHED, before the private is read). "
                  "Re-pinned on codex/j813-r1-fast for 0.20.3.0's QueryAdapterInfo cases (H-U2's "
                  "qai_harness_reach, U2b's 4, U2c's 3, U2a's 3: 11 new, all passing at 1460b47): 69 cases, the "
                  "same five lines.",
        "baseline_cases": 69,
        "fail_lines": [
            "FAIL compute_routing_through_the_miniport: a compute before any render: STATUS_NOT_SUPPORTED (F71)",
            "FAIL compute_routing_through_the_miniport: journal: SUBMIT / COMPUTE_NO_RENDER naming the fence",
            "FAIL compute_routing_through_the_miniport: journal: its REFUSAL line (step 15, job check, persisted, "
            "status 0x7000) (F77)",
            "FAIL compute_routing_through_the_miniport: AgxwRefusalCount = 2: the two compute refusals, not the "
            "type or render framing ones",
            "FAIL compute_routing_through_the_miniport: AgxwRefusalRecord: the compute before render (job_check "
            "6, step 15, status 0x7000, fence, stream base, 136 bytes received)",
        ],
    },
}


def baseline_gate(name, d):
    """The expected-failure gate: (holds, why)."""
    x = EXPECTED_FAILURES[name]
    try:
        j = json.loads((d / "result.json").read_text())
    except Exception as e:
        return False, "no result.json: %s" % e
    cases = j.get("cases") or []
    failed = sorted(c["case"] for c in cases if c.get("verdict") != "PASS")
    if j.get("error"):
        return False, "error: %s" % j["error"]
    if len(cases) < x["baseline_cases"]:
        return False, "%d cases, fewer than the baseline's %d" % (len(cases), x["baseline_cases"])
    if failed != [x["case"]]:
        return False, "failed cases %s, expected exactly [%s]" % (failed, x["case"])
    if sorted(j.get("failures") or []) != sorted(x["fail_lines"]):
        return False, "the expected case fails differently: %s" % (j.get("failures"),)
    traps = j.get("trap_selftests") or []
    if not traps or not all(t.get("failed_loudly") for t in traps):
        return False, "trap self-tests: %s" % (traps,)
    return True, "baseline: %d cases, only %s fails, as recorded" % (len(cases), x["case"])


def counts(d):
    for fn in ("result.json", "summary.json"):
        p = d / fn
        if p.exists():
            try:
                j = json.loads(p.read_text())
            except Exception as e:
                return {"parse_error": str(e)}
            out = {"result": j.get("result")}
            if "cases_passing_on_code" in j:  # present-recopy
                out["cases"] = len(j["cases_passing_on_code"])
                out["fail_on_base"] = len(j.get("cases_failing_on_base", []))
                out["fail_before_ruling8"] = len(j.get("cases_failing_before_ruling8", []))
                mu = (j.get("runs") or {}).get("mutants") or []
                out["mutants"] = len(mu)
                out["mutants_killed"] = sum(1 for m in mu if (m.get("killed") if isinstance(m, dict) else m))
            for k in ("checks", "cases", "mutants", "mutations", "primary_cases", "input_count", "binaries"):
                v = j.get(k)
                if isinstance(v, (list, dict)):
                    out[k] = len(v)
                    if k == "binaries":
                        out["sys_sha256"] = v.get("AppleAgxWddm.sys", {}).get("sha256")
                elif v is not None:
                    out[k] = v
            return out
    return {"result": None}


def work_count(d):
    """How much a workflow ran: its cases, else its checks (cases may be a word such as "all"), else the counts the
    older workflows report (scanout-verify's primary cases, the native build's inputs, present-recopy's cases passing
    on the code, embedded-owner's nested workflow checks, no-producer's case checks). 0 means it ran nothing."""
    for fn in ("result.json", "summary.json"):
        p = d / fn
        if not p.exists():
            continue
        try:
            j = json.loads(p.read_text())
        except Exception:
            return 0
        for k in ("cases", "checks", "primary_cases", "input_count", "cases_passing_on_code"):
            v = j.get(k)
            n = len(v) if isinstance(v, (list, dict)) else v if isinstance(v, int) else 0
            if n > 0:
                return n
        nested = j.get("workflow")
        if isinstance(nested, dict) and isinstance(nested.get("checks"), int) and nested["checks"] > 0:
            return nested["checks"]
        cc = j.get("case_checks")
        if isinstance(cc, dict) and sum(v for v in cc.values() if isinstance(v, int)) > 0:
            return sum(v for v in cc.values() if isinstance(v, int))
        return 0
    return 0


def gate(c):
    """A workflow passes its gate: its expected-failure baseline holds, or it exited 0 with PASS; and it ran work."""
    if c.get("work", 0) <= 0:
        return False
    if c.get("gate") == "baseline":
        return bool(c.get("gate_holds"))
    return c["returncode"] == 0 and str(c.get("result")).upper() in ("PASS", "PASSED")


def run(name, cmd, out):
    t = time.time()
    with open(out / (name + ".stdout"), "wb") as f:
        rc = subprocess.run([str(c) for c in cmd], cwd=W, stdout=f, stderr=subprocess.STDOUT).returncode
    c = counts(out / name)
    c.update(returncode=rc, seconds=round(time.time() - t, 1), work=work_count(out / name))
    if name in EXPECTED_FAILURES:
        holds, why = baseline_gate(name, out / name)
        c.update(gate="baseline", gate_holds=holds, gate_detail=why,
                 expected_failure=EXPECTED_FAILURES[name]["case"])
    return name, c


def main():
    prefix = sys.argv[1]
    out = W / "build" / prefix
    out.mkdir(parents=True, exist_ok=True)
    table = flows(out)
    names = sys.argv[2:] or list(table)
    commit = subprocess.run(["git", "-C", str(W), "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()
    clean = not subprocess.run(["git", "-C", str(W), "status", "--porcelain"], capture_output=True,
                               text=True).stdout.strip()
    results = {}
    with cf.ThreadPoolExecutor(max_workers=4) as ex:
        for name, c in ex.map(lambda n: run(n, table[n], out), names):
            results[name] = c
    for c in results.values():
        c["gate_passed"] = gate(c)
    ok = sum(1 for c in results.values() if c["gate_passed"])
    summary = {"prefix": prefix, "commit": commit, "tree_clean_at_start": clean, "workflows": len(results),
               "passing": ok, "results": results}
    (out / "regression.json").write_text(json.dumps(summary, indent=1) + "\n")
    for n, c in results.items():
        print(n, json.dumps(c))
    print(f"REGRESSION {ok}/{len(results)} pass -> {out / 'regression.json'}")
    # The gate is read from this exit status AND regression.json: non-zero unless every workflow passed its gate.
    return 0 if results and ok == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
