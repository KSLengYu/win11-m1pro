#!/bin/sh
# SPDX-License-Identifier: MIT
set -eu

DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
DRIVER=$(CDPATH= cd -- "$DIR/.." && pwd)
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

CC=${CC:-cc}
SRCS="
    $DRIVER/AppleNvramAdtCore.c
    $DRIVER/AppleNvramSpiNor.c
    $DRIVER/AppleNvramFormat.c
    $DRIVER/AppleNvramApfs.c
    $DIR/AppleNvramCoreTests.c
"

echo "[1/2] Host tests (plain, -Wall -Wextra -Werror)..."
$CC -std=c11 -O2 -Wall -Wextra -Werror $SRCS -o "$TMP/nvram-tests"
"$TMP/nvram-tests"

echo "[2/2] Host tests (ASan + UBSan)..."
$CC -std=c11 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    $SRCS -o "$TMP/nvram-tests-san"
"$TMP/nvram-tests-san"
