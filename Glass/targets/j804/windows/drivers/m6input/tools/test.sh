#!/bin/sh
# SPDX-License-Identifier: MIT
# All host tests: m6type (Python unittest), m6in_core (C, ASan/UBSan),
# the driver build + PE checks, the self-test SSDT compile and the image
# script's dry-run self-check.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
mkdir -p out/host
echo "== m6type unit tests"
python3 -I -m unittest discover -s host/tests
echo "== protocol vectors up to date"
./bin/m6type vectors out/host/vectors.json && cmp out/host/vectors.json protocol/vectors.json && echo ok
echo "== m6in_core host tests"
cc -std=c11 -Wall -Wextra -Werror -O1 -fsanitize=address,undefined -Idriver/src \
	driver/src/m6in_core.c driver/tests/test_core.c -o out/host/test_core
out/host/test_core
echo "== driver build (twice, reproducible) + PE checks"
OUT=out/host/b1 tools/build-driver.sh >/dev/null
OUT=out/host/b2 tools/build-driver.sh >/dev/null
cmp out/host/b1/m6input.sys out/host/b2/m6input.sys && echo "ok   reproducible: $(shasum -a 256 out/host/b1/m6input.sys | cut -c1-16)"
tools/check-sys.sh out/host/b1/m6input.sys
echo "== self-test SSDT + QEMU loader (twice, reproducible)"
OUT=out/host/e1 tools/build-efi.sh >/dev/null
OUT=out/host/e2 tools/build-efi.sh >/dev/null
cmp out/host/e1/m6acpild.efi out/host/e2/m6acpild.efi && echo "ok   m6acpild.efi reproducible: $(shasum -a 256 out/host/e1/m6acpild.efi | cut -c1-16)"
echo "== image script self-check (no QEMU, no image access)"
python3 -I image/m6img.py selfcheck
