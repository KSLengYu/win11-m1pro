<!-- SPDX-License-Identifier: MIT -->
# Host-feed protocol v1 (as implemented by m6type)

This file is the normative text of the host feed. It records what the
host side implements and what the carrier parser matches.

```
+0 'M' +1 '6' +2 type +3 len(0..64) +4 seq(u16 LE) +6 payload[len] +6+len crc32(type..payload, zlib, LE)
```

| type | name | payload (LE) | host use |
|---|---|---|---|
| 0x01 | HELLO | u16 version = 1, u16 flags = 0 | first frame of every one-shot command and of interactive/serve |
| 0x02 | KEYS | u8 modifiers, u8 n ≤ 16, u8 usage[n] (0x04..0x9F, unique) | full keyboard state after every change |
| 0x03 | ABS | u8 buttons (5 bits), u16 x, u16 y (0..32767), s8 wheel, s8 pan | `move`, `click --at`, `drag` |
| 0x04 | REL | u8 buttons, s16 dx, s16 dy (±32767), s8 wheel, s8 pan | `nudge`, `click` without a position, `scroll` |
| 0x05 | CONSUMER | u16 usage ≤ 0x3FF (0 = released) | `vol`, `media` |
| 0x06 | KEEPALIVE | — | every 0.5 s while anything is held |
| 0x07 | RELEASE_ALL | — | `release`; on exit from interactive/serve and after errors |

Host rules: modifiers are never sent as usages (0xE0..0xE7 go in the
modifier byte); chords press modifiers first and release them last; text
is US-layout ASCII only and is validated before anything (even HELLO) is
sent; wheel/pan and large relative moves are split into several frames.

Decoder rules (reference `host/m6type/protocol.py` `Decoder`, vectors in
`protocol/vectors.json`):
- scan for "M6"; on len > 64, an unknown type, a bad CRC, or a malformed
  payload (KEYS n ≠ len − 2, n > 16, usage outside 0x04..0x9F; fixed-size
  types with the wrong length; buttons above bit 4; ABS x/y > 32767;
  CONSUMER > 0x3FF): count it and resume at the byte after the failed 'M';
- the payload checks are stricter than the minimum (CRC, len and type):
  recommended for the carrier too;
- seq gaps are counted, never enforced.

Port rules (`host/m6type/transport.py`): the guest port carries the
guest's COM0 output (device to Mac) and this feed (Mac to device) on one
tty. `m6type` makes it raw (cfmakeraw's bits, HUPCL off, CLOCAL untouched)
before the first write. In the default cooked mode the tty would echo every
guest byte back to the carrier as host input (log bytes mixed into our
frames, and frames a guest prints to COM0 accepted as ours: the CRC does
not authenticate the source), and IXON would let a 0x13 in the guest's
output stop our writes. No echoing reader may hold the port while the
carrier's input feed is attached. No TIOCEXCL: a raw log reader (picocom)
may share the port.
