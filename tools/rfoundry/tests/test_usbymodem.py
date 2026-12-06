# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The vendor USB protocol (rfoundry/usbymodem.py, family usb-ymodem) against the fake radio (rfoundry/fakeymodem.py):
the read-only session, the bootloader's update, and every safety gate. No USB device is opened.

    python3 -m unittest discover -s tools/rfoundry/tests -v        (tools/ci.sh runs this)
"""
import contextlib
import io
import json
import os
import struct
import sys
import tempfile
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import home  # noqa: E402,F401 (the settings folder in a temporary folder)
from rfoundry import boards, cli, fakeymodem, usbymodem as ym  # noqa: E402

ROOT = os.path.normpath(os.path.join(HERE, "..", "..", ".."))

# A board on the family: two 16 KB sectors below the image, as the vendor bootloader and its configuration block
TABLE = {"vid": 0x0483, "pid": 0x5780, "read_base": 0x08004000, "load_base": 0x08008000,
         "image": [0x9EF00, 0xF7000], "sp": [0x20000000, 0x20020000],
         "models": [{"name": "MODEL-A", "length_bytes": 1, "chunk": 40, "skip_items": [15]},
                    {"name": "MODEL-B", "length_bytes": 2, "chunk": 256}],
         "loaders": ["LOADER-V1"], "refuse_loaders": {"BRICK-V2": "it breaks radios (hardware-x.md 10.1)"},
         "firmware": ["L02", "02.02."], "refuse_firmware": {"L05": "goes with the bad bootloader (hardware-x.md 10.1)"}}


def entry():
    """A registry entry of a board on the family, from a real one's map (any board with app_base 0x08008000 would do;
    the fixture names nothing but itself)."""
    with open(boards.REGISTRY, encoding="utf-8") as f:
        e = next(e for e in json.load(f)["boards"].values() if e["app_base"] == 0x08008000)
    e = dict(e, id="ymtest", name="Test radio", family="usb-ymodem", link="usb", ymodem=json.loads(json.dumps(TABLE)),
             spi_size=0x1000000, protect=[], debuglink_names=["Test radio"], codec_stock=[],
             codec={"id": None, "windows": None, "installed": [], "sources": []}, codec_code=None)
    return e


def board(**over):
    e = entry()
    y = dict(e["ymodem"], **over.pop("ymodem", {}))
    e.update(over, ymodem=y)
    return boards.Board(e)


B = board()


def app_image(n=0x30000, base=0x08008000):
    vec = struct.pack("<IIII", 0x2001FFFC, base | 0x1C1, base | 0x201, base | 0x203)
    return vec + bytes((i * 7 + 3) & 0xFF for i in range(n - len(vec)))


def radio(mode="normal", **kw):
    return fakeymodem.FakeRadio(B, mode, **kw)


def run_cli(argv):
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        rc = cli.main(argv)
    return rc, out.getvalue(), err.getvalue()


class Wire(unittest.TestCase):
    def test_crc16_xmodem(self):
        self.assertEqual(ym.crc16(b"123456789"), 0x31C3)		# the CRC catalog's check value
        self.assertEqual(ym.crc_bytes(b"123456789"), b"\x31\xC3")	# high byte first

    def test_header(self):
        h = ym.header("/some/where/rf image.bin", 0x9F000)
        self.assertEqual(len(h), ym.HEADER_LEN)
        self.assertEqual(h[:2], b"\x00\xFF")
        self.assertEqual(h[2:].split(b"\x00")[:2], [b"rf_image.bin", str(0x9F000).encode()])
        self.assertEqual(h[2 + len("rf_image.bin") + 1 + 6:], b"\x00" * (128 - 19))
        long = ym.header("x" * 300, 10 ** 6)
        self.assertEqual(len(long), ym.HEADER_LEN)
        self.assertIn(b"\x00" + b"1000000", long)


class Image(unittest.TestCase):
    def test_padding_to_4k_and_the_smallest_size(self):
        raw = app_image(0x30000 + 5)
        img = ym.prepare_image(B, raw)
        self.assertEqual(len(img), 0x9F000)			# 0x9EF00 rounded up to 4 KB
        self.assertEqual(img[:len(raw)], raw)
        self.assertEqual(set(img[len(raw):]), {0xFF})
        big = app_image(0xA0001)
        self.assertEqual(len(ym.prepare_image(B, big)), 0xA1000)

    def test_header_length_is_the_file_before_the_4k_padding(self):
        # the vendor tool's pair: the header has the file's length (at least the smallest image), the blocks that
        # length padded to 4 KB. A small image counts as a file of the smallest size
        raw = app_image(0x30000 + 5)
        self.assertEqual(ym.file_length(B, raw), 0x9EF00)
        self.assertEqual(len(ym.prepare_image(B, raw)), 0x9F000)
        big = app_image(0xA0001)
        self.assertEqual(ym.file_length(B, big), 0xA0001)
        self.assertEqual(len(ym.prepare_image(B, big)), 0xA1000)
        exact = app_image(0xF7000)
        self.assertEqual((ym.file_length(B, exact), len(ym.prepare_image(B, exact))), (0xF7000, 0xF7000))

    def test_too_big(self):
        with self.assertRaisesRegex(ym.Refused, "more than the bootloader takes"):
            ym.prepare_image(B, app_image(0xF7001))

    def test_vector_table(self):
        raw = bytearray(app_image())
        struct.pack_into("<I", raw, 0, 0x20020000)		# the stack pointer the bootloader refuses
        with self.assertRaisesRegex(ym.Refused, "stack pointer"):
            ym.prepare_image(B, bytes(raw))
        raw = bytearray(app_image())
        struct.pack_into("<I", raw, 4, 0x080001C1)		# an image built for another base
        with self.assertRaisesRegex(ym.Refused, "reset vector"):
            ym.prepare_image(B, bytes(raw))
        raw = bytearray(app_image())
        struct.pack_into("<I", raw, 8, 0x08008200)		# not Thumb
        with self.assertRaisesRegex(ym.Refused, "NMI"):
            ym.prepare_image(B, bytes(raw))

    def test_load_base_must_be_the_application(self):
        # a table whose loader writes below the image (into the configuration block): refused
        with self.assertRaisesRegex(ym.Refused, "writes from 0x08004000"):
            ym.prepare_image(board(ymodem={"load_base": 0x08004000}), app_image(base=0x08004000))

    def test_sectors_0_and_1_are_never_in_the_area(self):
        # a board whose image would start in sector 1 overlaps what the registry protects below the application
        e = entry()
        e.update(app_base=0x08004000, protected=[[0x08000000, 0x08008000]])
        e["ymodem"]["load_base"] = 0x08004000
        with self.assertRaisesRegex(ym.Refused, "overlaps the protected 0x08000000..0x08007FFF"):
            ym.prepare_image(boards.Board(e), app_image(base=0x08004000))

    def test_protected_region_in_the_erase_area(self):
        # the loader's erase extent is not known: a [[flash.protect]] region anywhere past load_base refuses
        p = {"mem": "progmem", "start": 0xF0000, "end": 0x100000, "what": "factory data (hardware-x.md 8.1)"}
        with self.assertRaisesRegex(ym.Refused, "protected region.*factory data"):
            ym.prepare_image(board(protect=[p]), app_image())


class Readout(unittest.TestCase):
    """A stock application readout written back: the trailing 0xFF cut to a size the bootloader takes. Synthetic
    readouts only."""

    def readout(self, data_len, area=0xF8000):
        raw = app_image(data_len)
        return raw + b"\xFF" * (area - len(raw))

    def test_trailing_ff_trimmed(self):
        r = self.readout(0xC0000)
        self.assertEqual(len(r), 0xF8000)			# app_base to the end of flash: above the 0xF7000 maximum
        raw = ym.trim_readout(B, r)
        self.assertEqual(len(raw), len(r[:0xC0000].rstrip(b"\xFF")))
        self.assertEqual(raw, r[:len(raw)])
        img = ym.prepare_image(B, raw)
        self.assertEqual(img, r[:len(img)])			# the same flash once written: the padding is 0xFF again
        self.assertEqual(set(r[len(img):]), {0xFF})

    def test_small_readout_is_padded_to_the_smallest_image(self):
        raw = ym.trim_readout(B, self.readout(0x30000))
        self.assertEqual(ym.file_length(B, raw), 0x9EF00)
        self.assertEqual(len(ym.prepare_image(B, raw)), 0x9F000)

    def test_largest(self):
        raw = ym.trim_readout(B, self.readout(0xF7000))
        self.assertEqual(len(ym.prepare_image(B, raw)), 0xF7000)

    def test_data_in_the_last_4k_is_refused(self):
        r = bytearray(self.readout(0xC0000))
        r[0xF7000] = 0x00					# past the largest image the bootloader takes
        with self.assertRaisesRegex(ym.Refused, "past the largest image"):
            ym.trim_readout(B, bytes(r))

    def test_not_a_readout_of_the_area(self):
        with self.assertRaisesRegex(ym.Refused, "more than the application area"):
            ym.trim_readout(B, self.readout(0x30000, area=0xF8000 + 0x4000))	# the configuration block in front
        with self.assertRaisesRegex(ym.Refused, "all 0xFF"):
            ym.trim_readout(B, b"\xFF" * 0xF8000)
        # a readout that starts elsewhere (the configuration block first) has no vector table: prepare_image refuses
        cfg = bytes(0x4000) + self.readout(0x30000, area=0xF4000)
        with self.assertRaisesRegex(ym.Refused, "stack pointer"):
            ym.prepare_image(B, ym.trim_readout(B, cfg))


class Gates(unittest.TestCase):
    def test_loader_names(self):
        ym.check_loader(B, "LOADER-V1")
        with self.assertRaisesRegex(ym.Refused, "BRICK-V2: it breaks radios"):
            ym.check_loader(B, "BRICK-V2")
        for other in ("LOADER-V2", "", "LOADER-V1x", "?"):
            with self.assertRaisesRegex(ym.Refused, "not one rfoundry knows"):
                ym.check_loader(B, other)

    def test_firmware(self):
        ym.check_firmware(B, "MODEL-B", "L02.02.001")
        ym.check_firmware(B, "MODEL-A", "02.02.023")
        with self.assertRaisesRegex(ym.Refused, "model 'OTHER'"):
            ym.check_firmware(B, "OTHER", "L02.02.001")
        with self.assertRaisesRegex(ym.Refused, "goes with the bad bootloader"):
            ym.check_firmware(B, "MODEL-B", "L05.00.05")
        for v in ("2.2.019", "", None):
            with self.assertRaisesRegex(ym.Refused, "unrecognized"):
                ym.check_firmware(B, "MODEL-B", v)

    def test_no_table(self):
        with self.assertRaisesRegex(ym.Refused, "no \\[flash.ymodem\\]"):
            ym.table(type("X", (), {"name": "X", "ymodem": None})())


class Session(unittest.TestCase):
    def open(self, **kw):
        r = radio(**kw)
        s = ym.StockSession(r, B)
        s.open()
        return r, s

    def test_identity_and_map(self):
        for model, chunk in (("MODEL-A", 40), ("MODEL-B", 256)):
            r, s = self.open(model=model)
            self.assertEqual((s.model, s.fmt["chunk"]), (model, chunk))
            self.assertEqual(s.version(), "L02.02.001")
            self.assertEqual(s.codeplug, (0x001000, 0x0FAFFF))
            self.assertEqual(s.area(14), (0x145000, 0x14AFFF))
            self.assertEqual(s.custom[0x20][1], 0xFF)
            s.close()
            self.assertTrue(r.restarted)
            self.assertEqual(r.writes, [])

    def test_reads(self):
        for model in ("MODEL-A", "MODEL-B"):
            r, s = self.open(model=model, spi={0x1000 + i: i & 0xFF for i in range(600)})
            cfg = s.read_progmem(0x08004000, 0x4000)
            self.assertEqual(cfg, bytes(r.flash[0x4000:0x8000]))
            app = s.read_progmem(0x08008000, 0x123)
            self.assertEqual(app, bytes(r.flash[0x8000:0x8123]))
            self.assertEqual(s.read_spi(0x1000, 700), bytes(i & 0xFF for i in range(600)) + b"\xFF" * 100)
            self.assertEqual(r.writes, [])
            # every command the host sent is a session command, a read, an info query or an ACK
            for c in r.commands:
                self.assertTrue(c in (b"PSEARCH", b"PASSSTA", b"SYSINFO", b"\x06", b"\x02")
                                or c.startswith(b"\xFF\xFF\xFF\xFF\x0C") or c[0] in ym.READ_COMMANDS, c)

    def test_the_bootloader_sector_cant_be_read(self):
        r, s = self.open()
        for addr, n in ((0x08000000, 16), (0x08003FFF, 2), (0x080FFFF0, 0x20)):
            with self.assertRaises(ValueError):
                s.read_progmem(addr, n)
        with self.assertRaises(ValueError):
            s.read_spi(0xFFFFF0, 0x20)

    def test_no_write_command_can_be_framed(self):
        r, s = self.open()
        for cmd in (0x57, 0x54, 0x45, 0x00):			# 'W' SPI write, 'T' time, 'E', anything else
            with self.assertRaisesRegex(ym.Refused, "never writes"):
                s._frame(cmd, (0, 0, 0), 1)
        self.assertFalse(any(n.startswith("write") or n.startswith("set") for n in dir(s)))

    def test_refusals(self):
        with self.assertRaisesRegex(ym.Refused, "model 'XYZ1702'"):
            self.open(model="XYZ1702")
        with self.assertRaisesRegex(ym.Refused, "password"):
            self.open(password=True)
        with self.assertRaisesRegex(ym.Refused, "item 13 at 0x20"):
            self.open(custom20=bytes(10))

    def test_bootloader_doesnt_answer_the_session(self):
        with self.assertRaisesRegex(ym.ProtocolError, "no answer to PSEARCH"):
            ym.StockSession(radio("loader"), B).open()


class Update(unittest.TestCase):
    def test_install(self):
        r = radio("loader")
        before = bytes(r.flash[:0x8000])
        img = ym.prepare_image(B, app_image(0x30000))
        ld = ym.Loader(r, B)
        self.assertEqual(ld.handshake(), "LOADER-V1")
        done = []
        ld.install(img, "rf.bin", lambda d, t: done.append(d))
        self.assertTrue(r.done and r.erased)
        self.assertEqual(r.violations, [])
        self.assertEqual(r.length_in_header(), ("rf.bin", len(img)))
        self.assertEqual(len(r.blocks), len(img) // 1024)		# more than 256: block numbers wrap
        self.assertEqual(bytes(r.flash[0x8000:0x8000 + len(img)]), img)
        self.assertEqual(bytes(r.flash[:0x8000]), before)		# sectors 0 and 1 kept
        self.assertEqual(done[-1], len(img) // 1024)

    def test_install_with_the_file_length(self):
        r = radio("loader")
        raw = app_image(0x30000)
        img = ym.prepare_image(B, raw)
        ld = ym.Loader(r, B)
        ld.handshake()
        ld.install(img, "rf.bin", length=ym.file_length(B, raw))
        self.assertTrue(r.done)
        self.assertEqual(r.violations, [])
        self.assertEqual(r.length_in_header(), ("rf.bin", 0x9EF00))
        self.assertEqual(len(r.blocks) * 1024, 0x9F000)

    def test_install_refuses_a_length_that_isnt_the_images(self):
        img = ym.prepare_image(B, app_image(0x30000))
        for n in (len(img) + 1, len(img) - 4096, 0):
            r = radio("loader")
            ld = ym.Loader(r, B)
            ld.handshake()
            with self.assertRaisesRegex(ym.Refused, "header's length"):
                ld.install(img, "rf.bin", length=n)
            self.assertFalse(r.erased)

    def test_identify_changes_nothing(self):
        r = radio("loader")
        before = bytes(r.flash)
        self.assertEqual(ym.Loader(r, B).identify(), "LOADER-V1")
        self.assertEqual(bytes(r.flash), before)
        self.assertNotIn(b"E\x00\x00\x00\x00", r.commands)

    def test_refused_and_unknown_bootloaders_are_never_erased(self):
        for name, why in (("BRICK-V2", "it breaks radios"), ("SOMETHING-V9", "not one rfoundry knows")):
            r = radio("loader", loader=name)
            before = bytes(r.flash)
            ld = ym.Loader(r, B)
            with self.assertRaisesRegex(ym.Refused, why):
                ld.handshake()
            with self.assertRaisesRegex(ym.Refused, "no accepted bootloader handshake"):
                ld.install(ym.prepare_image(B, app_image()))
            self.assertFalse(r.erased)
            self.assertEqual(bytes(r.flash), before)
            self.assertEqual(r.commands, [b"R", b"M\x00\x00\x00\x01", b"\x06"])

    def test_install_needs_a_handshake_and_a_prepared_image(self):
        r = radio("loader")
        with self.assertRaisesRegex(ym.Refused, "handshake"):
            ym.Loader(r, B).install(ym.prepare_image(B, app_image()))
        ld = ym.Loader(r, B)
        ld.handshake()
        with self.assertRaisesRegex(ym.Refused, "4 KB"):
            ld.install(app_image(0x30001))
        self.assertFalse(r.erased)

    def test_normal_mode_doesnt_answer_the_handshake(self):
        with self.assertRaisesRegex(ym.ProtocolError, "no answer"):
            ym.Loader(radio("normal"), B).identify()


# Linux only: usblp and /sys exist only there, and the fixture's interface directories (1-2:1.0) hold a ':' that a
# Windows path can't
@unittest.skipIf(os.name == "nt", "a Linux sysfs fixture: its interface names hold ':', which Windows paths refuse")
class Usblp(unittest.TestCase):
    def test_bound_interfaces_from_sysfs(self):
        with tempfile.TemporaryDirectory() as root:
            drv = os.path.join(root, "bus", "usb", "drivers", "usblp")
            os.makedirs(drv)
            for dev, ids in (("1-2", ("0483", "5780")), ("3-1.4", ("04b8", "0005"))):
                d = os.path.join(root, "bus", "usb", "devices", dev)
                os.makedirs(d)
                for k, v in zip(("idVendor", "idProduct"), ids):
                    with open(os.path.join(d, k), "w") as f:
                        f.write(v + "\n")
                os.makedirs(os.path.join(drv, dev + ":1.0"))
            for n in ("bind", "unbind", "module"):
                open(os.path.join(drv, n), "w").close()
            self.assertEqual(ym.usblp_bound(0x0483, 0x5780, root), ["1-2:1.0"])
            self.assertEqual(ym.usblp_bound(0x0483, 0xDF11, root), [])
            text = ym.unbind_help(0x0483, 0x5780, ["1-2:1.0"])
            self.assertIn("echo -n 1-2:1.0 | sudo tee /sys/bus/usb/drivers/usblp/unbind", text)
            self.assertIn("modprobe -r usblp", text)
            self.assertIn("doesn't change your system", text)
        self.assertEqual(ym.usblp_bound(0x0483, 0x5780, "/nonexistent"), [])

    def test_detect_explains_and_changes_nothing(self):
        with tempfile.TemporaryDirectory() as root:
            drv = os.path.join(root, "bus", "usb", "drivers", "usblp")
            os.makedirs(os.path.join(drv, "1-2:1.0"))
            d = os.path.join(root, "bus", "usb", "devices", "1-2")
            os.makedirs(d)
            for k, v in (("idVendor", "0483"), ("idProduct", "5780")):
                with open(os.path.join(d, k), "w") as f:
                    f.write(v)
            out = io.StringIO()
            with mock.patch.object(ym, "find", return_value=[]), contextlib.redirect_stdout(out):
                self.assertFalse(cli.detect_ymodem([B], usb=object(), sysfs=root))
            self.assertIn("sudo tee /sys/bus/usb/drivers/usblp/unbind", out.getvalue())
            self.assertEqual(os.listdir(drv), ["1-2:1.0"])


class Cli(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="rfoundry-ym-")
        self.patch = mock.patch.dict(boards.BOARDS, {"ymtest": B})
        self.patch.start()
        self.img = os.path.join(self.tmp, "rf.bin")
        with open(self.img, "wb") as f:
            f.write(app_image(0x30000))

    def tearDown(self):
        self.patch.stop()
        import shutil
        shutil.rmtree(self.tmp)

    def flash(self, links, *extra):
        with mock.patch.object(ym, "connect", side_effect=list(links)) as c:
            rc, out, err = run_cli(["flash", self.img, "--board", "ymtest", "--no-probe", "--yes", "--no-reporting"]
                                   + list(extra))
        return rc, out, err, c

    def test_install(self):
        n, ld = radio("normal", version="L02.02.001"), radio("loader")
        rc, out, err, c = self.flash([n, ld])
        self.assertEqual(rc, 0, out + err)
        self.assertTrue(ld.done and n.restarted)
        self.assertEqual(n.writes, [])
        self.assertIn("loader   LOADER-V1: accepted", out)

    def test_refused_bootloader(self):
        for name in ("BRICK-V2", "UNKNOWN"):
            n, ld = radio("normal"), radio("loader", loader=name)
            rc, out, err, c = self.flash([n, ld])
            self.assertEqual(rc, 2)
            self.assertIn("Nothing was erased", err)
            self.assertFalse(ld.erased)

    def test_refused_firmware_never_reaches_the_bootloader(self):
        for kw, want in (({"version": "L05.00.05"}, "goes with the bad bootloader"),
                         ({"version": "9.9"}, "unrecognized"), ({"model": "OTHER"}, "model 'OTHER'"),
                         ({"password": True}, "password")):
            n, ld = radio("normal", **kw), radio("loader")
            rc, out, err, c = self.flash([n, ld])
            self.assertEqual(rc, 2, kw)
            self.assertIn(want, err)
            self.assertEqual(c.call_count, 1)		# the bootloader was never asked
            self.assertEqual(ld.commands, [])

    def test_no_answer_in_normal_mode_is_refused(self):
        n, ld = radio("loader"), radio("loader")		# the radio sits in update mode: no firmware identity
        rc, out, err, c = self.flash([n, ld])
        self.assertEqual(rc, 2)
        self.assertIn("no answer to PSEARCH", err)
        self.assertFalse(ld.erased)

    def test_header_has_the_file_length(self):
        n, ld = radio("normal", version="L02.02.001"), radio("loader")
        rc, out, err, c = self.flash([n, ld])
        self.assertEqual(rc, 0, out + err)
        self.assertEqual(ld.length_in_header(), ("rf.bin", 0x9EF00))
        self.assertEqual(ld.violations, [])

    def test_skip_firmware_check(self):
        # the radio's application doesn't come up on USB: only the bootloader is asked, and its name still gates
        ld = radio("loader")
        rc, out, err, c = self.flash([ld], "--skip-firmware-check")
        self.assertEqual(rc, 0, out + err)
        self.assertEqual(c.call_count, 1)
        self.assertTrue(ld.done)
        self.assertIn("firmware on the radio is not checked", err)
        ld = radio("loader", loader="BRICK-V2")
        rc, out, err, c = self.flash([ld], "--skip-firmware-check")
        self.assertEqual(rc, 2)
        self.assertFalse(ld.erased)

    def restore(self, readout, links, *extra):
        path = os.path.join(self.tmp, "readout.bin")
        with open(path, "wb") as f:
            f.write(readout)
        with mock.patch.object(ym, "connect", side_effect=list(links)) as c:
            rc, out, err = run_cli(["stock-restore", path, "--board", "ymtest", "--no-probe", "--yes"] + list(extra))
        return rc, out, err, c

    def test_stock_restore(self):
        raw = app_image(0xC0000)
        readout = raw + b"\xFF" * (0xF8000 - len(raw))
        n, ld = radio("normal", version="L02.02.001"), radio("loader")
        rc, out, err, c = self.restore(readout, [n, ld])
        self.assertEqual(rc, 0, out + err)
        self.assertTrue(ld.done and ld.erased)
        self.assertEqual(ld.violations, [])
        self.assertEqual(n.writes, [])
        self.assertEqual(bytes(ld.flash[0x8000:]), readout)	# the application area exactly as read
        self.assertEqual(ld.length_in_header()[1], len(raw.rstrip(b"\xFF")))
        self.assertIn("it starts the stock firmware again", out)

    def test_stock_restore_gates(self):
        raw = app_image(0xC0000)
        readout = raw + b"\xFF" * (0xF8000 - len(raw))
        for name in ("BRICK-V2", "UNKNOWN"):
            n, ld = radio("normal"), radio("loader", loader=name)
            rc, out, err, c = self.restore(readout, [n, ld])
            self.assertEqual(rc, 2)
            self.assertFalse(ld.erased)
        n, ld = radio("normal", version="L05.00.05"), radio("loader")
        rc, out, err, c = self.restore(readout, [n, ld])
        self.assertEqual(rc, 2)
        self.assertEqual(ld.commands, [])
        late = bytearray(readout)
        late[-1] = 0
        rc, out, err, c = self.restore(bytes(late), [])
        self.assertEqual(rc, 2)
        self.assertIn("past the largest image", err)
        self.assertEqual(c.call_count, 0)
        rc, out, err, c = self.restore(readout, [], "--dry-run")
        self.assertEqual(rc, 0, err)
        self.assertEqual(c.call_count, 0)
        self.assertIn("nothing was sent", out)

    def test_stock_restore_simulate(self):
        raw = app_image(0x40000)
        path = os.path.join(self.tmp, "readout.bin")
        with open(path, "wb") as f:
            f.write(raw + b"\xFF" * (0xF8000 - len(raw)))
        rc, out, err = run_cli(["stock-restore", path, "--board", "ymtest", "--simulate", "stock", "--yes"])
        self.assertEqual(rc, 0, out + err)
        self.assertIn("header length 651008, PASS", out)

    def test_dry_run_sends_nothing(self):
        rc, out, err, c = self.flash([], "--dry-run")
        self.assertEqual(rc, 0, err)
        self.assertEqual(c.call_count, 0)
        self.assertIn("'E' 00 00 00 00", out)
        self.assertIn("636 blocks of 1 KB", out)		# padded to 0x9F000, the smallest size
        self.assertIn("never erased or written: 0x08000000..0x08007FFF", out)
        self.assertIn("nothing was sent", out)

    def test_bad_image_is_refused_before_the_radio(self):
        with open(self.img, "wb") as f:
            f.write(app_image(0x30000, base=0x08000000))
        rc, out, err, c = self.flash([])
        self.assertEqual(rc, 2)
        self.assertIn("refusing the image", err)
        self.assertEqual(c.call_count, 0)

    def test_simulate(self):
        rc, out, err = run_cli(["flash", self.img, "--board", "ymtest", "--simulate", "stock", "--no-reporting"])
        self.assertEqual(rc, 0, out + err)
        self.assertIn("PASS", out)

    def test_stock_info(self):
        n = radio("normal", model="MODEL-A", version="02.02.023")
        with mock.patch.object(ym, "connect", return_value=n):
            rc, out, err = run_cli(["stock-info", "--board", "ymtest", "--yes"])
        self.assertEqual(rc, 0, err)
        for want in ("model    MODEL-A", "firmware version 02.02.023 (item 1)", "codeplug       item 10: 0x001000 - 0x0FAFFF",
                     "recognizes this firmware"):
            self.assertIn(want, out)
        self.assertTrue(n.restarted)
        self.assertEqual(n.writes, [])
        self.assertNotIn(bytes([ym.CMD_INFO, 0, 0, 0, ym.INFO_DEVICE_ID]), n.commands)
        # MODEL-A skips item 15 (its skip_items); MODEL-B is asked for it
        self.assertIn("CSV contacts   item 15: not on this firmware (MODEL-A), not asked", out)
        self.assertNotIn(bytes([ym.CMD_INFO, 0, 0, 0, 15]), n.commands)

    def test_stock_info_asks_item_15_on_its_model(self):
        n = radio("normal", model="MODEL-B")
        with mock.patch.object(ym, "connect", return_value=n):
            rc, out, err = run_cli(["stock-info", "--board", "ymtest", "--yes"])
        self.assertEqual(rc, 0, err)
        self.assertNotIn("not on this firmware", out)

    def test_loader_info(self):
        for name, want in (("LOADER-V1", "accepted"), ("BRICK-V2", "refused: the bootloader is BRICK-V2")):
            ld = radio("loader", loader=name)
            with mock.patch.object(ym, "connect", return_value=ld):
                rc, out, err = run_cli(["loader-info", "--board", "ymtest", "--yes"])
            self.assertEqual(rc, 0, err)
            self.assertIn(want, out)
            self.assertFalse(ld.erased)
            self.assertEqual(len(ld.commands), 3)

    def test_stock_read_config_block(self):
        n = radio("normal")
        out_path = os.path.join(self.tmp, "private", "config.bin")
        with mock.patch.object(ym, "connect", return_value=n):
            rc, out, err = run_cli(["stock-read", "--board", "ymtest", "--yes", "--config", "-o", out_path])
        self.assertEqual(rc, 0, err)
        with open(out_path, "rb") as f:
            self.assertEqual(f.read(), bytes(n.flash[0x4000:0x8000]))
        # never over an existing file
        with mock.patch.object(ym, "connect", return_value=radio("normal")) as c:
            rc, out, err = run_cli(["stock-read", "--board", "ymtest", "--yes", "--config", "-o", out_path])
        self.assertEqual(rc, 2)
        self.assertIn("exists", err)
        self.assertEqual(c.call_count, 0)

    def test_stock_read_spi(self):
        n = radio("normal", spi={0x145000: 0x02, 0x145001: 0xA0})
        out_path = os.path.join(self.tmp, "logo.bin")
        with mock.patch.object(ym, "connect", return_value=n):
            rc, out, err = run_cli(["stock-read", "--board", "ymtest", "--yes", "--mem", "spi", "--addr", "0x145000",
                                    "--length", "0x10", "-o", out_path])
        self.assertEqual(rc, 0, err)
        with open(out_path, "rb") as f:
            self.assertEqual(f.read(), b"\x02\xA0" + b"\xFF" * 14)

    @unittest.skipUnless(os.path.exists(os.path.join(ROOT, ".git")), "needs the git checkout")
    def test_stock_read_never_into_the_checkout(self):
        # a name git doesn't ignore (*.bin is ignored, so a .bin readout there would never be committed either)
        inside = os.path.join(ROOT, "tools", "rfoundry", "tests", "config-readout.dat")
        with mock.patch.object(ym, "connect", return_value=radio("normal")) as c:
            rc, out, err = run_cli(["stock-read", "--board", "ymtest", "--yes", "--config", "-o", inside])
        self.assertEqual(rc, 2)
        self.assertIn("never be committed", err)
        self.assertEqual(c.call_count, 0)
        self.assertFalse(os.path.exists(inside))
        # build/ is ignored: allowed
        self.assertTrue(cli.private_output(os.path.join(ROOT, "build", "rfoundry-test-%d.bin" % os.getpid())))


class RealBoards(unittest.TestCase):
    """rfoundry flash end to end against the fake radio, for every board on the family with its own table: the stock
    firmware check, the bootloader check (each accepted name passes, each refused one is refused before the erase) and
    the image checks."""

    def boards(self):
        return [b for b in boards.by() if b.family == "usb-ymodem"]

    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="rfoundry-ym-")

    def tearDown(self):
        import shutil
        shutil.rmtree(self.tmp)

    def flash(self, b, links, raw=None, *extra):
        img = os.path.join(self.tmp, "rf.bin")
        with open(img, "wb") as f:
            f.write(raw if raw is not None else app_image(0x30000, base=b.app_base))
        with mock.patch.object(ym, "connect", side_effect=list(links)) as c:
            rc, out, err = run_cli(["flash", img, "--board", b.id, "--no-probe", "--yes", "--no-reporting"]
                                   + list(extra))
        return rc, out, err, c

    def test_install_and_gates(self):
        for b in self.boards():
            y = b.ymodem
            for model in y["models"]:
                for fw in y["firmware"]:
                    for loader in y["loaders"]:
                        n = fakeymodem.FakeRadio(b, "normal", model=model["name"], version=fw + ".02.023")
                        ld = fakeymodem.FakeRadio(b, "loader", loader=loader, flash=n.flash)
                        rc, out, err, c = self.flash(b, [n, ld])
                        self.assertEqual(rc, 0, (b.id, model, fw, loader, out + err))
                        self.assertTrue(ld.done and not ld.violations, b.id)
                        self.assertEqual(n.writes, [])
            for loader in list(y.get("refuse_loaders", {})) + ["SOMETHING-ELSE"]:
                n = fakeymodem.FakeRadio(b, "normal", version=y["firmware"][0] + ".02.023")
                ld = fakeymodem.FakeRadio(b, "loader", loader=loader, flash=n.flash)
                rc, out, err, c = self.flash(b, [n, ld])
                self.assertEqual(rc, 2, (b.id, loader))
                self.assertIn("Nothing was erased", err)
                self.assertFalse(ld.erased)
            for prefix in y.get("refuse_firmware", {}):
                n = fakeymodem.FakeRadio(b, "normal", version=prefix + ".00.05")
                ld = fakeymodem.FakeRadio(b, "loader", flash=n.flash)
                rc, out, err, c = self.flash(b, [n, ld])
                self.assertEqual(rc, 2, (b.id, prefix))
                self.assertEqual(ld.commands, [])
            # an image built for another base, and one too large, never reach the radio
            for raw in (app_image(0x30000, base=b.rom_base), app_image(y["image"][1] + 1, base=b.app_base)):
                rc, out, err, c = self.flash(b, [], raw)
                self.assertEqual(rc, 2, b.id)
                self.assertEqual(c.call_count, 0)

    def test_simulate(self):
        for b in self.boards():
            img = os.path.join(self.tmp, "rf.bin")
            with open(img, "wb") as f:
                f.write(app_image(0x30000, base=b.app_base))
            rc, out, err = run_cli(["flash", img, "--board", b.id, "--simulate", "stock", "--no-reporting"])
            self.assertEqual(rc, 0, out + err)
            self.assertIn("PASS", out)


class Registry(unittest.TestCase):
    def test_tables_match_the_board_maps(self):
        for b in boards.by():
            y = getattr(b, "ymodem", None)
            if b.family == "usb-ymodem":
                self.assertTrue(y, b.id)
            if y:
                self.assertEqual(y["load_base"], b.app_base, b.id)
                self.assertTrue(set(y["loaders"]).isdisjoint(y["refuse_loaders"]), b.id)


if __name__ == "__main__":
    unittest.main()
