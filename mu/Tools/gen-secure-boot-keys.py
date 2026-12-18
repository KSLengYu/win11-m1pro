#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Deterministic UEFI Secure Boot EFI_SIGNATURE_LIST C array generator.

Builds Silicon/Apple/AppleSiliconPkg/Library/AppleSecureBootKeyStoreLib/AppleSecureBootKeysData.c
directly from DER-encoded X.509 certificates (Aurora PK + official Microsoft 2011/2023 UEFI CAs).
"""

from __future__ import annotations

import argparse
import hashlib
import struct
import sys
from pathlib import Path

# EFI_CERT_X509_GUID = { 0xa5c059a1, 0x94e4, 0x4aa7, {0x87, 0xb5, 0xab, 0x15, 0x5c, 0x2b, 0xf0, 0x72} }
EFI_CERT_X509_GUID_LE = struct.pack(
    "<IHH8B",
    0xA5C059A1,
    0x94E4,
    0x4AA7,
    0x87,
    0xB5,
    0xAB,
    0x15,
    0x5C,
    0x2B,
    0xF0,
    0x72,
)

# Microsoft Corporation UEFI SignatureOwner GUID: {77fa9abd-0359-4d32-bd60-28f4e78f784b}
MSFT_OWNER_GUID_LE = struct.pack(
    "<IHH8B",
    0x77FA9ABD,
    0x0359,
    0x4D32,
    0xBD,
    0x60,
    0x28,
    0xF4,
    0xE7,
    0x8F,
    0x78,
    0x4B,
)

# Aurora Silicon AppleSecureBootKeyStoreLib FILE_GUID: {4e7a9c15-2b63-4d80-a15e-839c247f601b}
AURORA_OWNER_GUID_LE = struct.pack(
    "<IHH8B",
    0x4E7A9C15,
    0x2B63,
    0x4D80,
    0xA1,
    0x5E,
    0x83,
    0x9C,
    0x24,
    0x7F,
    0x60,
    0x1B,
)


def validate_der_cert(path: Path, data: bytes) -> None:
    if len(data) < 4 or data[0] != 0x30:
        raise ValueError(f"{path}: not a DER ASN.1 SEQUENCE (expected 0x30)")
    b1 = data[1]
    if b1 < 0x80:
        total = 2 + b1
    else:
        n = b1 & 0x7F
        if n == 0 or 2 + n > len(data):
            raise ValueError(f"{path}: invalid DER length header")
        total = 2 + n + int.from_bytes(data[2 : 2 + n], "big")
    if total != len(data):
        raise ValueError(f"{path}: DER length {total} != file size {len(data)}")


def make_x509_esl(owner_guid_le: bytes, der_bytes: bytes) -> bytes:
    """Wrap one DER X.509 certificate in a UEFI EFI_SIGNATURE_LIST."""
    assert len(owner_guid_le) == 16
    sig_size = 16 + len(der_bytes)
    list_size = 28 + sig_size
    header = EFI_CERT_X509_GUID_LE + struct.pack("<III", list_size, 0, sig_size)
    return header + owner_guid_le + der_bytes


def format_c_array(name: str, data: bytes, comment: str) -> str:
    lines = [
        f"/* {comment} ({len(data)} bytes) */",
        f"CONST UINT8  {name}[] = {{",
    ]
    for i in range(0, len(data), 12):
        chunk = data[i : i + 12]
        hex_vals = ", ".join(f"0x{b:02X}" for b in chunk)
        comma = "," if (i + 12) < len(data) else ""
        lines.append(f"  {hex_vals}{comma}")
    lines.append("};")
    lines.append(f"CONST UINTN  {name}Size = sizeof ({name});")
    return "\n".join(lines)


def build_esl_concat(cert_dir: Path, spec: list[tuple[str, bytes]]) -> tuple[bytes, list[str]]:
    out = bytearray()
    notes: list[str] = []
    for fname, owner in spec:
        p = cert_dir / fname
        raw = p.read_bytes()
        validate_der_cert(p, raw)
        out.extend(make_x509_esl(owner, raw))
        digest = hashlib.sha256(raw).hexdigest()[:16]
        notes.append(f"{fname} ({len(raw)}B, sha256={digest}...)")
    return bytes(out), notes


def main() -> int:
    repo = Path(__file__).resolve().parents[1]
    default_out = (
        repo
        / "Silicon/Apple/AppleSiliconPkg/Library/AppleSecureBootKeyStoreLib/AppleSecureBootKeysData.c"
    )
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cert-dir", type=Path, required=True, help="Directory containing *.der certificates")
    parser.add_argument("--output", type=Path, default=default_out, help="Output C source file path")
    args = parser.parse_args()

    pk_esl, pk_notes = build_esl_concat(
        args.cert_dir,
        [("aurora_pk.der", AURORA_OWNER_GUID_LE)],
    )
    kek_esl, kek_notes = build_esl_concat(
        args.cert_dir,
        [
            ("ms_kek_2011.der", MSFT_OWNER_GUID_LE),
            ("ms_kek_2023.der", MSFT_OWNER_GUID_LE),
        ],
    )
    db_ms_esl, db_ms_notes = build_esl_concat(
        args.cert_dir,
        [
            ("ms_win_pca_2011.der", MSFT_OWNER_GUID_LE),
            ("ms_win_uefi_2023.der", MSFT_OWNER_GUID_LE),
        ],
    )
    db_3p_esl, db_3p_notes = build_esl_concat(
        args.cert_dir,
        [
            ("ms_win_pca_2011.der", MSFT_OWNER_GUID_LE),
            ("ms_win_uefi_2023.der", MSFT_OWNER_GUID_LE),
            ("ms_uefi_ca_2011.der", MSFT_OWNER_GUID_LE),
            ("ms_uefi_ca_2023.der", MSFT_OWNER_GUID_LE),
            ("ms_optrom_2023.der", MSFT_OWNER_GUID_LE),
        ],
    )

    body = "\n\n".join(
        [
            """/** @file
  Auto-generated UEFI Secure Boot EFI_SIGNATURE_LIST key store payloads.

  Generated deterministically by Tools/gen-secure-boot-keys.py from official
  Microsoft 2011+2023 UEFI Secure Boot DER certificates and Aurora Silicon PK.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>""",
            format_c_array("gAppleSbDefaultPk", pk_esl, "PK: " + ", ".join(pk_notes)),
            format_c_array("gAppleSbDefaultKek", kek_esl, "KEK: " + ", ".join(kek_notes)),
            format_c_array(
                "gAppleSbDefaultDbMsOnly",
                db_ms_esl,
                "db (Microsoft Only): " + ", ".join(db_ms_notes),
            ),
            format_c_array(
                "gAppleSbDefaultDbMsAnd3p",
                db_3p_esl,
                "db (Microsoft + 3rd Party): " + ", ".join(db_3p_notes),
            ),
        ]
    ) + "\n"

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(body, encoding="utf-8")
    print(
        f"Generated {args.output}: PK={len(pk_esl)}B KEK={len(kek_esl)}B "
        f"db_ms={len(db_ms_esl)}B db_3p={len(db_3p_esl)}B"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
