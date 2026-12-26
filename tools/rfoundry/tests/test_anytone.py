# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Host tests for the AnyTone update mode (rfoundry/anytone.py) and rfoundry's commands for it: the frames, the
identity, the variant checks (a variant picked by the user, an Artery radio, a vendor set for another model), a whole
install and restore against the simulated radio, NAKs and a radio that stops answering. No serial port.

    python3 -m unittest discover -s tools/rfoundry/tests -v        (tools/ci.sh runs this)
"""
import contextlib
import copy
import io
import os
import random
import struct
import sys
import tempfile
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))

from rfoundry import anytone as at, boards, cli, manifest as mf  # noqa: E402

FAMILY = boards.by(family="anytone-update")
# the tests below use a radio with variants and a modem boot slot; test_no_variants_no_slot makes one without
B = next((b for b in FAMILY if b.variants), None)


def model_of(code):
    return B.anytone_models[code][0]


def runs_here():
    return [c for c, r in B.variant_boards.items() if r == B.id and not B.variant_blocked(c)]


def no_image():
    return [c for c, r in B.variant_boards.items() if r is None and c in B.anytone_models]


def other_board():
    return [c for c, r in B.variant_boards.items()
            if r is not None and r != B.id and c in B.anytone_models and not B.variant_blocked(c)]


def app_image(n=5000, seed=1):
    rng = random.Random(seed)
    return struct.pack("<II", 0x20010000, B.app_base | 1) + bytes(rng.getrandbits(8) for _ in range(n - 8))


def vendor_set(d, models, data, addr=None, name="FW"):
    """A vendor firmware set in directory d: .CDD (8 bytes of header, the image), .CDI, .spi naming models"""
    addr = B.app_base if addr is None else addr
    cdd = os.path.join(d, name + ".CDD")
    with open(cdd, "wb") as f:
        f.write(b"\x00" * 8 + data)
    with open(os.path.join(d, name + ".CDI"), "wb") as f:
        f.write(b"fw".ljust(256, b"\x00") + struct.pack("<III", addr, len(data), 8) + bytes(10))
    spi = struct.pack("<IHII", 0x20, 1, len(data), 0)
    spi += models[0].encode().ljust(8) + b"V208" + (models[1] if len(models) > 1 else "").encode().ljust(16) + b"V208"
    with open(os.path.join(d, name + ".spi"), "wb") as f:
        f.write(spi.ljust(51, b" "))
    return cdd


@unittest.skipIf(B is None, "no board on the anytone-update family")
class Protocol(unittest.TestCase):
    def test_frame(self):
        f = at.frame(0x08006000, b"\x01\x02")
        self.assertEqual(len(f), at.FRAME_LEN)
        self.assertEqual((f[0], f[-1]), (1, at.ACK))
        self.assertEqual(f[1:5], bytes.fromhex("00600008"))
        self.assertEqual(f[5:37], b"\x01\x02" + bytes(30))
        self.assertEqual(struct.unpack_from("<H", f, 37)[0], (0x00 + 0x60 + 0x00 + 0x08 + 1 + 2) & 0xFFFF)
        full = at.frame(0xFFFFFFFF, b"\xff" * 32)
        self.assertEqual(struct.unpack_from("<H", full, 37)[0], (0xFF * 36) & 0xFFFF)
        with self.assertRaises(ValueError):
            at.frame(0, bytes(33))

    def test_identify(self):
        self.assertEqual(at.parse_identify(b"IMODEL1\x00\x01V100\x00\x00\x06"), ("MODEL1", 1, "V100"))
        self.assertEqual(at.parse_identify(b"IMODEL2A\x02V101\x00\x00\x06")[0], "MODEL2A")
        for bad in (b"", b"X" * 16, b"IMODEL1\x00\x01V100\x00\x00\x15", b"IMODEL1\x00\x01V100\x00\x06"):
            with self.assertRaises(at.UpdateError):
                at.parse_identify(bad)

    def test_variants(self):
        for code, names in B.anytone_models.items():
            for n in names:
                self.assertEqual(at.variant_of(B, n), code)
        self.assertIsNone(at.variant_of(B, "NOPE"))
        for code in runs_here():
            self.assertEqual(at.check_install(B, model_of(code)), code)
            self.assertEqual(at.check_install(B, model_of(code), code), code)
        with self.assertRaisesRegex(at.UpdateError, "not a"):
            at.check_install(B, "NOPE")

    def test_picked_variant_mismatch(self):
        codes = list(B.anytone_models)
        if len(codes) < 2:
            self.skipTest("one variant")
        with self.assertRaisesRegex(at.UpdateError, "you said"):
            at.check_radio(B, model_of(codes[0]), codes[1])

    def test_no_image_variant_refused_but_restores(self):
        for code in no_image():
            m = model_of(code)
            with self.assertRaisesRegex(at.UpdateError, "no image|has no image|RadioFoundry has no image"):
                at.check_install(B, m)
            self.assertEqual(at.check_restore(B, m, {m}), code)
            with self.assertRaisesRegex(at.UpdateError, "refusing"):
                at.check_restore(B, m, {"OTHER"})

    def test_other_board_variant_refused_but_restores(self):
        for code in other_board():
            m = model_of(code)
            with self.assertRaisesRegex(at.UpdateError, "takes the %s image" % B.variant_boards[code]):
                at.check_install(B, m)
            self.assertEqual(at.check_restore(B, m, {m}), code)

    def test_blocked_variant_refused_but_restores(self):
        # no variant is blocked today: block one by hand, as board.toml's "blocked" would
        code = runs_here()[0]
        m = model_of(code)
        v = list(B.variants[code])
        v[2] = "not ready"
        with mock.patch.dict(B.variants, {code: v}):
            with self.assertRaisesRegex(at.UpdateError, "can't be installed on it yet: not ready"):
                at.check_install(B, m)
            self.assertEqual(at.check_restore(B, m, {m}), code)

    def test_variant_notice(self):
        # a variant's notice is shown before an install unless the variant is supported
        code = runs_here()[0]
        v = list(B.variants[code]) + [None] * 5
        for level, want in (("supported", None), ("testing", "say this"), ("bring-up", "say this")):
            with mock.patch.dict(B.variants, {code: v[:3] + [level, "say this"]}):
                self.assertEqual(B.variant_notice(code), want)
        with mock.patch.dict(B.variants, {code: v[:3]}):
            self.assertIsNone(B.variant_notice(code))

    def test_variant_confirm(self):
        # a variant's confirmation is asked before the write: --yes accepts it, no terminal or a "no" stops the install
        code = runs_here()[0]
        v = (list(B.variants[code]) + [None] * 6)[:5]
        c = {"title": "T", "points": ["p1"], "ack": "I accept"}
        args = mock.Mock(yes=False)
        with mock.patch.dict(B.variants, {code: v + [None]}):
            self.assertIsNone(B.variant_confirm(code))
            self.assertTrue(cli.accept_variant(args, B, code))
        with mock.patch.dict(B.variants, {code: v + [c]}), contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(B.variant_confirm(code), c)
            with mock.patch.object(cli, "ask_yes", return_value=False):
                self.assertFalse(cli.accept_variant(args, B, code))
            with mock.patch.object(cli, "ask_yes", return_value=True):
                self.assertTrue(cli.accept_variant(args, B, code))
            self.assertTrue(cli.accept_variant(mock.Mock(yes=True), B, code))
        self.assertIn("p1", out.getvalue())
        self.assertIn("accepted by --yes: I accept", out.getvalue())

    def test_stock_set(self):
        with tempfile.TemporaryDirectory() as d:
            data = app_image()
            names = B.anytone_models[runs_here()[0]]
            addr, got, models = at.read_stock(vendor_set(d, names, data))
            self.assertEqual((addr, got, models), (B.app_base, data, set(names)))
            os.remove(os.path.join(d, "FW.spi"))
            with self.assertRaisesRegex(at.UpdateError, "SPI"):
                at.read_stock(os.path.join(d, "FW.CDD"))
        with self.assertRaisesRegex(at.UpdateError, "entries"):
            at.stock_set(b"", bytes(at.CDI_ENTRY + 1), b"")

    def test_stock_set_of_two_images(self):
        # a set whose .CDI lists two regions (one per flash region): one image from the first, the gap erased
        names = B.anytone_models[runs_here()[0]]
        lo, hi = b"\x11" * 100, b"\x22" * 60
        entry = lambda n, a, ln, off: n.ljust(256, b"\x00") + struct.pack("<III", a, ln, off) + bytes(10)
        spi = struct.pack("<IHII", 0x20, 1, 160, 0) + names[0].encode().ljust(8) + b"V107"
        cdi = entry(b"ER_IROM2.bin", B.app_base + 0x200, len(hi), len(lo)) + entry(b"ER_IROM1.bin", B.app_base, len(lo), 0)
        addr, got, _ = at.stock_set(lo + hi, cdi, spi.ljust(51, b" "))
        self.assertEqual(addr, B.app_base)
        self.assertEqual(got, lo + b"\xff" * (0x200 - len(lo)) + hi)
        with self.assertRaisesRegex(at.UpdateError, "overlap"):
            at.stock_set(lo + hi, entry(b"a", B.app_base, len(lo), 0) + entry(b"b", B.app_base + 50, len(hi), len(lo)),
                         spi.ljust(51, b" "))
        with self.assertRaisesRegex(at.UpdateError, "too far apart"):
            at.stock_set(lo + hi, entry(b"a", B.app_base, len(lo), 0) + entry(b"b", 0xF0000000, len(hi), len(lo)),
                         spi.ljust(51, b" "))

    def test_no_variants(self):
        # a radio with no [hardware.variants] runs its own board's image on every model
        b = copy.copy(B)
        b.variants = {}
        for code in b.anytone_models:
            self.assertEqual(b.variant_boards[code], b.id)
            self.assertEqual(at.check_install(b, model_of(code)), code)

    def test_restore_set_named_by_sets(self):
        # a radio whose own firmware set's .spi names another model: [flash.anytone] sets lets that set restore
        code = next(iter(B.anytone_models))
        m = model_of(code)
        b = copy.copy(B)
        b.anytone_sets = {}
        with self.assertRaisesRegex(at.UpdateError, "refusing"):
            at.check_restore(b, m, {"OTHER"})
        b.anytone_sets = {m: ["OTHER"]}
        self.assertEqual(at.check_restore(b, m, {"OTHER"}), code)
        with self.assertRaisesRegex(at.UpdateError, "refusing"):
            at.check_restore(b, m, {"THIRD"})

    def test_check_fits_restore_end(self):
        """An install ends at flash_end, a restore at restore_end: the original firmware can be larger than
        flash_end"""
        for b in FAMILY:
            self.assertGreaterEqual(b.restore_end, b.flash_end, b.id)
            room = b.flash_end - b.app_base
            at.check_fits(b, b.app_base, bytes(room))
            with self.assertRaises(at.UpdateError):
                at.check_fits(b, b.app_base, bytes(room + 1))
            most = b.restore_end - b.app_base
            at.check_fits(b, b.app_base, bytes(most), b.restore_end)
            with self.assertRaises(at.UpdateError):
                at.check_fits(b, b.app_base, bytes(most + 1), b.restore_end)
        self.assertTrue(any(b.restore_end > b.flash_end for b in FAMILY))

    def test_write_nak_retries_and_silence(self):
        fake = at.FakeRadio(model=model_of(runs_here()[0]), nak_every=5)
        r = at.Radio(fake, log=lambda m: None, timeout=0.01)
        r.hello()
        data = app_image(1000)
        self.assertEqual(r.write(B.app_base, data), at.frames_needed(len(data)))
        self.assertTrue(fake.finished)
        self.assertEqual(fake.image()[:len(data)], data)
        silent = at.FakeRadio(silent_after=3)
        r = at.Radio(silent, log=lambda m: None, timeout=0.01)
        with self.assertRaisesRegex(at.UpdateError, "no answer"):
            r.write(B.app_base, data)
        always = at.FakeRadio(nak_every=1)
        with self.assertRaisesRegex(at.UpdateError, "NAK"):
            at.Radio(always, log=lambda m: None, timeout=0.01).write(B.app_base, data)
        # The third frame's ACK comes after the timeout, the fifth frame sent (the fourth's data) is refused: the
        # late ACK is dropped, not taken for the fourth's, so the fourth is sent again and nothing is missing
        late = at.FakeRadio(nak_every=5, late=(3, 0.015))
        r = at.Radio(late, log=lambda m: None, timeout=0.01)
        self.assertEqual(r.write(B.app_base, data), at.frames_needed(len(data)))
        self.assertEqual(late.image()[:len(data)], data)

    def test_coarse_clock_reads_every_answer(self):
        # A clock that has passed the deadline by the first check (a 15.6 ms tick, a 10 ms timeout): an answer
        # already there is still read, so the answers stay in step with the frames
        t = [0.0]

        def tick():
            t[0] += 0.0156
            return t[0]
        fake = at.FakeRadio(model=model_of(runs_here()[0]), nak_every=5)
        with mock.patch.object(at.time, "monotonic", tick):
            r = at.Radio(fake, log=lambda m: None, timeout=0.01)
            r.hello()
            data = app_image(1000)
            r.write(B.app_base, data)
        self.assertEqual(fake.image()[:len(data)], data)

    def test_restart_at_finish_is_success(self):
        # The radio restarts and drops the port before its last ACK: every frame was confirmed, so the write stands.
        # A radio that stays and says nothing at the end has failed
        data = app_image(200)
        fake = at.FakeRadio(model=model_of(runs_here()[0]), drop_at_finish=True)
        r = at.Radio(fake, log=lambda m: None, timeout=0.01)
        r.hello()
        self.assertEqual(r.write(B.app_base, data), at.frames_needed(len(data)))
        self.assertTrue(fake.finished)
        self.assertEqual(fake.image()[:len(data)], data)
        mute = at.FakeRadio(model=model_of(runs_here()[0]))
        mute.write = (lambda orig: lambda b: None if b == at.FINISH else orig(b))(mute.write)
        r = at.Radio(mute, log=lambda m: None, timeout=0.01)
        r.hello()
        self.assertRaisesRegex(at.UpdateError, "confirm the end", r.write, B.app_base, data)

    def test_hello_takes_either_answer(self):
        # The bootloader on the radio answers UPDATE with the ACK alone; QX before it is taken too, nothing else is
        for reply in (b"\x06", b"QX\x06"):
            r = at.Radio(at.FakeRadio(model=model_of(runs_here()[0]), update_reply=reply), log=lambda m: None, timeout=0.01)
            r.hello()
            self.assertEqual(r.identify()[0], model_of(runs_here()[0]))
        for reply in (b"\x15", b"QX\x15", b"Q"):
            r = at.Radio(at.FakeRadio(update_reply=reply), log=lambda m: None, timeout=0.01)
            self.assertRaises(at.UpdateError, r.hello)

    def test_hello_word_of_the_board(self):
        # [flash.anytone] hello: an update mode opened by PROGRAM answers the ACK alone; QX is its PC mode
        class Port:
            def __init__(self, reply):
                self.buf, self.sent = bytearray(reply), b""

            def write(self, b):
                self.sent += b

            def read(self, n):
                out = bytes(self.buf[:n])
                del self.buf[:n]
                return out

            def reset_input_buffer(self):
                pass
        b = copy.copy(B)
        self.assertEqual(at.hello_of(b), b"UPDATE")
        b.anytone_hello = "PROGRAM"
        self.assertEqual(at.hello_of(b), b"PROGRAM")
        p = Port(b"\x06")
        at.Radio(p, log=lambda m: None, timeout=0.01, hello=at.hello_of(b)).hello()
        self.assertEqual(p.sent, b"PROGRAM")
        for reply in (b"QX\x06", b"\x15", b""):
            r = at.Radio(Port(reply), log=lambda m: None, timeout=0.01, hello=b"PROGRAM")
            self.assertRaisesRegex(at.UpdateError, "no answer to PROGRAM", r.hello)

    def test_hello_needs_update_mode(self):
        class Mute(at.FakeRadio):
            def write(self, b):
                pass
        with self.assertRaisesRegex(at.UpdateError, "update mode"):
            at.Radio(Mute(), log=lambda m: None, timeout=0.01).hello()


class ProgramMode(unittest.TestCase):
    """The radio's PC mode: reads in pieces of at most READ_MAX, the answer's checks, END"""

    def test_request_and_answer(self):
        self.assertEqual(at.read_request(0x02540000, 16).hex(), "520254000010")
        self.assertRaises(ValueError, at.read_request, 0, 17)
        r = at.read_reply(0x02540000, b"\x01\x02")
        self.assertEqual(r.hex(), "57025400000201025b06")
        self.assertEqual(at.parse_read(0x02540000, 2, r), b"\x01\x02")
        for bad in (r[:-1], r[:-2] + b"\x00\x06", at.read_reply(0x02540010, b"\x01\x02"), b""):
            self.assertRaises(at.UpdateError, at.parse_read, 0x02540000, 2, bad)

    def test_read_across_records(self):
        data = bytes(random.Random(3).getrandbits(8) for _ in range(100))
        fake = at.FakeRadio(memory={0x02600010: data})
        p = at.Program(fake, log=lambda m: None, timeout=0.01)
        p.hello()
        seen = []
        self.assertEqual(p.read(0x02600000, 120, progress=lambda d, n: seen.append(d)),
                         b"\xff" * 16 + data + b"\xff" * 4)
        self.assertEqual(seen, [16, 32, 48, 64, 80, 96, 112, 120])
        self.assertTrue(p.end())
        self.assertTrue(fake.ended)

    def test_needs_the_stock_firmware(self):
        p = at.Program(at.FakeRadio(), log=lambda m: None, timeout=0.01)
        p.port.write = lambda b: None
        self.assertRaisesRegex(at.UpdateError, "PROGRAM", p.hello)


@unittest.skipIf(B is None, "no board on the anytone-update family")
class Commands(unittest.TestCase):
    """rfoundry flash and restore-stock against the simulated radio on the port"""

    def run_cli(self, argv, fake):
        out = io.StringIO()
        with mock.patch.object(at, "open_port", lambda port: fake), mock.patch.object(at, "TIMEOUT", 0.01), \
                contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            rc = cli.main(argv)
        return rc, out.getvalue()

    def test_flash_install_and_refusals(self):
        with tempfile.TemporaryDirectory() as d:
            img = os.path.join(d, "rfoundry.bin")
            with open(img, "wb") as f:
                f.write(app_image())
            base = ["flash", img, "--board", B.id, "--yes", "--no-reporting"]
            # the image as it is: nothing from a stock file
            fake = at.FakeRadio(model=model_of(runs_here()[0]), nak_every=11)
            rc, out = self.run_cli(base, fake)
            self.assertEqual(rc, 0, out)
            self.assertTrue(fake.finished)
            self.assertEqual(fake.image()[:len(app_image())], app_image())
            self.assertEqual(min(fake.mem), B.app_base)
            # --stock is not needed: said, and ignored
            fake = at.FakeRadio(model=model_of(runs_here()[0]))
            rc, out = self.run_cli(base + ["--stock", img], fake)
            self.assertEqual(rc, 0, out)
            self.assertIn("ignored", out)
            for code in no_image():
                fake = at.FakeRadio(model=model_of(code))
                rc, out = self.run_cli(base, fake)
                self.assertEqual(rc, 2, out)
                self.assertEqual((fake.mem, fake.finished), ({}, False))
                rc, out = self.run_cli(base + ["--variant", code],
                                       at.FakeRadio(model=model_of(runs_here()[0])))
                self.assertEqual(rc, 2, out)
                self.assertIn("you said", out)

    def test_detect_names_the_image(self):
        # a variant another board's image runs on is named with that board, not "no image"
        codes = other_board()
        self.assertTrue(codes, "the check needs a variant of another board")
        for code in codes:
            runs = B.variant_boards[code]
            rc, out = self.run_cli(["detect", "--board", B.id], at.FakeRadio(model=model_of(code)))
            self.assertEqual(rc, 0, out)
            self.assertIn("with the %s image" % runs, out)
            self.assertNotIn("no RadioFoundry image", out)

    def test_restore_stock(self):
        with tempfile.TemporaryDirectory() as d:
            data = app_image(3000, seed=4)
            for code in B.anytone_models:
                names = B.anytone_models[code]
                cdd = vendor_set(d, names, data, name="FW" + code)
                fake = at.FakeRadio(model=names[0])
                rc, out = self.run_cli(["restore-stock", cdd, "--board", B.id, "--yes"], fake)
                self.assertEqual(rc, 0, out)
                self.assertEqual(fake.image()[:len(data)], data)
                # the set of another variant: refused
                for other in B.anytone_models:
                    if other != code:
                        fake = at.FakeRadio(model=model_of(other))
                        rc, out = self.run_cli(["restore-stock", cdd, "--board", B.id, "--yes"], fake)
                        self.assertEqual(rc, 2, out)
                        self.assertEqual(fake.mem, {})


class UpdateTool(unittest.TestCase):
    """tools/anytone_update.py on a board without a modem boot slot: the application alone, with the board's hello"""

    def setUp(self):
        self.b = next((b for b in FAMILY if not b.codec_slot), None)
        if self.b is None:
            self.skipTest("no anytone-update board without a modem boot slot")
        sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(HERE)))))
        import importlib.util
        path = os.path.join(os.path.dirname(os.path.dirname(HERE)), "anytone_update.py")
        spec = importlib.util.spec_from_file_location("anytone_update", path)
        self.tool = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.tool)

    def test_refuses_application_without_bl2(self):
        """The application linked behind the BL2 is refused by both tools; the install image and a build from before
        the board had a BL2 pass"""
        boards_bl2 = [b for b in FAMILY if b.bl2]
        self.assertTrue(boards_bl2, "no anytone-update board with a BL2")
        for b in boards_bl2:
            size, sig = b.bl2

            def linked(base, n=300001):
                end = base - b.rom_base + n
                app = bytearray(app_image(n))
                struct.pack_into("<II", app, mf.APP_NEED_AT, mf.APP_MARK, 96 << 16 | (end + 1023) // 1024)
                return bytes(app)
            alone, older = linked(b.app_base + size), linked(b.app_base)
            install = sig + bytes(size - len(sig)) + alone
            for what, data, ok in (("alone", alone, False), ("older", older, True), ("install", install, True)):
                with self.subTest(board=b.id, image=what), tempfile.TemporaryDirectory() as d:
                    img = os.path.join(d, "app.bin")
                    with open(img, "wb") as f:
                        f.write(data)
                    out = io.StringIO()
                    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
                        rc = self.tool.main(["--board", b.id, img, "--dry-run"])
                        try:
                            rc2 = cli.main(["flash", img, "--board", b.id, "--dry-run", "--no-probe"])
                        except mf.ManifestError as e:
                            out.write(str(e))
                            rc2 = 1
                    self.assertEqual((rc == 0, rc2 == 0), (ok, ok), out.getvalue())
                    self.assertEqual(out.getvalue().count("_install.bin"), 0 if ok else 2, out.getvalue())

    def test_installs_application_alone(self):
        model = next(iter(self.b.anytone_models.values()))[0]
        fake = at.FakeRadio(model=model)
        app = app_image(3000)
        hellos = []
        real = at.Radio

        def radio(port, **kw):
            hellos.append(kw.get("hello"))
            return real(port, log=lambda m: None, timeout=0.01, **kw)
        with tempfile.TemporaryDirectory() as d:
            img = os.path.join(d, "app.bin")
            with open(img, "wb") as f:
                f.write(app)
            with mock.patch.object(at, "open_port", lambda port: fake), mock.patch.object(at, "Radio", radio), \
                    contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(self.tool.main(["--board", self.b.id, img, "--yes"]), 0)
        self.assertEqual(hellos, [at.hello_of(self.b)])
        self.assertTrue(fake.finished)
        self.assertEqual(min(fake.mem), self.b.app_base)
        self.assertEqual(fake.image()[:len(app)], app)


if __name__ == "__main__":
    unittest.main()
