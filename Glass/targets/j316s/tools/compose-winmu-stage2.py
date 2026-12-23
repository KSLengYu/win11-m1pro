#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Compose a standalone Windows ESP Stage 2 image (winmu=) for J316s cold boot."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys

STAGE1_MAGIC = b"AURORA-S1-CFG01\0"
UUID_RE = re.compile(r"[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}\Z")


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def valid_fat_path(path: str) -> bool:
    return (
        bool(path)
        and all(0x20 <= ord(c) < 0x7f and c not in ";\\" for c in path)
        and all(part not in ("", ".", "..") for part in path.split("/"))
    )


def compose_winmu(
    aura_stage2: Path,
    esp_partuuid: str,
    mu_path: str,
    *,
    tso: bool = True,
    winsleep: bool = False,
    winhib: bool = False,
) -> tuple[bytes, dict]:
    if not UUID_RE.fullmatch(esp_partuuid):
        raise ValueError("esp-partuuid must be canonical lowercase 8-4-4-4-12 hex")
    if not valid_fat_path(mu_path):
        raise ValueError("mu-path must be a relative FAT-root path using forward slashes")

    image = aura_stage2.read_bytes()
    if not image.endswith(b"STACKBOT"):
        raise ValueError(f"{aura_stage2}: image does not end with STACKBOT")
    if STAGE1_MAGIC in image:
        raise ValueError(f"{aura_stage2}: contains Stage 1 config block; use an ESP_STAGE2=1 image")

    var_lines = [f"winmu={esp_partuuid};{mu_path}"]
    if tso:
        var_lines.append("tso=1")
    if winsleep:
        var_lines.append("winsleep=1")
    if winhib:
        var_lines.append("winhib=1")
    variables = ("\n".join(var_lines) + "\n").encode("ascii")

    output = image + variables
    receipt = {
        "schema": "aurora.winmu.stage2.v1",
        "target": "j316s",
        "base_image": {
            "name": aura_stage2.name,
            "size": len(image),
            "sha256": digest(image),
        },
        "variables": var_lines,
        "variables_sha256": digest(variables),
        "output": {
            "size": len(output),
            "sha256": digest(output),
        },
    }
    return output, receipt


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--aura-stage2", type=Path, required=True,
                        help="Bare WINDOWS=1 CHAINLOADING=1 ESP_STAGE2=1 aura.bin")
    parser.add_argument("--esp-partuuid", required=True,
                        help="Lowercase GPT PARTUUID of the ESP holding Stage 2 and Mu FD")
    parser.add_argument("--mu-path", default="EFI/Aurora/MACBOOKPRO16LATE2021_EFI.fd",
                        help="Relative path to Mu FD on the ESP (forward slashes)")
    parser.add_argument("--no-tso", action="store_true", help="Omit tso=1")
    parser.add_argument("--winsleep", action="store_true", help="Append winsleep=1 (S0ix)")
    parser.add_argument("--winhib", action="store_true", help="Append winhib=1 (S4 hibernate)")
    parser.add_argument("--output", type=Path, required=True,
                        help="Output composed stage2.bin path (refuses overwrite)")
    parser.add_argument("--fill-stage1", type=Path,
                        help="Optional generic aura-stage1.bin to patch with ESP PARTUUID")
    parser.add_argument("--stage1-out", type=Path,
                        help="Output path for filled Stage 1 image (required with --fill-stage1)")
    parser.add_argument("--stage2-path", default="aurora/stage2.bin",
                        help="ESP path Stage 1 loads when --fill-stage1 is used")
    parser.add_argument("--window-ms", type=int, default=3000,
                        help="USB proxy recovery window in ms for Stage 1 (default: 3000)")
    args = parser.parse_args()

    if bool(args.fill_stage1) != bool(args.stage1_out):
        parser.error("--fill-stage1 and --stage1-out must be supplied together")

    output, receipt = compose_winmu(
        args.aura_stage2,
        args.esp_partuuid,
        args.mu_path,
        tso=not args.no_tso,
        winsleep=args.winsleep,
        winhib=args.winhib,
    )

    receipt_path = args.output.with_suffix(args.output.suffix + ".json")
    if args.output.exists() or receipt_path.exists():
        raise SystemExit(f"Refusing to overwrite {args.output} or {receipt_path}")

    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("xb") as f:
        f.write(output)
    with receipt_path.open("x", encoding="utf-8") as f:
        json.dump(receipt, f, indent=2)
        f.write("\n")

    print(f"stage2: {args.output} ({receipt['output']['size']} B, sha256 {receipt['output']['sha256']})")
    print(f"receipt: {receipt_path}")

    if args.fill_stage1:
        fill_tool = Path(__file__).resolve().parents[4] / "aura" / "tools" / "fill_stage1_config.py"
        if not fill_tool.is_file():
            raise SystemExit(f"Cannot locate {fill_tool}")
        cmd = [
            sys.executable,
            str(fill_tool),
            "--input", str(args.fill_stage1),
            "--output", str(args.stage1_out),
            "--esp-partuuid", args.esp_partuuid,
            "--stage2-path", args.stage2_path,
            "--window-ms", str(args.window_ms),
        ]
        subprocess.run(cmd, check=True)


if __name__ == "__main__":
    main()
