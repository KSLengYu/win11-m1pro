# SPDX-License-Identifier: MIT
"""Where m6type frames go: the guest CDC port, a file, or a dry-run printer.

Port rules (docs/PROTOCOL.md, "Port rules"):
- open only the explicitly named guest port (--port, M6_INPUT_PORT, or the
  platform default for aura's second CDC interface);
- refuse anything that resolves to the proxy port, even through aliases;
- never drop DTR: HUPCL is cleared so our last close leaves the line up
  (CLOCAL and the modem lines are left as they are);
- raw mode. The guest's COM0 output arrives on this same tty. A cu device
  left in its default cooked mode echoes (ECHO), so every byte the guest
  writes would go straight back to the carrier as "host input": guest log
  bytes interleaved into our frames, and a guest able to inject frames by
  printing them. IXON would let a 0x13 in the guest's output stop our
  writes. So the line discipline is made raw (as cfmakeraw: no echo, no
  canonical input, no signals, no flow control, no input or output
  mapping, 8 bits) before anything is written. Whoever else reads the port
  must be raw too (picocom is); nothing that echoes may hold it while the
  carrier's input feed is attached.

Stdlib only.
"""

from __future__ import annotations

import os
import stat
import sys
import time

from . import protocol

# aura's two CDC-ACM interfaces: the proxy and the guest's vUART. The names are
# the host's device nodes for them (macOS names them by interface, not by unit);
# $M6_INPUT_PORT and $M6_PROXY_PORT override them.
if sys.platform == "darwin":
    _GUEST, _PROXY = "/dev/cu.usbmodemP_03", "/dev/cu.usbmodemP_01"
else:
    _GUEST, _PROXY = "/dev/aura-sec", "/dev/ttyACM0"
DEFAULT_GUEST_PORT = _GUEST
DEFAULT_PROXY_PORT = os.environ.get("M6_PROXY_PORT", _PROXY)

PROXY_NAME_HINTS = ("usbmodemP_01",)


class PortError(RuntimeError):
    pass


def guest_port(cli_port: str | None) -> str:
    return cli_port or os.environ.get("M6_INPUT_PORT") or DEFAULT_GUEST_PORT


def proxy_ports() -> list[str]:
    out = [DEFAULT_PROXY_PORT]
    for env in ("M6_PROXY_PORT", "AURADEVICE", "M1N1DEVICE"):
        v = os.environ.get(env)
        if v:
            out.append(v)
    return out


def check_port(path: str, proxies: list[str] | None = None) -> str:
    """Return the resolved path, or raise PortError if it is (or aliases) the proxy."""
    real = os.path.realpath(path)
    for p in proxies if proxies is not None else proxy_ports():
        if real == os.path.realpath(p):
            raise PortError(f"{path} resolves to the proxy port {p}; refused "
                            "(m6type only writes the guest CDC port)")
    base = os.path.basename(real)
    if any(h in base for h in PROXY_NAME_HINTS):
        raise PortError(f"{path} looks like the proxy port ({base}); refused")
    return real


def _flags(termios, names):
    v = 0
    for n in names:
        v |= getattr(termios, n, 0)
    return v


# cfmakeraw()'s bits, by name (some are platform-specific; missing ones count as 0).
RAW_CLEAR_IFLAG = ("IGNBRK", "BRKINT", "PARMRK", "ISTRIP", "INLCR", "IGNCR", "ICRNL", "IXON",
                   "IXOFF", "IXANY", "IMAXBEL")
RAW_CLEAR_OFLAG = ("OPOST",)
RAW_CLEAR_LFLAG = ("ECHO", "ECHOE", "ECHOK", "ECHONL", "ECHOCTL", "ECHOKE", "ECHOPRT", "ICANON",
                   "ISIG", "IEXTEN", "PENDIN", "EXTPROC")
RAW_CLEAR_CFLAG = ("CSIZE", "PARENB", "HUPCL")


def make_raw(fd) -> list[str]:
    """Put the tty in raw mode (cfmakeraw, plus HUPCL off; CLOCAL untouched).

    Returns what was changed, for -v. Raises termios.error.
    """
    import termios

    attrs = termios.tcgetattr(fd)
    before = [attrs[0], attrs[1], attrs[2], attrs[3], list(attrs[6])]
    attrs[0] &= ~_flags(termios, RAW_CLEAR_IFLAG)
    attrs[1] &= ~_flags(termios, RAW_CLEAR_OFLAG)
    attrs[2] &= ~_flags(termios, RAW_CLEAR_CFLAG)
    attrs[2] |= termios.CS8
    attrs[3] &= ~_flags(termios, RAW_CLEAR_LFLAG)
    attrs[6][termios.VMIN] = 1
    attrs[6][termios.VTIME] = 0
    changed = []
    for name, k in (("iflag", 0), ("oflag", 1), ("cflag", 2), ("lflag", 3)):
        if attrs[k] != before[k]:
            changed.append(f"{name} 0x{before[k]:x}->0x{attrs[k]:x}")
    if attrs[6] != before[4]:
        changed.append("VMIN 1, VTIME 0")
    if changed:
        termios.tcsetattr(fd, termios.TCSANOW, attrs)
    return changed


class Sink:
    """Receives encoded frames. `holding` is maintained by the Session."""

    def write(self, frame: bytes) -> None:  # pragma: no cover - interface
        raise NotImplementedError

    def close(self) -> None:
        pass


class DryRunSink(Sink):
    """Prints each frame (hex + decoded) instead of sending it."""

    def __init__(self, out=None):
        self.out = out or sys.stdout
        self.frames: list[bytes] = []
        self._dec = protocol.Decoder()

    def write(self, frame: bytes) -> None:
        self.frames.append(frame)
        for f in self._dec.feed(frame):
            print(f"{frame.hex(' ')}  {f.describe()}", file=self.out)


class FileSink(Sink):
    """Appends raw frames to a file (for carrier replay tests)."""

    def __init__(self, path: str):
        self.f = open(path, "ab")

    def write(self, frame: bytes) -> None:
        self.f.write(frame)
        self.f.flush()

    def close(self) -> None:
        self.f.close()


class TtySink(Sink):
    """Writes frames to the guest CDC tty."""

    WRITE_TIMEOUT_S = 2.0

    def __init__(self, path: str, proxies: list[str] | None = None, verbose: bool = False):
        import termios  # POSIX only; imported here so tests run anywhere

        real = check_port(path, proxies)
        try:
            st = os.stat(real)
        except FileNotFoundError:
            raise PortError(f"{path}: not present (is aura running with the second CDC pipe?)") from None
        if not stat.S_ISCHR(st.st_mode):
            raise PortError(f"{path} is not a character device; use --out FILE for files")
        # O_NONBLOCK so the open itself never waits; writes poll below.
        self.fd = os.open(real, os.O_WRONLY | os.O_NOCTTY | os.O_NONBLOCK)
        try:
            changed = make_raw(self.fd)
            if changed and verbose:
                print(f"m6type: {path}: {', '.join(changed)}", file=sys.stderr)
        except termios.error as e:
            os.close(self.fd)
            raise PortError(f"{path}: termios: {e}") from None

    def write(self, frame: bytes) -> None:
        view = memoryview(frame)
        deadline = time.monotonic() + self.WRITE_TIMEOUT_S
        while view:
            try:
                n = os.write(self.fd, view)
                view = view[n:]
            except BlockingIOError:
                if time.monotonic() > deadline:
                    raise PortError("write timed out (guest pipe not draining)") from None
                time.sleep(0.002)

    def close(self) -> None:
        if self.fd >= 0:
            os.close(self.fd)
            self.fd = -1
