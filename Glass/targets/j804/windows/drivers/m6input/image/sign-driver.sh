#!/bin/sh
# SPDX-License-Identifier: MIT
# Test-sign m6input.sys with osslsigncode (embedded Authenticode, SHA-256)
# and assemble the package directory m6img.py stages: out/pkg/
#   m6input.sys (signed), m6input.inf, and with --cert-reg also
#   m6input-cert.reg (the certificate's public part for the offline
#   SOFTWARE hive: ROOT + TrustedPublisher; only if test mode refuses a
#   self-signed chain).
# Usage: image/sign-driver.sh [--cert-reg] [CERTDIR]
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
CERTREG=0
if [ "${1:-}" = "--cert-reg" ]; then CERTREG=1; shift; fi
DIR=${1:-${M6_TESTSIGN_DIR:-"$HOME/.local/share/m6input-testsign"}}
SRC=${SRC:-$ROOT/out/driver}
PKG=${PKG:-$ROOT/out/pkg}
[ -f "$DIR/key.pem" ] && [ -f "$DIR/cert.pem" ] || { echo "no test certificate in $DIR (image/make-testcert.sh)" >&2; exit 2; }
[ -f "$SRC/m6input.sys" ] || { echo "no $SRC/m6input.sys (tools/build-driver.sh)" >&2; exit 2; }
mkdir -p "$PKG"
rm -f "$PKG/m6input.sys"
osslsigncode sign -certs "$DIR/cert.pem" -key "$DIR/key.pem" -h sha256 \
	-n "m6input (test)" -in "$SRC/m6input.sys" -out "$PKG/m6input.sys"
# The Authenticode hash skips the CheckSum field: refresh it after signing.
python3 -I "$ROOT/tools/pe_checksum.py" --fix "$PKG/m6input.sys"
python3 -I "$ROOT/tools/pe_checksum.py" "$PKG/m6input.sys"
osslsigncode verify -CAfile "$DIR/cert.pem" -in "$PKG/m6input.sys" | grep -E "Signature verification|Message digest|Calculated" || true
cp "$ROOT/driver/m6input.inf" "$PKG/m6input.inf"
if [ "$CERTREG" = 1 ]; then
	python3 -I "$ROOT/image/certreg.py" "$DIR/cert.der" "$PKG/m6input-cert.reg"
else
	rm -f "$PKG/m6input-cert.reg"
fi
ls -l "$PKG"
shasum -a 256 "$PKG"/*
