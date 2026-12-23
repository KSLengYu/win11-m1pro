#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Write a .reg file that adds a DER certificate to the ROOT and
TrustedPublisher stores of an offline SOFTWARE hive loaded as HKLM\\M6SW.

Value layout (HKLM\\SOFTWARE\\Microsoft\\SystemCertificates\\<store>\\
Certificates\\<SHA-1 thumbprint>, value Blob, REG_BINARY): a sequence of
serialized properties {u32 id, u32 reserved = 1, u32 length, data}; the
certificate itself is property 32 (CERT_CERT_PROP_ID). A blob holding only
that property is the minimal form [?: confirm in the QEMU self-test].
Output is UTF-16LE with BOM, as reg.exe import expects for version 5.00."""
import hashlib
import struct
import sys


def main(der_path: str, out_path: str) -> int:
    der = open(der_path, "rb").read()
    if der[:1] != b"\x30":
        print("not a DER certificate", file=sys.stderr)
        return 2
    thumb = hashlib.sha1(der).hexdigest().upper()
    blob = struct.pack("<III", 32, 1, len(der)) + der
    hexs = ",".join(f"{b:02x}" for b in blob)
    lines = ["Windows Registry Editor Version 5.00", ""]
    for store in ("ROOT", "TrustedPublisher"):
        lines.append(f"[HKEY_LOCAL_MACHINE\\M6SW\\Microsoft\\SystemCertificates\\{store}\\Certificates\\{thumb}]")
        # wrap long hex lines the way regedit does (backslash continuation)
        body, chunk = f'"Blob"=hex:{hexs}', 76
        wrapped = [body[i:i + chunk] for i in range(0, len(body), chunk)]
        lines.append("\\\r\n  ".join(wrapped))
        lines.append("")
    text = "\r\n".join(lines) + "\r\n"
    with open(out_path, "wb") as f:
        f.write(b"\xff\xfe" + text.encode("utf-16le"))
    print(f"{out_path}: thumbprint {thumb}, stores ROOT + TrustedPublisher")
    return 0


if __name__ == "__main__":
    sys.exit(main(*sys.argv[1:3]))
