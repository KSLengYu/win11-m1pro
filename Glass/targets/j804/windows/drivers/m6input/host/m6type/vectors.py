# SPDX-License-Identifier: MIT
"""Golden frames for the carrier's C parser tests (protocol/vectors.json).

Each case is an input byte stream (hex) and the frames plus counters the
reference Decoder produces. Deterministic: rebuilding gives the same file.
"""

from __future__ import annotations

from . import protocol as P


def _case(name: str, stream: bytes, note: str = "") -> dict:
    d = P.Decoder()
    frames = d.feed(stream)
    return {
        "name": name,
        "note": note,
        "stream": stream.hex(),
        "frames": [{"type": f.ftype, "seq": f.seq, "payload": f.payload.hex(),
                    "fields": f.fields()} for f in frames],
        "stats": vars(d.stats),
    }


def build() -> dict:
    e = P.encode_frame
    hello = e(P.HELLO, P.payload_hello(), 0)
    keys_a = e(P.KEYS, P.payload_keys(0x02, [0x04]), 1)
    keys_up = e(P.KEYS, P.payload_keys(0, []), 2)
    abs_c = e(P.ABS, P.payload_abs(0x01, 16384, 16384, -1, 0), 3)
    rel = e(P.REL, P.payload_rel(0, -300, 25, 2, -1), 4)
    cons = e(P.CONSUMER, P.payload_consumer(0xE9), 5)
    ka = e(P.KEEPALIVE, b"", 6)
    rall = e(P.RELEASE_ALL, b"", 7)
    keys16 = e(P.KEYS, P.payload_keys(0xFF, list(range(0x04, 0x14))), 8)

    bad_crc = bytearray(keys_a)
    bad_crc[-1] ^= 0x01
    over = bytearray(keys_up)
    over[3] = 65
    unknown = bytearray(ka)
    unknown[2] = 0x7F
    # A KEYS frame with a valid CRC but n disagreeing with len.
    import struct
    import zlib
    body = struct.pack("<BBH", P.KEYS, 3, 9) + bytes([0, 2, 0x04])
    bad_keys = P.SYNC + body + struct.pack("<I", zlib.crc32(body))

    cases = [
        _case("each_type", hello + keys_a + keys_up + abs_c + rel + cons + ka + rall),
        _case("keys_16_full", keys16, "n = 16, all modifiers"),
        _case("garbage_between", b"\x00\xffM" + hello + b"MM6" + keys_a + b"\x4d",
              "noise, a stray 'M', a false sync and a trailing 'M' kept for the next feed"),
        _case("bad_crc_then_good", bytes(bad_crc) + keys_up, "resync after the failed sync"),
        _case("len_over_64", bytes(over) + ka),
        _case("unknown_type", bytes(unknown) + ka),
        _case("keys_len_mismatch", bad_keys + ka, "CRC good, payload malformed"),
        _case("sync_in_payload", e(P.ABS, P.payload_abs(0, 0x364D, 0x364D), 10) + ka,
              "x = y = 0x364D encodes 'M6' inside the payload"),
        _case("truncated", hello[:-3], "incomplete frame: nothing yet"),
    ]
    return {
        "protocol": "m6input host feed v1 (docs/PROTOCOL.md)",
        "crc": "zlib crc32 over type,len,seq,payload",
        "generator": "m6type vectors (host/m6type/vectors.py)",
        "cases": cases,
    }
