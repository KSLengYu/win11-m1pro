#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu

dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
out=$(mktemp -d "${TMPDIR:-/tmp}/apple-ane-h13-tests.XXXXXX")
trap 'rm -rf "$out"' EXIT

cc -std=c11 -Wall -Wextra -Werror \
    "$dir/../AppleAneH13Core.c" "$dir/AppleAneH13CoreTests.c" \
    -o "$out/ane-h13-tests"
"$out/ane-h13-tests"

cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$dir/../AppleAneH13Core.c" "$dir/AppleAneH13CoreTests.c" \
    -o "$out/ane-h13-tests-asan"
"$out/ane-h13-tests-asan"
