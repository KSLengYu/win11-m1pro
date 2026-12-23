#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Verification test for generated UEFI Secure Boot EFI_SIGNATURE_LIST arrays.

Failure modes checked before and after code generation:
  1. Malformed or non-ASN.1 DER certificate payloads (must start with 0x30 and match exact DER length).
  2. Wrong EFI_GUID little-endian byte order for EFI_CERT_X509_GUID or owner GUIDs.
  3. Incorrect EFI_SIGNATURE_LIST header sizes (SignatureHeaderSize != 0, SignatureSize != 16 + cert_len,
     SignatureListSize != 28 + SignatureSize, or trailing/truncated bytes).
  4. Missing or mismatched official Microsoft 2011/2023 UEFI Secure Boot certificate SHA-256 digests.
  5. Payload exceeding PcdMaxAuthVariableSize (64 KiB) or missing required PK/KEK/db profiles.
"""

from __future__ import annotations

import hashlib
import re
import struct
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
KEYS_DATA_C = (
    REPO
    / "Silicon/Apple/AppleSiliconPkg/Library/AppleSecureBootKeyStoreLib/AppleSecureBootKeysData.c"
)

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

# Microsoft Owner GUID = { 0x77fa9abd, 0x0359, 0x4d32, {0xbd, 0x60, 0x28, 0xf4, 0xe7, 0x8f, 0x78, 0x4b} }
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

EXPECTED_MS_DB_MS_ONLY = [
    "e8e95f0733a55e8bad7be0a1413ee23c51fcea64b3c8fa6a786935fddcc71961",  # MS Win PCA 2011
    "076f1fea90ac29155ebf77c17682f75f1fdd1be196da302dc8461e350a9ae330",  # MS Win UEFI CA 2023
]

EXPECTED_MS_DB_3P = EXPECTED_MS_DB_MS_ONLY + [
    "48e99b991f57fc52f76149599bff0a58c47154229b9f8d603ac40d3500248507",  # MS UEFI CA 2011
    "f6124e34125bee3fe6d79a574eaa7b91c0e7bd9d929c1a321178efd611dad901",  # MS UEFI CA 2023
    "e5be3e64c6e66a281457ecdece0d6d0787577aad2a3a0144262c10c14ba8d8f1",  # MS Option ROM CA 2023
]

EXPECTED_MS_KEK = [
    "a1117f516a32cefcba3f2d1ace10a87972fd6bbe8fe0d0b996e09e65d802a503",  # MS KEK 2011
    "3cd3f0309edae228767a976dd40d9f4affc4fbd5218f2e8cc3c9dd97e8ac6f9d",  # MS KEK 2023
]


def parse_c_byte_array(text: str, symbol: str) -> bytes:
    m = re.search(
        rf"CONST\s+UINT8\s+{re.escape(symbol)}\s*\[\s*\]\s*=\s*\{{(.*?)\}};",
        text,
        re.S,
    )
    if not m:
        raise AssertionError(f"C array {symbol} not found")
    vals = [int(x, 0) for x in re.findall(r"0x[0-9a-fA-F]+", m.group(1))]
    return bytes(vals)


def validate_der_sequence(der: bytes) -> None:
    if len(der) < 4 or der[0] != 0x30:
        raise AssertionError("Certificate does not begin with ASN.1 SEQUENCE (0x30)")
    first_len = der[1]
    if first_len < 0x80:
        total = 2 + first_len
    else:
        num_octets = first_len & 0x7F
        if num_octets == 0 or 2 + num_octets > len(der):
            raise AssertionError("Invalid DER length encoding")
        length_val = int.from_bytes(der[2 : 2 + num_octets], "big")
        total = 2 + num_octets + length_val
    if total != len(der):
        raise AssertionError(f"DER SEQUENCE length {total} != actual size {len(der)}")


def parse_esl_blob(blob: bytes) -> list[tuple[bytes, bytes]]:
    """Return [(owner_guid_le, der_bytes), ...] after strict UEFI ESL validation."""
    out: list[tuple[bytes, bytes]] = []
    off = 0
    while off < len(blob):
        if off + 28 > len(blob):
            raise AssertionError(f"Truncated EFI_SIGNATURE_LIST header at offset {off}")
        sig_type = blob[off : off + 16]
        list_size, hdr_size, sig_size = struct.unpack_from("<III", blob, off + 16)
        if sig_type != EFI_CERT_X509_GUID_LE:
            raise AssertionError(f"Unexpected SignatureType GUID at offset {off}")
        if hdr_size != 0:
            raise AssertionError(f"Non-zero SignatureHeaderSize {hdr_size} for X.509 ESL")
        if list_size < 28 + sig_size or off + list_size > len(blob):
            raise AssertionError(f"Invalid SignatureListSize {list_size} at offset {off}")
        if sig_size <= 16:
            raise AssertionError(f"Invalid SignatureSize {sig_size} at offset {off}")
        payload_len = list_size - 28 - hdr_size
        if payload_len % sig_size != 0:
            raise AssertionError("SignatureList payload is not a multiple of SignatureSize")
        entry_off = off + 28 + hdr_size
        end_off = off + list_size
        while entry_off < end_off:
            owner = blob[entry_off : entry_off + 16]
            der = blob[entry_off + 16 : entry_off + sig_size]
            validate_der_sequence(der)
            out.append((owner, der))
            entry_off += sig_size
        off += list_size
    if off != len(blob):
        raise AssertionError("Trailing bytes after ESL sequence")
    return out


class SecureBootKeyStoreDataTests(unittest.TestCase):
    def test_generated_esl_arrays(self):
        self.assertTrue(KEYS_DATA_C.is_file(), f"Missing generated file: {KEYS_DATA_C}")
        text = KEYS_DATA_C.read_text(encoding="utf-8")

        pk_blob = parse_c_byte_array(text, "gAppleSbDefaultPk")
        kek_blob = parse_c_byte_array(text, "gAppleSbDefaultKek")
        db_ms_blob = parse_c_byte_array(text, "gAppleSbDefaultDbMsOnly")
        db_3p_blob = parse_c_byte_array(text, "gAppleSbDefaultDbMsAnd3p")

        # All auth variables must easily fit in PcdMaxAuthVariableSize (64 KiB)
        for name, blob in (
            ("PK", pk_blob),
            ("KEK", kek_blob),
            ("db_ms", db_ms_blob),
            ("db_3p", db_3p_blob),
        ):
            self.assertGreater(len(blob), 44, f"{name} ESL unexpectedly empty")
            self.assertLess(len(blob), 0x10000 - 0x400, f"{name} ESL exceeds 64 KiB auth var cap")

        pk_entries = parse_esl_blob(pk_blob)
        self.assertEqual(len(pk_entries), 1, "PK must contain exactly 1 X.509 certificate")
        self.assertNotEqual(pk_entries[0][0], MSFT_OWNER_GUID_LE, "Aurora PK owner GUID must not be Microsoft")

        kek_entries = parse_esl_blob(kek_blob)
        self.assertEqual(len(kek_entries), 2, "KEK must contain MS KEK 2011 + MS KEK 2023")
        for owner, _ in kek_entries:
            self.assertEqual(owner, MSFT_OWNER_GUID_LE)
        self.assertEqual(
            [hashlib.sha256(der).hexdigest() for _, der in kek_entries],
            EXPECTED_MS_KEK,
        )

        db_ms_entries = parse_esl_blob(db_ms_blob)
        self.assertEqual(len(db_ms_entries), 2)
        for owner, _ in db_ms_entries:
            self.assertEqual(owner, MSFT_OWNER_GUID_LE)
        self.assertEqual(
            [hashlib.sha256(der).hexdigest() for _, der in db_ms_entries],
            EXPECTED_MS_DB_MS_ONLY,
        )

        db_3p_entries = parse_esl_blob(db_3p_blob)
        self.assertEqual(len(db_3p_entries), 5)
        for owner, _ in db_3p_entries:
            self.assertEqual(owner, MSFT_OWNER_GUID_LE)
        self.assertEqual(
            [hashlib.sha256(der).hexdigest() for _, der in db_3p_entries],
            EXPECTED_MS_DB_3P,
        )


if __name__ == "__main__":
    unittest.main()
