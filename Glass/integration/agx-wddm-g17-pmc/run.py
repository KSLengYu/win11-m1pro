#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build and run the T8142 PMC floor replay; write result.json."""
import argparse
import json
import os
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    out = args.output
    out.mkdir(parents=True, exist_ok=False)
    core = ROOT / "drivers/AppleAgxWddm/core"
    cc = os.environ.get("CC", "clang")
    build = subprocess.run([cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-g",
                            "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined",
                            "-I", str(core), str(HERE / "replay.c"), str(core / "agxw_agx3_pmc.c"),
                            "-o", str(out / "replay")], capture_output=True, text=True)
    (out / "build.log").write_text(build.stdout + build.stderr)
    assert build.returncode == 0, "build failed"
    run = subprocess.run([str(out / "replay")], capture_output=True, text=True)
    (out / "replay.log").write_text(run.stdout + run.stderr)
    last = [l for l in run.stdout.splitlines() if l.startswith("RESULT ")]
    assert run.returncode == 0 and last and last[-1].startswith("RESULT PASS"), "replay failed"
    result = {"result": "passed", "checks": int(last[-1].split()[-1]),
              "receipt": str(out / "result.json")}
    (out / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result))


if __name__ == "__main__":
    main()
