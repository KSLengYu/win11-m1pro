# SPDX-License-Identifier: MIT
"""Unit tests for m6type (stdlib unittest). Run: tools/test.sh or
python3 -I -m unittest discover -s host/tests -t host  (from the repo root, with host/ on sys.path).
"""

import io
import json
import os
import socket
import struct
import sys
import tempfile
import threading
import time
import unittest
import zlib
from contextlib import redirect_stderr, redirect_stdout

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))

from m6type import cli, keymap, protocol as P, session, transport, vectors  # noqa: E402


class ListSink(transport.Sink):
    def __init__(self):
        self.frames = []

    def write(self, frame):
        self.frames.append(frame)

    def decoded(self):
        d = P.Decoder()
        out = d.feed(b"".join(self.frames))
        assert d.stats.ok == len(self.frames), d.stats
        return out


class TestFrame(unittest.TestCase):
    def test_layout_and_crc(self):
        f = P.encode_frame(P.KEYS, P.payload_keys(0x02, [0x04]), 0x1234)
        self.assertEqual(f[:2], b"M6")
        self.assertEqual(f[2], P.KEYS)
        self.assertEqual(f[3], 3)
        self.assertEqual(struct.unpack_from("<H", f, 4)[0], 0x1234)
        self.assertEqual(f[6:9], bytes([0x02, 0x01, 0x04]))
        self.assertEqual(struct.unpack_from("<I", f, 9)[0], zlib.crc32(f[2:9]))
        self.assertEqual(len(f), 13)

    def test_fixed_vector(self):
        # Regression literal (computed once; any change here is a wire change).
        self.assertEqual(P.encode_frame(P.HELLO, P.payload_hello(), 0).hex(),
                         "4d360104000001000000819c7be5")
        self.assertEqual(P.encode_frame(P.KEEPALIVE, b"", 6)[:6].hex(), "4d3606000600")

    def test_max_frame(self):
        f = P.encode_frame(P.KEYS, P.payload_keys(0xFF, list(range(4, 20))), 0)
        self.assertLessEqual(len(f), 72)

    def test_payload_limits(self):
        with self.assertRaises(P.ProtocolError):
            P.payload_keys(0, list(range(4, 21)))  # 17 keys
        with self.assertRaises(P.ProtocolError):
            P.payload_keys(0, [0xE0])  # modifiers are bits, not usages
        with self.assertRaises(P.ProtocolError):
            P.payload_keys(0, [0x03])
        with self.assertRaises(P.ProtocolError):
            P.payload_abs(0, 32768, 0)
        with self.assertRaises(P.ProtocolError):
            P.payload_abs(0x20, 0, 0)
        with self.assertRaises(P.ProtocolError):
            P.payload_rel(0, -32768, 0)
        with self.assertRaises(P.ProtocolError):
            P.payload_rel(0, 0, 0, wheel=128)
        with self.assertRaises(P.ProtocolError):
            P.payload_consumer(0x400)
        with self.assertRaises(P.ProtocolError):
            P.encode_frame(0x55, b"", 0)
        with self.assertRaises(P.ProtocolError):
            P.encode_frame(P.KEYS, bytes(65), 0)

    def test_keys_dedup(self):
        self.assertEqual(P.payload_keys(0, [4, 4, 5]), bytes([0, 2, 4, 5]))


class TestDecoder(unittest.TestCase):
    def test_roundtrip_bytewise(self):
        frames = [P.encode_frame(P.ABS, P.payload_abs(1, 100, 200, -3, 4), 7),
                  P.encode_frame(P.KEYS, P.payload_keys(0, [0x28]), 8)]
        d = P.Decoder()
        got = []
        for b in b"".join(frames):
            got += d.feed(bytes([b]))
        self.assertEqual([f.ftype for f in got], [P.ABS, P.KEYS])
        self.assertEqual(got[0].fields(), {"buttons": 1, "x": 100, "y": 200, "wheel": -3, "pan": 4})
        self.assertEqual(d.stats.seq_gaps, 0)

    def test_resync_after_bad_crc(self):
        good = P.encode_frame(P.KEEPALIVE, b"", 1)
        bad = bytearray(P.encode_frame(P.KEYS, P.payload_keys(0, [4]), 0))
        bad[7] ^= 0xFF
        d = P.Decoder()
        out = d.feed(bytes(bad) + good)
        self.assertEqual([f.ftype for f in out], [P.KEEPALIVE])
        self.assertEqual(d.stats.bad_crc, 1)

    def test_seq_gap_counted_not_enforced(self):
        d = P.Decoder()
        out = d.feed(P.encode_frame(P.KEEPALIVE, b"", 1) + P.encode_frame(P.KEEPALIVE, b"", 5))
        self.assertEqual(len(out), 2)
        self.assertEqual(d.stats.seq_gaps, 1)

    def test_fuzz_never_raises_and_finds_embedded(self):
        import random
        rng = random.Random(1234)
        good = P.encode_frame(P.REL, P.payload_rel(0, 5, -5), 42)
        for _ in range(300):
            noise = bytes(rng.randrange(256) for _ in range(rng.randrange(0, 120)))
            d = P.Decoder()
            out = d.feed(noise + good)
            self.assertTrue(any(f.ftype == P.REL and f.seq == 42 for f in out) or
                            # noise may end with a sync + plausible header that swallows
                            # bytes; feeding more good frames must recover
                            any(f.seq == 42 for f in d.feed(good * 3)))

    def test_vectors_file_matches_generator(self):
        path = os.path.join(os.path.dirname(os.path.dirname(HERE)), "protocol", "vectors.json")
        with open(path) as f:
            on_disk = json.load(f)
        self.assertEqual(on_disk, json.loads(json.dumps(vectors.build())))


class TestKeymap(unittest.TestCase):
    def test_text(self):
        self.assertEqual(keymap.char_to_key("a"), (0, 0x04))
        self.assertEqual(keymap.char_to_key("A"), (keymap.MOD_LSHIFT, 0x04))
        self.assertEqual(keymap.char_to_key("!"), (keymap.MOD_LSHIFT, 0x1E))
        self.assertEqual(keymap.char_to_key("0"), (0, 0x27))
        self.assertEqual(keymap.char_to_key("\n"), (0, 0x28))
        self.assertEqual(keymap.char_to_key("~"), (keymap.MOD_LSHIFT, 0x35))
        self.assertEqual(keymap.char_to_key("|"), (keymap.MOD_LSHIFT, 0x31))
        self.assertEqual(keymap.char_to_key('"'), (keymap.MOD_LSHIFT, 0x34))

    def test_all_printable_ascii_mapped(self):
        for c in range(0x20, 0x7F):
            keymap.char_to_key(chr(c))

    def test_refuses_non_ascii(self):
        for ch in ("é", "€", "\x00", "\x7f"):
            with self.assertRaises(keymap.KeymapError):
                keymap.char_to_key(ch)

    def test_chords(self):
        self.assertEqual(keymap.parse_chord("ctrl+alt+del"),
                         (keymap.MOD_LCTRL | keymap.MOD_LALT, [0x4C]))
        self.assertEqual(keymap.parse_chord("win+r"), (keymap.MOD_LGUI, [0x15]))
        self.assertEqual(keymap.parse_chord("Alt+F4"), (keymap.MOD_LALT, [0x3D]))
        self.assertEqual(keymap.parse_chord("enter"), (0, [0x28]))
        self.assertEqual(keymap.parse_chord("shift"), (keymap.MOD_LSHIFT, []))
        self.assertEqual(keymap.parse_chord("0x2c"), (0, [0x2C]))
        self.assertEqual(keymap.parse_chord("f13"), (0, [0x68]))
        for bad in ("", "ctrl+", "foo", "ctrl++a", "0xe0", " a"):
            with self.assertRaises(keymap.KeymapError, msg=bad):
                keymap.parse_chord(bad)


class TestSession(unittest.TestCase):
    def mk(self):
        sink = ListSink()
        return session.Session(sink, session.FakeClock()), sink

    def test_text_press_release_pairs(self):
        s, sink = self.mk()
        s.text("hI")
        f = [x.fields() for x in sink.decoded()]
        self.assertEqual(f, [
            {"modifiers": 0, "usages": [0x0B]}, {"modifiers": 0, "usages": []},
            {"modifiers": 2, "usages": [0x0C]}, {"modifiers": 0, "usages": []}])
        self.assertFalse(s.holding)
        self.assertAlmostEqual(sum(s.clock.slept), 4 * 0.004)

    def test_chord_order(self):
        s, sink = self.mk()
        s.chord("ctrl+alt+del")
        f = [x.fields() for x in sink.decoded()]
        self.assertEqual(f, [
            {"modifiers": 5, "usages": []}, {"modifiers": 5, "usages": [0x4C]},
            {"modifiers": 5, "usages": []}, {"modifiers": 0, "usages": []}])

    def test_keepalive_while_held(self):
        s, sink = self.mk()
        s.chord("shift+a", hold_s=1.6)
        types = [x.ftype for x in sink.decoded()]
        self.assertEqual(types.count(P.KEEPALIVE), 3)  # at about 0.5, 1.0 and 1.5 s
        # No silence longer than the keepalive period while something was held.
        self.assertLessEqual(max(s.clock.slept), P.KEEPALIVE_PERIOD_S + 1e-9)

    def test_no_keepalive_when_idle(self):
        s, sink = self.mk()
        s.wait(5)
        self.assertEqual(sink.frames, [])

    def test_click_without_position_uses_relative(self):
        s, sink = self.mk()
        s.click("right")
        f = sink.decoded()
        self.assertEqual([x.ftype for x in f], [P.REL, P.REL])
        self.assertEqual([x.fields()["buttons"] for x in f], [2, 0])

    def test_double_click_at(self):
        s, sink = self.mk()
        s.click("left", at=(100, 200), count=2)
        f = sink.decoded()
        self.assertEqual([x.ftype for x in f], [P.ABS] * 5)
        self.assertEqual([x.fields()["buttons"] for x in f], [0, 1, 0, 1, 0])
        self.assertTrue(all((x.fields()["x"], x.fields()["y"]) == (100, 200) for x in f))

    def test_drag_ends_released(self):
        s, sink = self.mk()
        s.drag(0, 0, 1000, 2000, steps=4)
        f = sink.decoded()
        self.assertEqual(f[-1].fields()["buttons"], 0)
        self.assertEqual((f[-1].fields()["x"], f[-1].fields()["y"]), (1000, 2000))
        self.assertFalse(s.holding)

    def test_scroll_and_rel_split(self):
        s, sink = self.mk()
        s.scroll(-300)
        self.assertEqual([x.fields()["wheel"] for x in sink.decoded()], [-127, -127, -46])
        s2, sink2 = self.mk()
        s2.move_rel(40000, 0)
        self.assertEqual([x.fields()["dx"] for x in sink2.decoded()], [32767, 40000 - 32767])

    def test_coords(self):
        self.assertEqual(session.norm_to_abs(0.0), 0)
        self.assertEqual(session.norm_to_abs(1.0), 32767)
        self.assertEqual(session.px_to_abs(3023, 3024), 32767)
        self.assertEqual(session.px_to_abs(0, 3024), 0)
        with self.assertRaises(ValueError):
            session.px_to_abs(3024, 3024)
        with self.assertRaises(ValueError):
            session.norm_to_abs(-0.1)

    def test_seq_wraps(self):
        s, sink = self.mk()
        s.seq = 0xFFFF
        s.send(P.KEEPALIVE)
        s.send(P.KEEPALIVE)
        self.assertEqual([x.seq for x in sink.decoded()], [0xFFFF, 0])


class TestTransport(unittest.TestCase):
    def test_refuses_proxy_and_alias(self):
        with tempfile.TemporaryDirectory() as d:
            proxy = os.path.join(d, "proxy")
            open(proxy, "w").close()
            alias = os.path.join(d, "guest-alias")
            os.symlink(proxy, alias)
            with self.assertRaises(transport.PortError):
                transport.check_port(alias, [proxy])
            with self.assertRaises(transport.PortError):
                transport.check_port(proxy, [proxy])
            other = os.path.join(d, "guest")
            open(other, "w").close()
            self.assertEqual(transport.check_port(other, [proxy]), os.path.realpath(other))

    def test_refuses_proxy_name(self):
        with self.assertRaises(transport.PortError):
            transport.check_port("/dev/cu.usbmodemP_01", [])

    def test_tty_sink_refuses_regular_file(self):
        with tempfile.NamedTemporaryFile() as f:
            with self.assertRaises(transport.PortError):
                transport.TtySink(f.name, proxies=[])

    def test_tty_sink_on_pty_binary_clean(self):
        import termios
        master, slave = os.openpty()
        try:
            name = os.ttyname(slave)
            attrs = termios.tcgetattr(slave)
            attrs[1] |= termios.OPOST | termios.ONLCR  # worst case: LF -> CRLF mapping on
            attrs[2] |= termios.HUPCL
            termios.tcsetattr(slave, termios.TCSANOW, attrs)
            sink = transport.TtySink(name, proxies=[])
            frame = P.encode_frame(P.ABS, P.payload_abs(0, 0x0A0A, 0x0D0A), 1)  # LF/CR bytes inside
            sink.write(frame)
            sink.close()
            got = b""
            while len(got) < len(frame):
                got += os.read(master, 256)
            self.assertEqual(got, frame)
            after = termios.tcgetattr(slave)
            self.assertFalse(after[1] & termios.OPOST)
            self.assertFalse(after[2] & termios.HUPCL)
        finally:
            os.close(master)
            os.close(slave)

    def test_tty_sink_makes_the_port_raw(self):
        # The guest's COM0 output arrives on the same tty (the pty master here plays the
        # device). In cooked mode the line discipline would echo it back into the carrier's
        # input feed, and IXON would let a 0x13 in it stop our writes.
        import select
        import termios
        master, slave = os.openpty()
        try:
            name = os.ttyname(slave)
            attrs = termios.tcgetattr(slave)
            attrs[0] |= termios.IXON | termios.ICRNL
            attrs[3] |= termios.ECHO | termios.ICANON | termios.ISIG | termios.IEXTEN
            attrs[2] |= termios.HUPCL
            termios.tcsetattr(slave, termios.TCSANOW, attrs)
            sink = transport.TtySink(name, proxies=[])
            after = termios.tcgetattr(slave)
            for bit in ("ECHO", "ECHONL", "ICANON", "ISIG", "IEXTEN"):
                self.assertFalse(after[3] & getattr(termios, bit), bit)
            for bit in ("IXON", "IXOFF", "ICRNL", "INLCR", "ISTRIP"):
                self.assertFalse(after[0] & getattr(termios, bit), bit)
            self.assertFalse(after[2] & termios.HUPCL)
            self.assertEqual(after[2] & termios.CSIZE, termios.CS8)
            # Guest output, including a valid frame, an XOFF and a CR: nothing comes back.
            guest = P.encode_frame(P.KEYS, P.payload_keys(0x08, [0x15]), 7) + b"\x13log\r\n"
            os.write(master, guest)
            r, _, _ = select.select([master], [], [], 0.2)
            self.assertEqual(r, [], "the tty echoed guest output back towards the carrier")
            # And our writes still flow after the XOFF byte.
            frame = P.encode_frame(P.KEEPALIVE, b"", 8)
            sink.write(frame)
            got = b""
            while len(got) < len(frame):
                got += os.read(master, 256)
            self.assertEqual(got, frame)
            sink.close()
        finally:
            os.close(master)
            os.close(slave)

    def test_guest_port_env(self):
        old = os.environ.get("M6_INPUT_PORT")
        os.environ["M6_INPUT_PORT"] = "/dev/null-guest"
        try:
            self.assertEqual(transport.guest_port(None), "/dev/null-guest")
            self.assertEqual(transport.guest_port("/dev/x"), "/dev/x")
        finally:
            if old is None:
                del os.environ["M6_INPUT_PORT"]
            else:
                os.environ["M6_INPUT_PORT"] = old


class TestCli(unittest.TestCase):
    def run_cli(self, argv):
        out, err = io.StringIO(), io.StringIO()
        with redirect_stdout(out), redirect_stderr(err):
            rc = cli.main(argv)
        return rc, out.getvalue(), err.getvalue()

    def test_dry_run_text(self):
        rc, out, _ = self.run_cli(["--dry-run", "text", r"ok\n"])
        self.assertEqual(rc, 0)
        lines = out.strip().splitlines()
        self.assertIn("HELLO", lines[0])
        self.assertEqual(len(lines), 1 + 6)
        self.assertIn("keys=[28]", lines[5])

    def test_refusal_sends_nothing(self):
        rc, out, err = self.run_cli(["--dry-run", "text", "naïve"])
        self.assertEqual(rc, 1)
        self.assertEqual(out, "")
        self.assertIn("nothing sent", err)

    def test_out_file(self):
        with tempfile.TemporaryDirectory() as d:
            p = os.path.join(d, "frames.bin")
            rc, _, _ = self.run_cli(["--out", p, "--delay-ms", "0", "key", "win+r"])
            self.assertEqual(rc, 0)
            dec = P.Decoder()
            with open(p, "rb") as fh:
                fr = dec.feed(fh.read())
            self.assertEqual(fr[0].ftype, P.HELLO)
            self.assertEqual(fr[-1].fields(), {"modifiers": 0, "usages": []})

    def test_proxy_port_refused(self):
        rc, _, err = self.run_cli(["--port", "/dev/cu.usbmodemP_01", "text", "x"])
        self.assertEqual(rc, 2)
        self.assertIn("proxy", err)

    def test_translate_tty_bytes(self):
        t = cli.translate_tty_bytes
        self.assertEqual(t(b"a\r"), [("text", "a"), ("key", "enter")])
        self.assertEqual(t(b"\x1b[A\x1b[3~"), [("key", "up"), ("key", "delete")])
        self.assertEqual(t(b"\x03"), [("key", "ctrl+c")])
        self.assertEqual(t(b"\x1bx"), [("key", "alt+x")])
        self.assertEqual(t(b"\x1b"), [("key", "esc")])
        self.assertEqual(t(b"\x7f"), [("key", "backspace")])
        self.assertEqual(t("é".encode()), [])

    def test_serve_and_client(self):
        with tempfile.TemporaryDirectory() as d:
            sock = os.path.join(d, "m6.sock")
            sink = ListSink()
            s = session.Session(sink, session.FakeClock())
            stop = threading.Event()
            th = threading.Thread(target=cli.serve, args=(s, sock),
                                  kwargs={"log": io.StringIO(), "stop": stop.is_set})
            th.start()
            try:
                for _ in range(100):
                    if os.path.exists(sock):
                        break
                    time.sleep(0.01)
                self.assertEqual(oct(os.stat(sock).st_mode & 0o777), "0o600")
                err = io.StringIO()
                with redirect_stderr(err):
                    self.assertEqual(cli.client(sock, ["key", "enter"]), 0)
                    self.assertEqual(cli.client(sock, ["text", "é"]), 1)
                    self.assertEqual(cli.client(sock, ["interactive"]), 1)
                self.assertIn("US-layout", err.getvalue())
            finally:
                stop.set()
                th.join(5)
            self.assertFalse(os.path.exists(sock))
            f = [x.fields() for x in sink.decoded()]
            self.assertEqual(f, [{"modifiers": 0, "usages": [0x28]}, {"modifiers": 0, "usages": []}])


if __name__ == "__main__":
    unittest.main()
