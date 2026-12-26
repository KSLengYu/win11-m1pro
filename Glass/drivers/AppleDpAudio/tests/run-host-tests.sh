#!/bin/sh
# SPDX-License-Identifier: MIT

set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
out=$(mktemp -d "${TMPDIR:-/tmp}/apple-dpaudio-tests.XXXXXX")
trap 'rm -rf "$out"' EXIT HUP INT TERM

build_and_run() {
    compiler=$1
    name=$2
    shift 2

    "$compiler" -std=c11 -Wall -Wextra -Wpedantic -Wconversion -Werror \
        "$@" \
        "$root/../AppleSio/AppleSioCore.c" \
        "$root/AppleDpAudioCore.c" \
        "$root/tests/AppleDpAudioCoreTests.c" \
        -o "$out/$name"
    "$out/$name"
}

compiler=${CC:-cc}
build_and_run "$compiler" dpaudio-core

if command -v clang >/dev/null 2>&1; then
    build_and_run clang dpaudio-core-sanitize -fsanitize=address,undefined
fi
