#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Static validator for the INF-only Aurora Silicon USB BOT compatibility package."""

from __future__ import annotations

import argparse
import json
import pathlib
import re
import sys


class PackageError(ValueError):
    pass


def _normalized_lines(path: pathlib.Path) -> list[str]:
    text = path.read_text(encoding="utf-8-sig")
    return [
        re.sub(r"\s+", "", line.split(";", 1)[0]).casefold()
        for line in text.splitlines()
        if line.split(";", 1)[0].strip()
    ]


def validate(inf: pathlib.Path, cdf: pathlib.Path, package_dir: pathlib.Path) -> dict[str, object]:
    inf_lines = _normalized_lines(inf)
    inf_text = "\n".join(inf_lines)
    required = {
        "arm64 manufacturer": "%manufacturername%=models,ntarm64.10.0...26100",
        "ARM64 models section": "[models.ntarm64.10.0...26100]",
        "exact hardware ID": "%devicedesc%=aurorausbbot_install,usb\\vid_310e&pid_3930",
        "inbox DDInstall": "needs=usbstor_bulk.nt",
        "inbox hardware section": "needs=usbstor_bulk.nt.hw",
        "inbox service section": "needs=usbstor_bulk.nt.services",
        "inbox INF include": "include=usbstor.inf",
        "catalog": "catalogfile=aurorausbbot.cat",
        "PnP lockdown": "pnplockdown=1",
    }
    missing = [name for name, line in required.items() if line not in inf_lines]
    if missing:
        raise PackageError("missing required INF constraints: " + ", ".join(missing))
    if inf_lines.count("include=usbstor.inf") != 3:
        raise PackageError("each DDInstall/HW/Services section must include usbstor.inf")
    model_sections = [line for line in inf_lines if line.startswith("[models")]
    if model_sections != ["[models.ntarm64.10.0...26100]"]:
        raise PackageError(
            "package must expose exactly one ARM64 models section: "
            + repr(model_sections)
        )

    forbidden_patterns = {
        "architecture template token": r"\$arch\$",
        "protocol-compatible match": r"prot_50|class_08|subclass_06",
        "shipped driver binary": r"\.sys(?:\b|\s|$)",
        "private service": r"addservice=|servicebinary=",
        "private file copy": r"copyfiles=|sourcedisksfiles",
        "filter installation": r"upperfilters|lowerfilters",
    }
    violations = [
        name
        for name, pattern in forbidden_patterns.items()
        if re.search(pattern, inf_text, flags=re.IGNORECASE)
    ]
    if violations:
        raise PackageError("forbidden INF content: " + ", ".join(violations))

    model_lines = [line for line in inf_lines if "usb\\vid_" in line]
    if model_lines != [required["exact hardware ID"]]:
        raise PackageError(f"package must contain exactly one USB model: {model_lines}")

    cdf_lines = _normalized_lines(cdf)
    if "catattr1=0x10010001:osattr:2:10.0_arm64" not in cdf_lines:
        raise PackageError("catalog OS attribute must be ARM64-only")
    catalog_files_index = cdf_lines.index("[catalogfiles]")
    catalog_members = cdf_lines[catalog_files_index + 1 :]
    if catalog_members != ["<hash>aurorausbbot.inf=aurorausbbot.inf"]:
        raise PackageError(
            "catalog must hash only AuroraUsbBot.inf, got " + repr(catalog_members)
        )

    forbidden_suffixes = {".sys", ".dll", ".exe", ".efi"}
    binary_payloads = sorted(
        str(path.relative_to(package_dir))
        for path in package_dir.rglob("*")
        if path.is_file() and path.suffix.casefold() in forbidden_suffixes
    )
    if binary_payloads:
        raise PackageError("binary payloads are forbidden: " + ", ".join(binary_payloads))

    return {
        "gate": "pass",
        "architecture": "ARM64",
        "hardware_ids": ["USB\\VID_310E&PID_3930"],
        "function_driver": "inbox USBSTOR via USBSTOR_BULK",
        "binary_payloads": binary_payloads,
        "catalog_members": ["AuroraUsbBot.inf"],
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--inf", type=pathlib.Path, required=True)
    parser.add_argument("--cdf", type=pathlib.Path, required=True)
    parser.add_argument("--package-dir", type=pathlib.Path, required=True)
    parser.add_argument("--json", action="store_true")
    arguments = parser.parse_args()
    try:
        result = validate(arguments.inf, arguments.cdf, arguments.package_dir)
    except (OSError, PackageError, ValueError) as error:
        print(f"Aurora Silicon USB BOT package gate: FAIL: {error}", file=sys.stderr)
        return 1
    if arguments.json:
        print(json.dumps(result, indent=2, sort_keys=True))
    else:
        print(
            "Aurora Silicon USB BOT package gate: PASS exact-ID ARM64 INF-only package"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
