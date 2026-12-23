#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The regression runner must be able to fail (coordinator's ruling, 2026-11-18).

usage: regression-set-selftest.py --out DIR      (DIR must not exist)

Runs regression-set.py's own main() over three synthetic sets of stand-in workflows (small python commands that
write a result.json), never over the real set, and checks the runner's EXIT STATUS:
- a set with one failing workflow (result FAIL, exit 1) beside a passing one: the runner must exit non-zero;
- a set with a workflow that passes but reports ZERO cases and zero checks: the runner must exit non-zero;
- a set where every workflow passes with work done: the runner must exit 0.
The real set at the branch head exiting 0 is shown by the regression run itself (its exit status is recorded beside
regression.json). Writes DIR/selftest.json; exits non-zero if any expectation fails. Offline; touches only DIR.
"""
import argparse
import importlib.util
import json
import sys
from pathlib import Path

H = Path(__file__).resolve().parent


def stand_in(o, name, result, rc, cases):
    """A stand-in workflow: writes o/name/result.json and exits rc."""
    body = ("import json,pathlib,sys;d=pathlib.Path(sys.argv[1]);d.mkdir(parents=True);"
            "(d/'result.json').write_text(json.dumps({'result':%r,'cases':%d,'checks':%d}));sys.exit(%d)"
            % (result, cases, cases, rc))
    return ["python3", "-c", body, o / name]


SETS = {
    "one-failing-workflow": (lambda o: {"passes": stand_in(o, "passes", "PASS", 0, 3),
                                        "fails": stand_in(o, "fails", "FAIL", 1, 3)}, "nonzero"),
    "zero-case-workflow": (lambda o: {"passes": stand_in(o, "passes", "PASS", 0, 3),
                                      "empty": stand_in(o, "empty", "PASS", 0, 0)}, "nonzero"),
    "all-passing": (lambda o: {"a": stand_in(o, "a", "PASS", 0, 3), "b": stand_in(o, "b", "PASS", 0, 1)}, "zero"),
}


def run_set(mod, prefix, table_fn):
    """regression-set.main() over a stand-in table; returns the exit status it ends with."""
    mod.flows = table_fn
    saved = sys.argv
    sys.argv = ["regression-set.py", prefix]
    try:
        rv = mod.main()
        return 0 if rv is None else int(rv)
    except SystemExit as e:
        return e.code if isinstance(e.code, int) else (0 if e.code is None else 1)
    finally:
        sys.argv = saved


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", type=Path, required=True)
    a = ap.parse_args()
    out = a.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    spec = importlib.util.spec_from_file_location("regression_set", H / "regression-set.py")
    results, ok = {}, True
    for name, (table_fn, want) in SETS.items():
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        mod.W = out / name  # the runner writes build/<prefix> under W: keep it inside DIR
        (mod.W / "build").mkdir(parents=True)
        status = run_set(mod, "set", table_fn)
        good = (status != 0) if want == "nonzero" else (status == 0)
        results[name] = {"exit_status": status, "expected": want, "as_required": good}
        ok = ok and good
        print(("PASS " if good else "FAIL ") + "%s: runner exit status %s, required %s" % (name, status, want))
    (out / "selftest.json").write_text(json.dumps({"result": "PASS" if ok else "FAIL", "cases": len(SETS),
                                                   "sets": results}, indent=1) + "\n")
    print("SELFTEST", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
