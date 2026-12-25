#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
CC=${CC:-cc}

echo "[1/2] Host tests (plain, -Wall -Wextra -Werror)..."
$CC -std=c11 -O2 -Wall -Wextra -Werror "$DIR/aurora-auto-light-tests.c" -lm -o "$TMP/al-tests"
"$TMP/al-tests"

echo "[2/2] Host tests (ASan + UBSan)..."
$CC -std=c11 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    "$DIR/aurora-auto-light-tests.c" -lm -o "$TMP/al-tests-san"
"$TMP/al-tests-san"
