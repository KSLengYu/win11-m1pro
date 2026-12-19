#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compare cen_pcie_cycle with the pinned, hardware-proven Linux J813 port cycle.

The Linux file is read from the given kernel tree at the pinned commit (not
its working copy), built against tests/e2e/linux-shim, and run on the same
register model as the Windows core. Both must issue the same ordered PORT,
PHY and GPIO writes, with all indicators settled and with the PORT+0x804
bit 2 behaviour observed on J813.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
REPO = Path(__file__).resolve().parents[2]
PIN = "78828af3d92757f15a2fae3eeac3ed1e31d17970"
LINUX_FILE = "drivers/net/wireless/apple/centauri/centauri_port.c"
MODES = ("settled", "hw-observed")
FILES = ("drivers/AppleCentauriCommon/CentauriPcieCore.c", "drivers/AppleCentauriCommon/CentauriPcieCore.h",
         "tests/e2e/centauri-pcie-model.h", "tests/e2e/centauri-port-trace.c", "tests/e2e/centauri-port-trace.py",
         "tests/e2e/linux-shim/kshim.h", "tests/e2e/linux-shim/centauri.h",
         *(f"tests/e2e/linux-shim/linux/{h}.h" for h in ("delay", "io", "iopoll", "of", "pci")))
def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()
def compile_step(out, label, command):
    process = subprocess.run(command, capture_output=True, text=True)
    (out / (label + ".log")).write_text(json.dumps(command) + "\n" + process.stdout + process.stderr)
    process.check_returncode()
def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--linux-tree", type=Path, required=True, help=f"kernel tree containing {PIN}")
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    source = out / "source"
    for name in FILES:
        target = source / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(REPO / name, target)
    linux = out / "linux" / Path(LINUX_FILE).name
    linux.parent.mkdir(parents=True)
    linux.write_bytes(subprocess.run(["git", "-C", str(args.linux_tree), "show", f"{PIN}:{LINUX_FILE}"],
                                     capture_output=True, check=True).stdout)
    cc = os.environ.get("CC", "clang")
    sanitize = ["-fsanitize=address,undefined", "-g"]
    shim = source / "tests/e2e/linux-shim"
    linux_obj = out / "centauri_port.o"
    compile_step(out, "compile-linux", [cc, "-std=gnu17", "-Wall", *sanitize, "-I" + str(shim),
                                        "-c", str(linux), "-o", str(linux_obj)])
    binary = out / "port-trace"
    compile_step(out, "compile-core", [cc, "-std=c17", "-Wall", "-Wextra", "-Werror", *sanitize,
                                       "-I" + str(source / "drivers/AppleCentauriCommon"),
                                       "-I" + str(source / "tests/e2e"),
                                       str(source / "drivers/AppleCentauriCommon/CentauriPcieCore.c"),
                                       str(source / "tests/e2e/centauri-port-trace.c"), str(linux_obj),
                                       "-o", str(binary)])
    results = []
    for mode in MODES:
        process = subprocess.run([str(binary), mode], capture_output=True, text=True)
        trace = out / (mode + ".jsonl")
        trace.write_text(process.stdout)
        (out / (mode + ".stderr")).write_text(process.stderr)
        if process.returncode or process.stderr:
            raise RuntimeError(f"{mode}: exit {process.returncode}: {process.stderr.strip()}")
        result = json.loads(process.stdout.splitlines()[-1])
        if result.get("result") != "passed" or result.get("mode") != mode or result["compared_writes"] < 300:
            raise RuntimeError("invalid result for " + mode)
        if "PME ack=1 L2=1" not in result["linux_log"] or "LTSSM=0x11" not in result["linux_log"]:
            raise RuntimeError(mode + ": Linux log differs from the J813 hardware run")
        result["trace_sha256"] = sha(trace)
        results.append(result)
    report = {"result": "passed", "hardware_accessed": False, "hardware_qualified": False,
              "scope": "Windows cen_pcie_cycle vs pinned Linux centauri_j813_port_cycle on one register model",
              "linux": {"tree": str(args.linux_tree), "commit": PIN, "file": LINUX_FILE, "sha256": sha(linux)},
              "sources": {name: sha(source / name) for name in FILES}, "binary_sha256": sha(binary),
              "modes": results}
    (out / "port-trace-result.json").write_text(json.dumps(report, indent=2) + "\n")
    print(f"PASS: {len(MODES)} modes, {results[0]['compared_writes']} ordered hardware writes match Linux "
          f"{PIN[:8]}; {out / 'port-trace-result.json'}")
if __name__ == "__main__":
    main()
