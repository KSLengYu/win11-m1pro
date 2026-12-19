# SPDX-License-Identifier: MIT
"""US-layout key tables for m6type (HID Usage Tables, Keyboard/Keypad page 0x07).

Only ASCII text is typed (the reference Windows image is en-US). Anything else is refused,
never guessed.
"""

from __future__ import annotations

from . import protocol

# Modifier bits of the keyboard report's first byte (usages 0xE0..0xE7).
MOD_LCTRL, MOD_LSHIFT, MOD_LALT, MOD_LGUI = 0x01, 0x02, 0x04, 0x08
MOD_RCTRL, MOD_RSHIFT, MOD_RALT, MOD_RGUI = 0x10, 0x20, 0x40, 0x80

MODIFIERS = {
    "ctrl": MOD_LCTRL, "control": MOD_LCTRL, "lctrl": MOD_LCTRL,
    "shift": MOD_LSHIFT, "lshift": MOD_LSHIFT,
    "alt": MOD_LALT, "lalt": MOD_LALT, "option": MOD_LALT, "opt": MOD_LALT,
    "win": MOD_LGUI, "gui": MOD_LGUI, "super": MOD_LGUI, "cmd": MOD_LGUI,
    "meta": MOD_LGUI, "lwin": MOD_LGUI,
    "rctrl": MOD_RCTRL, "rshift": MOD_RSHIFT, "ralt": MOD_RALT, "altgr": MOD_RALT,
    "rwin": MOD_RGUI, "rgui": MOD_RGUI,
}

KEYS: dict[str, int] = {}
for _i, _c in enumerate("abcdefghijklmnopqrstuvwxyz"):
    KEYS[_c] = 0x04 + _i
for _i, _c in enumerate("1234567890"):
    KEYS[_c] = 0x1E + _i
for _i in range(12):
    KEYS[f"f{_i + 1}"] = 0x3A + _i
for _i in range(12):
    KEYS[f"f{_i + 13}"] = 0x68 + _i
KEYS.update({
    "enter": 0x28, "return": 0x28, "esc": 0x29, "escape": 0x29,
    "backspace": 0x2A, "bksp": 0x2A, "tab": 0x2B, "space": 0x2C,
    "minus": 0x2D, "-": 0x2D, "equal": 0x2E, "=": 0x2E,
    "lbracket": 0x2F, "[": 0x2F, "rbracket": 0x30, "]": 0x30,
    "backslash": 0x31, "\\": 0x31, "semicolon": 0x33, ";": 0x33,
    "quote": 0x34, "'": 0x34, "grave": 0x35, "`": 0x35,
    "comma": 0x36, ",": 0x36, "period": 0x37, ".": 0x37, "slash": 0x38, "/": 0x38,
    "capslock": 0x39, "caps": 0x39,
    "printscreen": 0x46, "prtsc": 0x46, "scrolllock": 0x47, "pause": 0x48,
    "insert": 0x49, "ins": 0x49, "home": 0x4A, "pageup": 0x4B, "pgup": 0x4B,
    "delete": 0x4C, "del": 0x4C, "end": 0x4D, "pagedown": 0x4E, "pgdn": 0x4E,
    "right": 0x4F, "left": 0x50, "down": 0x51, "up": 0x52,
    "numlock": 0x53, "kp/": 0x54, "kp*": 0x55, "kp-": 0x56, "kp+": 0x57,
    "kpenter": 0x58, "kp1": 0x59, "kp2": 0x5A, "kp3": 0x5B, "kp4": 0x5C,
    "kp5": 0x5D, "kp6": 0x5E, "kp7": 0x5F, "kp8": 0x60, "kp9": 0x61, "kp0": 0x62,
    "kp.": 0x63, "menu": 0x65, "app": 0x65, "application": 0x65,
})

# ASCII -> (usage, shift) on a US layout.
_UNSHIFTED = "abcdefghijklmnopqrstuvwxyz1234567890-=[]\\;',./`"
_SHIFTED = "ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()_+{}|:\"<>?~"
TEXT: dict[str, tuple[int, bool]] = {}
for _u, _s in zip(_UNSHIFTED, _SHIFTED):
    TEXT[_u] = (KEYS[_u], False)
    TEXT[_s] = (KEYS[_u], True)
TEXT[" "] = (KEYS["space"], False)
TEXT["\n"] = (KEYS["enter"], False)
TEXT["\t"] = (KEYS["tab"], False)

# Consumer page (0x0C) usages for `m6type vol` and friends.
CONSUMER = {
    "up": 0xE9, "volup": 0xE9, "down": 0xEA, "voldown": 0xEA, "mute": 0xE2,
    "play": 0xCD, "playpause": 0xCD, "next": 0xB5, "prev": 0xB6, "stop": 0xB7,
    "brightup": 0x6F, "brightdown": 0x70,
}


class KeymapError(ValueError):
    pass


def char_to_key(ch: str) -> tuple[int, int]:
    """One character -> (modifiers, usage). Refuses non-US-ASCII."""
    if ch == "\r":
        ch = "\n"
    if ch not in TEXT:
        raise KeymapError(f"character {ch!r} (U+{ord(ch):04X}) has no US-layout key; refused")
    usage, shift = TEXT[ch]
    return (MOD_LSHIFT if shift else 0), usage


def check_text(text: str) -> None:
    bad = sorted({c for c in text if c not in TEXT and c != "\r"})
    if bad:
        shown = ", ".join(f"{c!r}" for c in bad[:8])
        raise KeymapError(f"text has characters with no US-layout key: {shown}")


def parse_chord(spec: str) -> tuple[int, list[int]]:
    """'ctrl+alt+del' -> (modifier bits, [usages]). Names are case-insensitive.

    A literal '+' cannot be named in a chord; type it with `m6type text +`.
    """
    if not spec or spec.strip() != spec:
        raise KeymapError(f"bad chord {spec!r}")
    mods = 0
    usages: list[int] = []
    for part in spec.lower().split("+"):
        if not part:
            raise KeymapError(f"bad chord {spec!r} (empty key name)")
        if part in MODIFIERS:
            mods |= MODIFIERS[part]
        elif part in KEYS:
            if KEYS[part] not in usages:
                usages.append(KEYS[part])
        elif part.startswith("0x"):
            try:
                u = int(part, 16)
            except ValueError:
                raise KeymapError(f"bad usage {part!r} in {spec!r}") from None
            if not protocol.KEY_USAGE_MIN <= u <= protocol.KEY_USAGE_MAX:
                raise KeymapError(f"usage {part} outside 0x04..0x9f")
            usages.append(u)
        else:
            raise KeymapError(f"unknown key {part!r} in {spec!r}")
    if len(usages) > protocol.MAX_KEYS:
        raise KeymapError(f"chord {spec!r} holds more than {protocol.MAX_KEYS} keys")
    if not usages and not mods:
        raise KeymapError(f"bad chord {spec!r}")
    return mods, usages
