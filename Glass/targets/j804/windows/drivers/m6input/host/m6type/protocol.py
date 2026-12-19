# SPDX-License-Identifier: MIT
"""m6input host-feed wire protocol v1 (normative text: docs/PROTOCOL.md).

Frame, little-endian, at most 72 bytes:

    +0      u8  sync0 = 0x4D ('M')
    +1      u8  sync1 = 0x36 ('6')
    +2      u8  type
    +3      u8  len          payload bytes, 0..64
    +4      u16 seq
    +6      payload[len]
    +6+len  u32 crc32 (zlib polynomial) over bytes +2 .. +6+len-1

This module is the host encoder and a reference decoder that follows the
carrier's scanning rules, so the carrier's C parser can be tested against the
same vectors (protocol/vectors.json).

Stdlib only.
"""

from __future__ import annotations

import struct
import zlib
from dataclasses import dataclass, field

SYNC = b"M6"
HEADER_LEN = 6
CRC_LEN = 4
MAX_PAYLOAD = 64
MAX_FRAME = HEADER_LEN + MAX_PAYLOAD + CRC_LEN  # 74 bytes worst case incl. sync
PROTO_VERSION = 1

HELLO = 0x01
KEYS = 0x02
ABS = 0x03
REL = 0x04
CONSUMER = 0x05
KEEPALIVE = 0x06
RELEASE_ALL = 0x07

TYPE_NAMES = {
    HELLO: "HELLO",
    KEYS: "KEYS",
    ABS: "ABS",
    REL: "REL",
    CONSUMER: "CONSUMER",
    KEEPALIVE: "KEEPALIVE",
    RELEASE_ALL: "RELEASE_ALL",
}

MAX_KEYS = 16
KEY_USAGE_MIN = 0x04
KEY_USAGE_MAX = 0x9F
ABS_MAX = 32767
REL_MAX = 32767
BUTTONS_MASK = 0x1F  # five buttons in the HID descriptor
CONSUMER_MAX = 0x3FF  # logical maximum of report ID 4

# Held-key watchdog in the carrier is 2 s; the host refreshes every 0.5 s.
KEEPALIVE_PERIOD_S = 0.5
CARRIER_WATCHDOG_S = 2.0


class ProtocolError(ValueError):
    """A value cannot be encoded in protocol v1."""


def _check_s8(name: str, v: int) -> int:
    if not -127 <= v <= 127:
        raise ProtocolError(f"{name} {v} outside -127..127")
    return v


def encode_frame(ftype: int, payload: bytes, seq: int) -> bytes:
    if ftype not in TYPE_NAMES:
        raise ProtocolError(f"unknown frame type {ftype:#x}")
    if len(payload) > MAX_PAYLOAD:
        raise ProtocolError(f"payload {len(payload)} bytes > {MAX_PAYLOAD}")
    body = struct.pack("<BBH", ftype, len(payload), seq & 0xFFFF) + bytes(payload)
    return SYNC + body + struct.pack("<I", zlib.crc32(body) & 0xFFFFFFFF)


def payload_hello(version: int = PROTO_VERSION, flags: int = 0) -> bytes:
    return struct.pack("<HH", version, flags)


def payload_keys(modifiers: int, usages) -> bytes:
    if not 0 <= modifiers <= 0xFF:
        raise ProtocolError(f"modifiers {modifiers:#x} not a byte")
    seen: list[int] = []
    for u in usages:
        if not KEY_USAGE_MIN <= u <= KEY_USAGE_MAX:
            raise ProtocolError(
                f"key usage {u:#x} outside {KEY_USAGE_MIN:#x}..{KEY_USAGE_MAX:#x}"
                " (modifiers go in the modifier byte)")
        if u not in seen:
            seen.append(u)
    if len(seen) > MAX_KEYS:
        raise ProtocolError(f"{len(seen)} keys held, protocol limit {MAX_KEYS}")
    return struct.pack("<BB", modifiers, len(seen)) + bytes(seen)


def payload_abs(buttons: int, x: int, y: int, wheel: int = 0, pan: int = 0) -> bytes:
    if buttons & ~BUTTONS_MASK:
        raise ProtocolError(f"buttons {buttons:#x} beyond five buttons")
    for n, v in (("x", x), ("y", y)):
        if not 0 <= v <= ABS_MAX:
            raise ProtocolError(f"absolute {n} {v} outside 0..{ABS_MAX}")
    return struct.pack("<BHHbb", buttons, x, y, _check_s8("wheel", wheel), _check_s8("pan", pan))


def payload_rel(buttons: int, dx: int, dy: int, wheel: int = 0, pan: int = 0) -> bytes:
    if buttons & ~BUTTONS_MASK:
        raise ProtocolError(f"buttons {buttons:#x} beyond five buttons")
    for n, v in (("dx", dx), ("dy", dy)):
        if not -REL_MAX <= v <= REL_MAX:
            raise ProtocolError(f"relative {n} {v} outside +-{REL_MAX}")
    return struct.pack("<Bhhbb", buttons, dx, dy, _check_s8("wheel", wheel), _check_s8("pan", pan))


def payload_consumer(usage: int) -> bytes:
    if not 0 <= usage <= CONSUMER_MAX:
        raise ProtocolError(f"consumer usage {usage:#x} outside 0..{CONSUMER_MAX:#x}")
    return struct.pack("<H", usage)


# Expected payload lengths for the decoder. KEYS is variable: 2 + n.
_FIXED_LEN = {HELLO: 4, ABS: 7, REL: 7, CONSUMER: 2, KEEPALIVE: 0, RELEASE_ALL: 0}


@dataclass
class Frame:
    ftype: int
    seq: int
    payload: bytes

    @property
    def name(self) -> str:
        return TYPE_NAMES.get(self.ftype, f"type{self.ftype:#x}")

    def fields(self) -> dict:
        p = self.payload
        if self.ftype == HELLO:
            v, f = struct.unpack("<HH", p)
            return {"version": v, "flags": f}
        if self.ftype == KEYS:
            return {"modifiers": p[0], "usages": list(p[2:2 + p[1]])}
        if self.ftype == ABS:
            b, x, y, w, pn = struct.unpack("<BHHbb", p)
            return {"buttons": b, "x": x, "y": y, "wheel": w, "pan": pn}
        if self.ftype == REL:
            b, dx, dy, w, pn = struct.unpack("<Bhhbb", p)
            return {"buttons": b, "dx": dx, "dy": dy, "wheel": w, "pan": pn}
        if self.ftype == CONSUMER:
            return {"usage": struct.unpack("<H", p)[0]}
        return {}

    def describe(self) -> str:
        f = self.fields()
        if self.ftype == KEYS:
            us = " ".join(f"{u:02x}" for u in f["usages"]) or "-"
            return f"KEYS seq={self.seq} mods={f['modifiers']:02x} keys=[{us}]"
        parts = " ".join(f"{k}={v}" for k, v in f.items())
        return f"{self.name} seq={self.seq}" + (f" {parts}" if parts else "")


@dataclass
class DecoderStats:
    ok: int = 0
    bad_crc: int = 0
    bad_len: int = 0
    unknown_type: int = 0
    bad_payload: int = 0
    skipped_bytes: int = 0
    seq_gaps: int = 0


@dataclass
class Decoder:
    """Stream decoder with the carrier's rules (docs/PROTOCOL.md):

    - scan for the sync pair;
    - on a bad CRC, len > 64, an unknown type or a malformed payload, count it
      and resume scanning at the byte after the failed sync byte 0;
    - seq is only checked for gaps (counted), never enforced.
    """

    stats: DecoderStats = field(default_factory=DecoderStats)
    _buf: bytearray = field(default_factory=bytearray)
    _last_seq: int | None = None

    def feed(self, data: bytes) -> list[Frame]:
        self._buf += data
        out: list[Frame] = []
        b = self._buf
        i = 0
        while True:
            j = b.find(SYNC, i)
            if j < 0:
                # Keep a trailing 'M' that may start a sync pair.
                keep = 1 if b[-1:] == SYNC[:1] else 0
                self.stats.skipped_bytes += len(b) - i - keep
                i = len(b) - keep
                break
            self.stats.skipped_bytes += j - i
            i = j
            if len(b) - i < HEADER_LEN:
                break
            ftype, plen, seq = struct.unpack_from("<BBH", b, i + 2)
            if plen > MAX_PAYLOAD:
                self.stats.bad_len += 1
                i += 1
                continue
            if ftype not in TYPE_NAMES:
                self.stats.unknown_type += 1
                i += 1
                continue
            end = i + HEADER_LEN + plen + CRC_LEN
            if len(b) < end:
                break
            body = bytes(b[i + 2:i + HEADER_LEN + plen])
            (crc,) = struct.unpack_from("<I", b, i + HEADER_LEN + plen)
            if zlib.crc32(body) & 0xFFFFFFFF != crc:
                self.stats.bad_crc += 1
                i += 1
                continue
            payload = body[4:]
            if not _payload_ok(ftype, payload):
                self.stats.bad_payload += 1
                i += 1
                continue
            if self._last_seq is not None and seq != (self._last_seq + 1) & 0xFFFF:
                self.stats.seq_gaps += 1
            self._last_seq = seq
            self.stats.ok += 1
            out.append(Frame(ftype, seq, payload))
            i = end
        del b[:i]
        return out


def _payload_ok(ftype: int, p: bytes) -> bool:
    if ftype == KEYS:
        if len(p) < 2 or p[1] > MAX_KEYS or len(p) != 2 + p[1]:
            return False
        return all(KEY_USAGE_MIN <= u <= KEY_USAGE_MAX for u in p[2:])
    if len(p) != _FIXED_LEN[ftype]:
        return False
    if ftype in (ABS, REL) and p[0] & ~BUTTONS_MASK:
        return False
    if ftype == ABS:
        _, x, y, _, _ = struct.unpack("<BHHbb", p)
        return x <= ABS_MAX and y <= ABS_MAX
    if ftype == CONSUMER:
        return struct.unpack("<H", p)[0] <= CONSUMER_MAX
    return True
