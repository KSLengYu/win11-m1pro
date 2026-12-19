# SPDX-License-Identifier: MIT
"""Host-source state and the actions m6type offers.

Every KEYS/ABS/REL frame carries the *full* host state (docs/PROTOCOL.md),
so the Session keeps that state and emits it after each change. While any key
or button is held it sends KEEPALIVE at least every 0.5 s (the carrier
releases host keys after 2 s of silence).

"""

from __future__ import annotations

import time

from . import keymap
from . import protocol as P

BUTTONS = {"left": 0x01, "right": 0x02, "middle": 0x04, "back": 0x08, "forward": 0x10}

DEFAULT_PANEL = (3024, 1964)  # the Windows desktop mode on the J804 panel


class Clock:
    def now(self) -> float:
        return time.monotonic()

    def sleep(self, s: float) -> None:
        if s > 0:
            time.sleep(s)


class FakeClock(Clock):
    """Dry runs and tests: time advances only through sleep()."""

    def __init__(self):
        self.t = 0.0
        self.slept: list[float] = []

    def now(self) -> float:
        return self.t

    def sleep(self, s: float) -> None:
        if s > 0:
            self.slept.append(s)
            self.t += s


def norm_to_abs(f: float) -> int:
    if not 0.0 <= f <= 1.0:
        raise ValueError(f"normalised coordinate {f} outside 0..1")
    return round(f * P.ABS_MAX)


def px_to_abs(px: float, extent: int) -> int:
    if extent < 2:
        raise ValueError("panel extent must be at least 2 pixels")
    if not 0 <= px <= extent - 1:
        raise ValueError(f"pixel {px} outside 0..{extent - 1}")
    return round(px * P.ABS_MAX / (extent - 1))


class Session:
    def __init__(self, sink, clock: Clock | None = None, key_delay_s: float = 0.004):
        self.sink = sink
        self.clock = clock or Clock()
        self.key_delay_s = key_delay_s
        self.seq = 0
        self.mods = 0
        self.keys: list[int] = []
        self.abs_buttons = 0
        self.rel_buttons = 0
        self.pos: tuple[int, int] | None = None  # last absolute position sent
        self.last_send = self.clock.now()

    # -- low level -----------------------------------------------------
    def send(self, ftype: int, payload: bytes = b"") -> None:
        self.sink.write(P.encode_frame(ftype, payload, self.seq))
        self.seq = (self.seq + 1) & 0xFFFF
        self.last_send = self.clock.now()

    @property
    def holding(self) -> bool:
        return bool(self.mods or self.keys or self.abs_buttons or self.rel_buttons)

    def wait(self, s: float) -> None:
        """Sleep, sending KEEPALIVE every 0.5 s while anything is held."""
        end = self.clock.now() + s
        while True:
            now = self.clock.now()
            if now >= end:
                return
            if self.holding:
                due = self.last_send + P.KEEPALIVE_PERIOD_S
                if now >= due:
                    self.send(P.KEEPALIVE)
                    continue
                self.clock.sleep(min(end, due) - now)
            else:
                self.clock.sleep(end - now)

    def tick(self) -> None:
        """For long-running modes: keepalive if due."""
        if self.holding and self.clock.now() - self.last_send >= P.KEEPALIVE_PERIOD_S:
            self.send(P.KEEPALIVE)

    def hello(self) -> None:
        self.mods, self.keys, self.abs_buttons, self.rel_buttons = 0, [], 0, 0
        self.send(P.HELLO, P.payload_hello())

    def release_all(self) -> None:
        self.mods, self.keys, self.abs_buttons, self.rel_buttons = 0, [], 0, 0
        self.send(P.RELEASE_ALL)

    def _keys_state(self) -> None:
        self.send(P.KEYS, P.payload_keys(self.mods, self.keys))

    # -- keyboard ------------------------------------------------------
    def press(self, mods: int, usages: list[int]) -> None:
        new_keys = self.keys + [u for u in usages if u not in self.keys]
        P.payload_keys(self.mods | mods, new_keys)  # validate before changing state
        self.mods |= mods
        self.keys = new_keys
        self._keys_state()

    def release(self, mods: int, usages: list[int]) -> None:
        self.mods &= ~mods
        self.keys = [u for u in self.keys if u not in usages]
        self._keys_state()

    def chord(self, spec: str, hold_s: float | None = None) -> None:
        """Press modifiers first, then keys; release keys, then modifiers."""
        mods, usages = keymap.parse_chord(spec)
        d = self.key_delay_s
        if mods:
            self.press(mods, [])
            self.wait(d)
        self.press(0, usages)
        self.wait(hold_s if hold_s is not None else d)
        if usages:
            self.release(0, usages)
            self.wait(d)
        if mods:
            self.release(mods, [])
            self.wait(d)

    def text(self, s: str) -> None:
        keymap.check_text(s)
        d = self.key_delay_s
        for ch in s:
            if ch == "\r":
                continue
            mods, usage = keymap.char_to_key(ch)
            self.press(mods, [usage])
            self.wait(d)
            self.release(mods, [usage])
            self.wait(d)

    # -- pointer -------------------------------------------------------
    def move_abs(self, x: int, y: int) -> None:
        self.send(P.ABS, P.payload_abs(self.abs_buttons, x, y))
        self.pos = (x, y)

    def move_rel(self, dx: int, dy: int) -> None:
        while dx or dy:
            sx = max(-P.REL_MAX, min(P.REL_MAX, dx))
            sy = max(-P.REL_MAX, min(P.REL_MAX, dy))
            self.send(P.REL, P.payload_rel(self.rel_buttons, sx, sy))
            dx -= sx
            dy -= sy

    def click(self, button: str = "left", at: tuple[int, int] | None = None,
              count: int = 1, hold_s: float = 0.03, gap_s: float = 0.06) -> None:
        bit = BUTTONS[button]
        if at is not None:
            self.move_abs(*at)
            self.wait(self.key_delay_s)
        for i in range(count):
            if i:
                self.wait(gap_s)
            if self.pos is not None:
                x, y = self.pos
                self.abs_buttons |= bit
                self.send(P.ABS, P.payload_abs(self.abs_buttons, x, y))
                self.wait(hold_s)
                self.abs_buttons &= ~bit
                self.send(P.ABS, P.payload_abs(self.abs_buttons, x, y))
            else:
                # Position unknown: click where the cursor is (relative mouse).
                self.rel_buttons |= bit
                self.send(P.REL, P.payload_rel(self.rel_buttons, 0, 0))
                self.wait(hold_s)
                self.rel_buttons &= ~bit
                self.send(P.REL, P.payload_rel(self.rel_buttons, 0, 0))

    def drag(self, x0: int, y0: int, x1: int, y1: int, button: str = "left",
             steps: int = 20, step_s: float = 0.01) -> None:
        bit = BUTTONS[button]
        self.move_abs(x0, y0)
        self.wait(self.key_delay_s)
        self.abs_buttons |= bit
        self.send(P.ABS, P.payload_abs(self.abs_buttons, x0, y0))
        for i in range(1, steps + 1):
            self.wait(step_s)
            x = round(x0 + (x1 - x0) * i / steps)
            y = round(y0 + (y1 - y0) * i / steps)
            self.send(P.ABS, P.payload_abs(self.abs_buttons, x, y))
        self.wait(step_s)
        self.abs_buttons &= ~bit
        self.send(P.ABS, P.payload_abs(self.abs_buttons, x1, y1))
        self.pos = (x1, y1)

    def scroll(self, wheel: int = 0, pan: int = 0) -> None:
        while wheel or pan:
            w = max(-127, min(127, wheel))
            p = max(-127, min(127, pan))
            self.send(P.REL, P.payload_rel(self.rel_buttons, 0, 0, w, p))
            wheel -= w
            pan -= p
            if wheel or pan:
                self.wait(self.key_delay_s)

    # -- consumer ------------------------------------------------------
    def consumer(self, usage: int, hold_s: float = 0.03) -> None:
        self.send(P.CONSUMER, P.payload_consumer(usage))
        self.wait(hold_s)
        self.send(P.CONSUMER, P.payload_consumer(0))
