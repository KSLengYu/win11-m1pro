# SPDX-License-Identifier: MIT
"""m6type: type and point into Windows on the M6 from this Mac.

Frames go to the RX side of aura's second CDC interface (the vUART pipe),
which the carrier's input service reads while Windows runs
(docs/PROTOCOL.md). Nothing here touches the proxy port.

Examples:
    m6type --dry-run text "hello world\\n"
    m6type key win+r
    m6type key ctrl+alt+del
    m6type move 0.5 0.5            # normalised absolute
    m6type move --px 1512 982      # panel pixels (3024x1964 by default)
    m6type click right --at 0.5 0.5
    m6type drag 0.1 0.1 0.4 0.4
    m6type scroll -3
    m6type vol up
    m6type interactive             # raw terminal; Ctrl-] quits
    m6type serve --socket ~/.m6type/m6input.sock
    m6type --socket ~/.m6type/m6input.sock text hi

Stdlib only.
"""

from __future__ import annotations

import argparse
import json
import os
import select
import signal
import socket
import sys

from . import keymap, protocol, session, transport

# serve/client socket when neither --socket nor $M6_INPUT_SOCKET names one (AF_UNIX: keep it short).
DEFAULT_SOCKET = os.path.join(os.path.expanduser("~"), ".m6type", "m6input.sock")

ACTIONS = ("text", "key", "move", "nudge", "click", "drag", "scroll", "vol", "media",
           "release", "hello")


def _parse_panel(s: str) -> tuple[int, int]:
    try:
        w, h = (int(v) for v in s.lower().split("x"))
    except ValueError:
        raise argparse.ArgumentTypeError(f"panel must be WxH, not {s!r}") from None
    if w < 2 or h < 2:
        raise argparse.ArgumentTypeError("panel too small")
    return w, h


def _unescape(s: str) -> str:
    # Shell-friendly escapes for text: \n \t \\ only.
    out, i = [], 0
    while i < len(s):
        c = s[i]
        if c == "\\" and i + 1 < len(s):
            n = s[i + 1]
            if n in "nt\\":
                out.append({"n": "\n", "t": "\t", "\\": "\\"}[n])
                i += 2
                continue
        out.append(c)
        i += 1
    return "".join(out)


def action_parser() -> argparse.ArgumentParser:
    """Parser for one action. Shared by the CLI and the serve socket."""
    ap = argparse.ArgumentParser(prog="m6type", add_help=True, exit_on_error=False)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("text", help="type ASCII text (US layout); \\n \\t escapes")
    p.add_argument("text")
    p.add_argument("--raw", action="store_true", help="do not interpret \\n \\t escapes")

    p = sub.add_parser("key", help="press and release chords, e.g. ctrl+alt+del win+r enter")
    p.add_argument("chords", nargs="+")
    p.add_argument("--hold-ms", type=float, default=None)

    for name, hlp in (("move", "absolute pointer move"),):
        p = sub.add_parser(name, help=hlp)
        p.add_argument("x", type=float)
        p.add_argument("y", type=float)
        p.add_argument("--px", action="store_true", help="x y are panel pixels")
        p.add_argument("--panel", type=_parse_panel, default=session.DEFAULT_PANEL)

    p = sub.add_parser("nudge", help="relative pointer move in mickeys")
    p.add_argument("dx", type=int)
    p.add_argument("dy", type=int)

    p = sub.add_parser("click", help="click a button (at the cursor, or --at X Y)")
    p.add_argument("button", nargs="?", default="left", choices=sorted(session.BUTTONS))
    p.add_argument("--at", nargs=2, type=float, metavar=("X", "Y"))
    p.add_argument("--px", action="store_true")
    p.add_argument("--panel", type=_parse_panel, default=session.DEFAULT_PANEL)
    p.add_argument("--double", action="store_true")

    p = sub.add_parser("drag", help="press at X0 Y0, move to X1 Y1, release")
    for n in ("x0", "y0", "x1", "y1"):
        p.add_argument(n, type=float)
    p.add_argument("--px", action="store_true")
    p.add_argument("--panel", type=_parse_panel, default=session.DEFAULT_PANEL)
    p.add_argument("--button", default="left", choices=sorted(session.BUTTONS))
    p.add_argument("--steps", type=int, default=20)

    p = sub.add_parser("scroll", help="wheel clicks (+ up, - down); --h for horizontal")
    p.add_argument("wheel", type=int)
    p.add_argument("--h", type=int, default=0)

    p = sub.add_parser("vol", help="volume keys")
    p.add_argument("what", choices=("up", "down", "mute"))

    p = sub.add_parser("media", help="consumer-page key by name or 0xNNN usage")
    p.add_argument("what")

    sub.add_parser("release", help="send RELEASE_ALL")
    sub.add_parser("hello", help="send HELLO (resets the host source: all up)")
    return ap


def _xy(args, x: float, y: float) -> tuple[int, int]:
    if getattr(args, "px", False):
        w, h = args.panel
        return session.px_to_abs(x, w), session.px_to_abs(y, h)
    return session.norm_to_abs(x), session.norm_to_abs(y)


def prevalidate(args) -> None:
    """Refuse bad input before anything (even HELLO) is sent."""
    c = args.cmd
    if c == "text":
        keymap.check_text(args.text if args.raw else _unescape(args.text))
    elif c == "key":
        for spec in args.chords:
            keymap.parse_chord(spec)
    elif c == "media":
        w = args.what.lower()
        if w not in keymap.CONSUMER:
            try:
                protocol.payload_consumer(int(w, 16) if w.startswith("0x") else int(w))
            except ValueError:
                raise keymap.KeymapError(f"unknown media key {args.what!r}") from None
    elif c in ("move", "click", "drag"):
        pts = {"move": lambda: [(args.x, args.y)],
               "click": lambda: [tuple(args.at)] if args.at else [],
               "drag": lambda: [(args.x0, args.y0), (args.x1, args.y1)]}[c]()
        for x, y in pts:
            _xy(args, x, y)


def run_action(s: session.Session, args) -> None:
    c = args.cmd
    if c == "text":
        s.text(args.text if args.raw else _unescape(args.text))
    elif c == "key":
        for spec in args.chords:
            keymap.parse_chord(spec)  # validate all before sending any
        hold = None if args.hold_ms is None else args.hold_ms / 1000.0
        for spec in args.chords:
            s.chord(spec, hold)
    elif c == "move":
        s.move_abs(*_xy(args, args.x, args.y))
    elif c == "nudge":
        s.move_rel(args.dx, args.dy)
    elif c == "click":
        at = _xy(args, *args.at) if args.at else None
        s.click(args.button, at, 2 if args.double else 1)
    elif c == "drag":
        x0, y0 = _xy(args, args.x0, args.y0)
        x1, y1 = _xy(args, args.x1, args.y1)
        s.drag(x0, y0, x1, y1, args.button, max(1, args.steps))
    elif c == "scroll":
        s.scroll(args.wheel, args.h)
    elif c == "vol":
        s.consumer(keymap.CONSUMER[args.what])
    elif c == "media":
        w = args.what.lower()
        if w in keymap.CONSUMER:
            s.consumer(keymap.CONSUMER[w])
        else:
            try:
                s.consumer(int(w, 16) if w.startswith("0x") else int(w))
            except ValueError:
                raise keymap.KeymapError(f"unknown media key {args.what!r}") from None
    elif c == "release":
        s.release_all()
    elif c == "hello":
        s.hello()
    else:  # pragma: no cover
        raise ValueError(c)


# --------------------------------------------------------------------------
# interactive mode

_ESC_SEQ = {
    b"[A": "up", b"[B": "down", b"[C": "right", b"[D": "left",
    b"[H": "home", b"[F": "end", b"OH": "home", b"OF": "end",
    b"[2~": "insert", b"[3~": "delete", b"[5~": "pageup", b"[6~": "pagedown",
    b"OP": "f1", b"OQ": "f2", b"OR": "f3", b"OS": "f4",
    b"[15~": "f5", b"[17~": "f6", b"[18~": "f7", b"[19~": "f8",
    b"[20~": "f9", b"[21~": "f10", b"[23~": "f11", b"[24~": "f12",
}
QUIT_BYTE = 0x1D  # Ctrl-]


def translate_tty_bytes(data: bytes) -> list[tuple[str, str]]:
    """Terminal bytes -> list of ('text', ch) / ('key', chord). Pure, tested."""
    out: list[tuple[str, str]] = []
    i = 0
    while i < len(data):
        b = data[i]
        if b == 0x1B:
            rest = data[i + 1:]
            for seq, name in sorted(_ESC_SEQ.items(), key=lambda kv: -len(kv[0])):
                if rest.startswith(seq):
                    out.append(("key", name))
                    i += 1 + len(seq)
                    break
            else:
                if rest[:1] and 0x20 <= rest[0] < 0x7F and rest[:1] not in (b"[", b"O"):
                    out.append(("key", "alt+" + keymap_name(chr(rest[0]))))
                    i += 2
                else:
                    out.append(("key", "esc"))
                    i += 1
            continue
        if b in (0x0D, 0x0A):
            out.append(("key", "enter"))
        elif b == 0x7F or b == 0x08:
            out.append(("key", "backspace"))
        elif b == 0x09:
            out.append(("key", "tab"))
        elif 0x01 <= b <= 0x1A:
            out.append(("key", "ctrl+" + chr(0x60 + b)))
        elif 0x20 <= b < 0x7F:
            out.append(("text", chr(b)))
        # other bytes (UTF-8 etc.) are dropped: no US-layout key
        i += 1
    return out


def keymap_name(ch: str) -> str:
    """A key name parse_chord accepts for an unshifted ASCII character."""
    ch = ch.lower()
    return {"+": "equal", " ": "space"}.get(ch, ch)


def interactive(s: session.Session, stdin_fd: int, out=sys.stderr) -> None:
    import termios
    import tty

    print("m6type interactive: typing goes to the M6. Ctrl-] quits.", file=out)
    old = termios.tcgetattr(stdin_fd)
    try:
        tty.setraw(stdin_fd)
        while True:
            r, _, _ = select.select([stdin_fd], [], [], 0.25)
            s.tick()
            if not r:
                continue
            data = os.read(stdin_fd, 256)
            if not data or QUIT_BYTE in data:
                data = data.split(bytes([QUIT_BYTE]))[0]
                quitting = True
            else:
                quitting = False
            for kind, val in translate_tty_bytes(data):
                try:
                    s.text(val) if kind == "text" else s.chord(val)
                except (keymap.KeymapError, protocol.ProtocolError):
                    pass
            if quitting:
                break
    finally:
        termios.tcsetattr(stdin_fd, termios.TCSADRAIN, old)
        print("\r\nm6type: left interactive mode", file=out)


# --------------------------------------------------------------------------
# serve mode: one owner of the port; other m6type calls go through a socket

def serve(s: session.Session, sock_path: str, log=sys.stderr, stop=None) -> None:
    if os.path.exists(sock_path):
        try:
            c = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            c.connect(sock_path)
            c.close()
            raise RuntimeError(f"{sock_path}: another m6type serve is running")
        except ConnectionRefusedError:
            os.unlink(sock_path)  # stale
    os.makedirs(os.path.dirname(os.path.abspath(sock_path)), exist_ok=True)
    srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    # Bind under a temporary name and rename into place only after listen():
    # a client that sees sock_path must never meet a bound socket that is not
    # listening yet (ECONNREFUSED, which also reads as "stale" above).
    tmp_path = os.path.join(os.path.dirname(os.path.abspath(sock_path)),
                            f".{os.path.basename(sock_path)}.{os.getpid()}")
    try:
        os.unlink(tmp_path)
    except FileNotFoundError:
        pass
    old_umask = os.umask(0o177)
    try:
        srv.bind(tmp_path)
    finally:
        os.umask(old_umask)
    srv.listen(4)
    os.rename(tmp_path, sock_path)
    srv.settimeout(0.1)
    parser = action_parser()
    print(f"m6type serve: listening on {sock_path}", file=log)
    try:
        while not (stop and stop()):
            s.tick()
            try:
                conn, _ = srv.accept()
            except socket.timeout:
                continue
            with conn:
                conn.settimeout(5)
                reply = _serve_one(s, parser, conn)
                try:
                    conn.sendall((json.dumps(reply) + "\n").encode())
                except OSError:
                    pass
    finally:
        srv.close()
        try:
            os.unlink(sock_path)
        except FileNotFoundError:
            pass


def _serve_one(s: session.Session, parser, conn) -> dict:
    buf = b""
    try:
        while b"\n" not in buf and len(buf) < 65536:
            chunk = conn.recv(4096)
            if not chunk:
                break
            buf += chunk
        argv = json.loads(buf.split(b"\n")[0].decode())
        if not isinstance(argv, list) or not all(isinstance(a, str) for a in argv):
            return {"ok": False, "error": "request must be a JSON list of strings"}
        if not argv or argv[0] not in ACTIONS:
            return {"ok": False, "error": f"unknown action {argv[:1]}"}
        args = parser.parse_args(argv)
        prevalidate(args)
        run_action(s, args)
        return {"ok": True}
    except (argparse.ArgumentError, SystemExit) as e:
        return {"ok": False, "error": f"bad arguments: {e}"}
    except (keymap.KeymapError, protocol.ProtocolError, ValueError) as e:
        return {"ok": False, "error": str(e)}
    except Exception as e:  # keep serving; report
        try:
            s.release_all()
        except Exception:
            pass
        return {"ok": False, "error": f"{type(e).__name__}: {e}"}


def client(sock_path: str, argv: list[str]) -> int:
    c = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    try:
        c.connect(sock_path)
    except OSError as e:
        print(f"m6type: cannot reach serve socket {sock_path}: {e}", file=sys.stderr)
        return 2
    with c:
        c.settimeout(120)
        c.sendall((json.dumps(argv) + "\n").encode())
        buf = b""
        while b"\n" not in buf:
            chunk = c.recv(4096)
            if not chunk:
                break
            buf += chunk
    try:
        reply = json.loads(buf.decode() or "{}")
    except ValueError:
        reply = {}
    if reply.get("ok"):
        return 0
    print(f"m6type: {reply.get('error', 'no reply from serve')}", file=sys.stderr)
    return 1


# --------------------------------------------------------------------------

def global_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(
        prog="m6type",
        description="Send keyboard and pointer input to Windows on the M6 "
                    "(m6input host-feed protocol v1).",
        epilog="Actions: " + ", ".join(ACTIONS) + ", interactive, serve, decode, vectors. "
               "Use 'm6type ACTION -h' for an action's options.")
    ap.add_argument("--port", help="guest CDC port (default $M6_INPUT_PORT or "
                    f"{transport.DEFAULT_GUEST_PORT}); the proxy port is refused")
    ap.add_argument("--dry-run", "-n", action="store_true",
                    help="print the frames, open nothing, do not sleep")
    ap.add_argument("--out", help="append raw frames to this file instead of a port")
    ap.add_argument("--socket", default=os.environ.get("M6_INPUT_SOCKET"),
                    help="send the action to a running 'm6type serve' ($M6_INPUT_SOCKET)")
    ap.add_argument("--delay-ms", type=float, default=4.0, help="key press/release spacing")
    ap.add_argument("--no-hello", action="store_true", help="do not send HELLO first")
    ap.add_argument("-v", "--verbose", action="store_true")
    ap.add_argument("rest", nargs=argparse.REMAINDER)
    return ap


def _open_sink(g):
    if g.dry_run:
        return session.FakeClock(), transport.DryRunSink()
    if g.out:
        return session.Clock(), transport.FileSink(g.out)
    port = transport.guest_port(g.port)
    return session.Clock(), transport.TtySink(port, verbose=g.verbose)


def cmd_decode(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(prog="m6type decode")
    ap.add_argument("file", help="binary capture, or '-' for hex on stdin")
    a = ap.parse_args(argv)
    data = (bytes.fromhex(sys.stdin.read().replace("\n", " ")) if a.file == "-"
            else open(a.file, "rb").read())
    dec = protocol.Decoder()
    for f in dec.feed(data):
        print(f.describe())
    print(f"stats: {dec.stats}")
    return 0


def cmd_vectors(argv: list[str]) -> int:
    from . import vectors
    ap = argparse.ArgumentParser(prog="m6type vectors")
    ap.add_argument("out")
    a = ap.parse_args(argv)
    with open(a.out, "w") as f:
        json.dump(vectors.build(), f, indent=1, sort_keys=True)
        f.write("\n")
    return 0


def main(argv: list[str] | None = None) -> int:
    g = global_parser().parse_args(argv)
    rest = g.rest
    if rest and rest[0] == "--":
        rest = rest[1:]
    if not rest:
        global_parser().print_help()
        return 2
    cmd = rest[0]
    if cmd == "decode":
        return cmd_decode(rest[1:])
    if cmd == "vectors":
        return cmd_vectors(rest[1:])

    if g.socket and cmd in ACTIONS and not g.dry_run and not g.out:
        try:
            prevalidate(action_parser().parse_args(rest))  # validate locally first
        except argparse.ArgumentError as e:
            print(f"m6type: {e}", file=sys.stderr)
            return 2
        except (keymap.KeymapError, protocol.ProtocolError, ValueError) as e:
            print(f"m6type: {e}; nothing sent", file=sys.stderr)
            return 1
        return client(g.socket, rest)

    if cmd not in ACTIONS + ("interactive", "serve"):
        print(f"m6type: unknown action {cmd!r}", file=sys.stderr)
        return 2
    args = None
    serve_sock = None
    if cmd in ACTIONS:
        try:
            args = action_parser().parse_args(rest)
            prevalidate(args)
        except argparse.ArgumentError as e:
            print(f"m6type: {e}", file=sys.stderr)
            return 2
        except (keymap.KeymapError, protocol.ProtocolError, ValueError) as e:
            print(f"m6type: {e}; nothing sent", file=sys.stderr)
            return 1
    elif cmd == "serve":
        sp = argparse.ArgumentParser(prog="m6type serve")
        sp.add_argument("--socket", dest="sock", default=g.socket or DEFAULT_SOCKET)
        serve_sock = sp.parse_args(rest[1:]).sock

    try:
        clock, sink = _open_sink(g)
    except transport.PortError as e:
        print(f"m6type: {e}", file=sys.stderr)
        return 2
    s = session.Session(sink, clock, key_delay_s=g.delay_ms / 1000.0)
    rc = 0
    stopping = {"flag": False}

    def _stop(*_):
        stopping["flag"] = True

    try:
        if not g.no_hello:
            s.hello()
        if cmd == "interactive":
            interactive(s, sys.stdin.fileno())
        elif cmd == "serve":
            old = signal.signal(signal.SIGTERM, _stop)
            try:
                serve(s, serve_sock, stop=lambda: stopping["flag"])
            except KeyboardInterrupt:
                pass
            finally:
                signal.signal(signal.SIGTERM, old)
        else:
            run_action(s, args)
    except (keymap.KeymapError, protocol.ProtocolError, ValueError) as e:
        print(f"m6type: {e}", file=sys.stderr)
        rc = 1
    except transport.PortError as e:
        print(f"m6type: {e}", file=sys.stderr)
        rc = 2
    finally:
        try:
            if s.holding or cmd in ("interactive", "serve"):
                s.release_all()
        except Exception:
            pass
        sink.close()
    return rc
