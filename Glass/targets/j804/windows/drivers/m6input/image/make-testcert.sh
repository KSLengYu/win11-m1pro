#!/bin/sh
# SPDX-License-Identifier: MIT
# Make the m6input test-signing certificate (self-signed, code signing EKU)
# in a PRIVATE directory outside this repository. Default:
#   $M6_TESTSIGN_DIR, else ~/.local/share/m6input-testsign/ (key.pem, cert.pem, cert.der)
# Refuses to overwrite an existing key or to write inside the repo.
# The key never goes into a repository or the Windows image; only the
# certificate's public part may be imported into the offline image
# (sign-driver.sh --cert-reg).
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
DIR=${1:-${M6_TESTSIGN_DIR:-"$HOME/.local/share/m6input-testsign"}}
# Refuse anything inside this repository (the enclosing git tree, else this driver directory).
ROOT=$(git -C "$ROOT" rev-parse --show-toplevel 2>/dev/null || echo "$ROOT")
case "$(cd "$(dirname "$DIR")" 2>/dev/null && pwd)/" in
"$ROOT"/*) echo "refusing: $DIR is inside the repository" >&2; exit 2;;
esac
[ -e "$DIR/key.pem" ] && { echo "refusing: $DIR/key.pem exists" >&2; exit 2; }
mkdir -p "$DIR"
chmod 700 "$DIR"
umask 077
openssl req -x509 -newkey rsa:3072 -sha256 -days 3650 -nodes \
	-keyout "$DIR/key.pem" -out "$DIR/cert.pem" \
	-subj "/CN=m6input test signing (not trusted)" \
	-addext "basicConstraints=critical,CA:FALSE" \
	-addext "keyUsage=critical,digitalSignature" \
	-addext "extendedKeyUsage=codeSigning"
openssl x509 -in "$DIR/cert.pem" -outform DER -out "$DIR/cert.der"
openssl x509 -in "$DIR/cert.pem" -noout -subject -fingerprint -sha1
echo "test-signing certificate in $DIR (private; never commit)"
