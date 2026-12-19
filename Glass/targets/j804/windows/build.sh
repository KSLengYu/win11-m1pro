#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build and check the explicit J804 Windows profile without touching shared drivers.
#
#   build.sh m6input     m6input.sys + m6input.inf into $OUT_DIR/m6input (default build/j804-windows), SHA256SUMS
#   build.sh test        every host check of this profile (nothing touches J804, nothing is signed)
#   build.sh all         both
set -euo pipefail
profile=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
repo=$(CDPATH= cd -- "$profile/../../.." && pwd)
kind=${1:-all}
output=${OUT_DIR:-$repo/build/j804-windows}

build_m6input() {
 mkdir -p "$output/m6input"
 local out
 out=$(CDPATH= cd -- "$output/m6input" && pwd)
 OUT="$out" sh "$profile/drivers/m6input/tools/build-driver.sh"
 (cd "$out" && shasum -a 256 m6input.sys m6input.inf > SHA256SUMS && cat SHA256SUMS)
}

run_tests() {
 echo "== m6input host tests (drivers/m6input/tools/test.sh)"
 sh "$profile/drivers/m6input/tools/test.sh"
 echo "== kernel-safety rules (tests/check-kernel-safety.py) on m6input"
 python3 -I "$profile/tests/check_profile.py" kernel-safety
 echo "== tools: shell syntax, Python syntax, day-rule self-test"
 python3 -I "$profile/tests/check_profile.py" tools
 echo "== profile hygiene: SPDX headers, no host paths or personal data, no binaries"
 python3 -I "$profile/tests/check_profile.py" hygiene
 echo "== publication-builds.json matches a fresh m6input build"
 local tmp
 tmp=$(mktemp -d)
 OUT="$tmp" sh "$profile/drivers/m6input/tools/build-driver.sh" >/dev/null
 python3 -I "$profile/tests/check_profile.py" builds "$tmp"
 rm -rf "$tmp"
 echo "J804 PROFILE CHECKS PASS"
}

case "$kind" in
 m6input) build_m6input ;;
 test) run_tests ;;
 all) build_m6input; run_tests ;;
 *) echo "Unknown target: $kind (m6input, test, all)" >&2; exit 2 ;;
esac
