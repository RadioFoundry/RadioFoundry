# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Host tests for rfoundry's serial route (rfoundry/serialflash.py): the DM-1801 Pro over its programming cable, through
the stub (stub/stubtool.py) or Baofeng's update mode (tools/serial_loader.py), and its release package (tools/release.py).
No serial port: the tools' own simulated radios stand in for the cable.

    python3 -m unittest discover -s tools/rfoundry/tests -v        (tools/ci.sh runs this)
"""
import contextlib
import copy
import functools
import hashlib
import io
import os
import random
import struct
import sys
import tempfile
import unittest
import zlib
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))

sys.path.insert(0, HERE)
import home  # noqa: E402,F401 (the settings folder in a temporary folder)
from rfoundry import boards, cli, manifest as mf, serialflash as sf, stamp  # noqa: E402

B = boards.get("dm1801pro")
SLOT_OFF = 0x030E8000 - 0x0300C000		# the codec slot, from the application base
FLASH_OFF = 0xC000				# the application base in the program flash (stubtool's APP_START)
GIT = "e" * 40


def with_stamp(img, at=0x100):
    """img with a blank image stamp record at `at`, as every build carries one (docs/spec/image-stamp.md)"""
    if len(img) < at + stamp.SIZE:
        return img
    return img[:at] + stamp.MAGIC + bytes([stamp.VERSION]) + bytes(19) + img[at + stamp.SIZE:]


def app_image(n, seed=1):
    rng = random.Random(seed)
    return with_stamp(struct.pack("<II", 0x0300C0C1, 0x12345678) + bytes(rng.getrandbits(8) for _ in range(n - 8)))


def slot_image(n=0x2000, seed=9):
    rng = random.Random(seed)
    return struct.pack("<I", sf.SLOT_MAGIC) + bytes(rng.getrandbits(8) for _ in range(n - 4))


def run_cli(argv):
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        rc = cli.main(argv)
    return rc, out.getvalue(), err.getvalue()


def rfoundry(codec="dm1801pro-049", git=GIT[:8]):
    return {"port": "/dev/fake", "board": "DM-1801 Pro", "git": git, "codec": codec, "features": "", "uid": None}


class Tools(unittest.TestCase):
    def test_the_wrapped_tools_load_from_the_checkout(self):
        self.assertTrue(hasattr(sf.tool("serial_loader"), "Flasher"))
        self.assertTrue(hasattr(sf.tool("stubtool"), "Radio"))
        self.assertTrue(hasattr(sf.tool("hrc7000_codec"), "merge"))
        self.assertIn("dm1801pro", sf.tool("serial_loader").MODELS)

    def test_rt_systems_cable_is_a_known_programming_cable(self):
        # #371: an FTDI chip under RT Systems' own vendor id, listed by the web chooser and by these tools alike
        self.assertIn((0x2100, 0x9E5D), [(v, p) for v, p, _ in sf.tool("serial_loader").USB_SERIAL])
        tools = os.path.abspath(os.path.join(HERE, "..", ".."))
        sys.path.insert(0, tools)
        try:
            import rfoundry_debug
        finally:
            sys.path.remove(tools)
        self.assertIn(0x2100, rfoundry_debug.CABLE_VIDS)

    def test_aioc_cable_is_a_known_programming_cable(self):
        # AIOC uses shared pid.codes VID 0x1209, so it is matched by exact (VID, PID)
        self.assertIn((0x1209, 0x7388), [(v, p) for v, p, _ in sf.tool("serial_loader").USB_SERIAL])
        tools = os.path.abspath(os.path.join(HERE, "..", ".."))
        sys.path.insert(0, tools)
        try:
            import rfoundry_debug
        finally:
            sys.path.remove(tools)
        self.assertIn((0x1209, 0x7388), rfoundry_debug.CABLE_IDS)
        self.assertNotIn(0x1209, rfoundry_debug.CABLE_VIDS)

    def test_slot_magic_matches_the_tools(self):
        self.assertEqual(sf.SLOT_MAGIC, sf.tool("hrc7000_codec").SLOT_MAGIC)
        self.assertEqual(sf.SLOT_MAGIC, sf.tool("serial_loader").SLOT_MAGIC)
        self.assertEqual(B.codec.windows[0][0] - B.app_base, sf.tool("stubtool").APP_END - FLASH_OFF - 0x18000)

    def test_missing_tool_is_explained(self):
        with mock.patch.object(sf, "_ROOT", "/nonexistent"), mock.patch.dict(sf._loaded, {}, clear=True), \
                mock.patch.dict(sys.modules):
            sys.modules.pop("stubtool", None)
            with self.assertRaises(sf.SerialError) as e:
                sf.tool("stubtool")
        self.assertIn("stub/stubtool.py", str(e.exception))


class Images(unittest.TestCase):
    def test_split_plain_and_merged(self):
        app = app_image(5000)
        self.assertEqual(sf.split_slot(B, app), (app, None))
        whole = sf.contiguous(B, app, slot_image())
        self.assertEqual(len(whole), SLOT_OFF + 0x2000)
        self.assertEqual(sf.split_slot(B, whole), (app, slot_image()))
        self.assertEqual(sf.contiguous(B, app), app)

    def test_contiguous_refuses_overlaps(self):
        with self.assertRaises(sf.SerialError):
            sf.contiguous(B, b"\x01" * (SLOT_OFF + 1))
        with self.assertRaises(sf.SerialError):
            sf.contiguous(B, app_image(100), b"\x01" * (0x18000 + 1))

    def test_slot_from_a_program_flash_read(self):
        """hrc7000_codec.py builds the slot from a (here synthetic) 1 MB program flash read, checked by SHA-256."""
        dc = sf.tool("hrc7000_codec")
        real = [p for p in dc.PROFILES.values() if p["board"] == "dm1801pro"][0]
        rng = random.Random(3)
        code = struct.pack("<2I", *dc.CODEC_SIG) + bytes(rng.getrandbits(8) for _ in range(real["code"][1] - 8))
        tables = bytes(rng.getrandbits(8) for _ in range(real["tables"][1]))
        dump = bytearray(b"\xFF" * 0x100000)
        c0 = real["code"][0] - dc.PROGMEM_BASE
        dump[c0:c0 + len(code)] = code
        t0 = real["tables"][0] - dc.PROGMEM_BASE
        dump[t0:t0 + len(tables)] = tables
        prof = dict(real, code_sha256=hashlib.sha256(code).hexdigest(), tables_sha256=hashlib.sha256(tables).hexdigest(),
                    tables_head_crc=zlib.crc32(tables[:64]))
        app = app_image(4000)
        # the synthetic codec's map: one word that holds an address in the code
        struct.pack_into("<I", dump, c0 + 0x40, real["code"][2] + 0x100)
        code = bytes(dump[c0:c0 + len(code)])
        prof["code_sha256"] = hashlib.sha256(code).hexdigest()
        maps = dc.synthetic_map(prof, code, refs=((0x40, real["code"][2] + 0x100),))
        with mock.patch.dict(dc.PROFILES, {hashlib.sha256(code).hexdigest(): prof}, clear=True), \
                mock.patch.object(dc.codecmap, "load_maps", lambda *a: maps):
            slot, name = sf.slot_from_file(B, app, bytes(dump))
            with self.assertRaises(sf.SerialError) as e:
                sf.slot_from_file(B, app, bytes(dump[:-1]))
        self.assertIn("program flash read", str(e.exception))
        self.assertEqual(struct.unpack_from("<I", slot)[0], sf.SLOT_MAGIC)
        self.assertIn(code, slot)
        self.assertIn(tables, slot)
        self.assertEqual(name, real["name"])


class NoCodecWindow(unittest.TestCase):
    """A serial-loader board with no codec in flash: no window, so no slot, on every path that used to read one."""

    def setUp(self):
        self.b = copy.copy(B)
        self.b.codec = copy.copy(B.codec)
        self.b.codec.windows = []

    def test_no_slot(self):
        app = app_image(5000)
        self.assertIsNone(sf.slot_offset(self.b))
        self.assertEqual(sf.split_slot(self.b, app), (app, None))
        self.assertEqual(sf.contiguous(self.b, app), app)
        with self.assertRaises(sf.SerialError):
            sf.contiguous(self.b, app, slot_image())
        with self.assertRaises(sf.SerialError):
            sf.contiguous(self.b, b"\x01" * (self.b.flash_end - self.b.app_base + 1))

    def test_plan_and_codec(self):
        app = app_image(5000)
        for route in (sf.STUB, sf.BOOTLOADER):
            mode, why, risk, _, source = sf.decide_codec(self.b, route, None, False, False, None)
            self.assertEqual((mode, risk, source), ("keep", None, None))
            lines = sf.describe(self.b, route, app, mode)
            self.assertFalse(any("codec slot" in l and "not written" in l for l in lines))
        with self.assertRaises(sf.SerialError):
            sf.decide_codec(self.b, sf.STUB, "merge", False, True, None)


class LowLatency(unittest.TestCase):
    """open_port asks for the 1 ms FTDI latency timer, and a port that can't take it still opens."""
    def opened(self, port):
        serial = mock.MagicMock(Serial=mock.Mock(return_value=port), SerialException=OSError)
        with mock.patch.dict(sys.modules, {"serial": serial}):
            return sf.open_port("/dev/ttyUSB0")

    def test_asks_for_it(self):
        port = mock.Mock()
        self.assertIs(self.opened(port), port)
        port.set_low_latency_mode.assert_called_once_with(True)

    def test_a_port_without_it_still_opens(self):
        for err in (OSError("not a tty"), NotImplementedError(), ValueError("closed")):
            port = mock.Mock(**{"set_low_latency_mode.side_effect": err})
            self.assertIs(self.opened(port), port)
        port = mock.Mock(spec=["read", "write", "close"])     # rfc2217 and the like: no such method
        self.assertIs(self.opened(port), port)


class Decisions(unittest.TestCase):
    def test_route(self):
        self.assertEqual(sf.choose_route("auto", rfoundry(), True)[0], sf.STUB)
        self.assertEqual(sf.choose_route("auto", rfoundry(), False)[0], sf.BOOTLOADER)
        self.assertIn("CONFIG_STUB_ENTRY", sf.choose_route("auto", rfoundry(), False)[1])
        self.assertEqual(sf.choose_route("auto", None, False)[0], sf.BOOTLOADER)
        self.assertEqual(sf.choose_route("bootloader", rfoundry(), True)[0], sf.BOOTLOADER)
        self.assertEqual(sf.choose_route("stub", rfoundry(), True)[0], sf.STUB)
        for p in (rfoundry(), None):
            with self.assertRaises(sf.SerialError):
                sf.choose_route("stub", p, False)

    def test_codec(self):
        d = sf.decide_codec
        self.assertEqual(d(B, sf.STUB, "auto", False, False, rfoundry())[:2][0], "keep")
        self.assertIsNone(d(B, sf.STUB, "auto", False, False, rfoundry())[2])			# codec checked: no risk
        mode, _, risk, expect, _ = d(B, sf.STUB, "auto", False, False, rfoundry("absent"))
        self.assertEqual((mode, expect), ("keep", False))
        self.assertIn("codec=absent", risk)
        # a slot made from another stock build reports that build's number: still a working codec
        self.assertIsNone(d(B, sf.STUB, "auto", False, False, rfoundry("dm1801pro-048"))[2])
        self.assertEqual(d(B, sf.STUB, "auto", False, False, rfoundry("dm1801pro-unknown"))[3], False)
        self.assertEqual(d(B, sf.STUB, "auto", False, False, rfoundry("dm32-049"))[3], False)	# another radio's id
        self.assertEqual(d(B, sf.STUB, "auto", True, False, None)[::4], ("merge", "image"))
        self.assertEqual(d(B, sf.BOOTLOADER, "auto", True, False, None)[::4], ("merge", "image"))
        self.assertEqual(d(B, sf.BOOTLOADER, "auto", False, True, None)[::4], ("merge", "file"))
        self.assertEqual(d(B, sf.STUB, "keep", True, True, rfoundry())[0], "keep")		# keep wins on the stub route
        with self.assertRaises(sf.SerialError) as e:
            d(B, sf.BOOTLOADER, "auto", False, False, rfoundry())				# update mode erases the slot
        self.assertIn("erases the whole application area", str(e.exception))
        with self.assertRaises(sf.SerialError):
            d(B, sf.BOOTLOADER, "keep", True, False, None)
        with self.assertRaises(sf.SerialError):
            d(B, sf.STUB, "merge", False, False, rfoundry())
        # a stub left running: no RadioFoundry reports the codec, so no "voice stays off" guess, and the check after
        # the restart still expects the codec
        mode, why, risk, expect, _ = d(B, sf.STUB, "auto", False, False, None, True)
        self.assertEqual((mode, risk, expect), ("keep", None, True))
        self.assertIn("after the restart", why)

    def test_describe(self):
        text = "\n".join(sf.describe(B, sf.STUB, app_image(9000), "keep"))
        self.assertIn("not written: the codec slot 0x030E8000..0x030FFFFF", text)
        self.assertIn("never erased or written: the bootloader 0x03000000..0x0300BFFF", text)
        text = "\n".join(sf.describe(B, sf.BOOTLOADER, app_image(9000), "merge"))
        self.assertIn("erases the whole application area 0x0300C000..0x030FFFFF", text)
        self.assertIn("9 blocks of 1 KB", text)


class StubRoute(unittest.TestCase):
    """flash_stub drives stubtool's real Radio against its simulated radio (FakeRadio). The RadioFoundry entry over the debug
    link is stubtool's own self-test; here the stub comes up through the simulated boot ROM instead."""

    def test_timer_hz_with_coarse_windows_clock(self):
        st = sf.tool("stubtool")

        class Clock:
            us = 0

            def monotonic(self):
                return self.us // 15625 / 64  # GetTickCount64 steps on Windows with Python 3.12

            def perf_counter(self):
                return self.us / 1_000_000

            def sleep(self, seconds):
                self.us += round(seconds * 1_000_000)

            def peek(self, addr, size):
                count = -84 * (self.us + 1000)  # 84 MHz down-counter read halfway through a 2 ms round trip
                self.us += 2000
                return (count & 0xffffffff).to_bytes(size, "little")

        clock = Clock()
        with mock.patch.object(st, "time", clock):
            self.assertEqual(st.Radio.timer_hz(clock), 84_000_000)

    def radio(self):
        st = sf.tool("stubtool")
        prog = bytearray(b"\xFF" * 0x100000)
        prog[:0x1000] = b"\xB0" * 0x1000					# the bootloader
        prog[FLASH_OFF:FLASH_OFF + 0x3000] = b"\x11" * 0x3000			# an older application
        old_slot = slot_image(0x4000, seed=5)
        prog[FLASH_OFF + SLOT_OFF:FLASH_OFF + SLOT_OFF + len(old_slot)] = old_slot
        stub = bytes(range(256)) * 7
        fake = st.FakeRadio({"progmem": bytes(prog), "q128": b"\xFF" * 0x1000000}, stub_len=len(stub))
        enter = lambda radio, image=None, board=None, **kw: radio.start(wait=2, stub=stub)	# noqa: E731
        return st, fake, old_slot, mock.patch.object(st.Radio, "rfoundry_enter", enter)

    def test_keep_leaves_the_slot_and_the_bootloader(self):
        st, fake, old_slot, patch = self.radio()
        app = app_image(3 * 4096 + 100)
        with patch:
            written, same, restarted = sf.flash_stub("/dev/fake", sf.contiguous(B, app), log=lambda m: None,
                                                     opener=lambda dev: fake)
        prog = fake.images["progmem"]
        self.assertEqual(prog[FLASH_OFF:FLASH_OFF + len(app)], app)
        self.assertEqual(prog[FLASH_OFF + SLOT_OFF:][:len(old_slot)], old_slot)
        self.assertEqual(prog[:0x1000], b"\xB0" * 0x1000)
        self.assertEqual((written, same, restarted), (4, 0, True))
        self.assertEqual(fake.pokes[-1][0], st.SYS_SOFT_RSTN)

    def test_a_verified_install_whose_restart_read_fails_is_done(self):
        st, fake, old_slot, patch = self.radio()
        logs = []
        fail = mock.patch.object(st.Radio, "read_commit_page", side_effect=st.NoReply("no clean reply"))
        with patch, mock.patch.object(st.Radio, "write_image", lambda r, *a, **k: (4, 0)), fail:
            written, same, restarted = sf.flash_stub("/dev/fake", sf.contiguous(B, app_image(5000)), log=logs.append,
                                                     opener=lambda dev: fake)
        self.assertEqual((written, same, restarted), (4, 0, False))
        self.assertTrue(any("complete and verified" in m and "off and on" in m for m in logs), logs)

    def test_a_stub_left_running_is_not_asked_through_the_debug_link_again(self):
        st, fake, old_slot, _ = self.radio()
        stub, seen = bytes(range(256)) * 7, []

        def enter(radio, image=None, board=None, version=None):
            seen.append(version)
            radio.start(wait=2, stub=stub)
        with mock.patch.object(st.Radio, "rfoundry_enter", enter):
            sf.flash_stub("/dev/fake", sf.contiguous(B, app_image(5000)), log=lambda m: None, opener=lambda dev: fake,
                          left_running=True)
        self.assertEqual(seen, [(False, None)])

    def test_merge_writes_the_slot(self):
        st, fake, old_slot, patch = self.radio()
        app, slot = app_image(5000), slot_image(0x3000, seed=6)
        with patch:
            sf.flash_stub("/dev/fake", sf.contiguous(B, app, slot), log=lambda m: None, opener=lambda dev: fake)
        prog = fake.images["progmem"]
        self.assertEqual(prog[FLASH_OFF + SLOT_OFF:][:len(slot)], slot)
        self.assertEqual(prog[FLASH_OFF:FLASH_OFF + len(app)], app)

    def entered(self, after):
        """self.radio() with after(radio, fake) run once the stub answers"""
        st, fake, old_slot, _ = self.radio()
        stub = bytes(range(256)) * 7

        def enter(radio, image=None, board=None, **kw):
            radio.start(wait=2, stub=stub)
            after(radio, fake)
        return st, fake, mock.patch.object(st.Radio, "rfoundry_enter", enter)

    def test_a_damaged_link_stops_before_anything_is_erased(self):
        st, fake, patch = self.entered(lambda radio, fake: setattr(fake, "probe_badsum", 1))
        before = fake.images["progmem"]
        with patch, self.assertRaises(sf.SerialError) as e:
            sf.flash_stub("/dev/fake", sf.contiguous(B, app_image(3 * 4096)), log=lambda m: None,
                          opener=lambda dev: fake)
        self.assertEqual(fake.images["progmem"], before)
        self.assertEqual(fake.writes, [])
        self.assertIn("nothing was erased or written", str(e.exception))
        self.assertIn("the radio keeps its firmware", str(e.exception))
        self.assertNotIn("keeps running", str(e.exception))
        self.assertEqual(fake.pokes[-1][0], st.SYS_SOFT_RSTN)		# restarted into its firmware as it was
        self.assertIn("USB extension cable", str(e.exception))

    def test_a_drop_mid_install_carries_on(self):
        def after(radio, fake):
            real, n = fake.write, [0]

            def write(b):
                if radio.flash_touched:
                    n[0] += 1
                    if n[0] == 5:
                        raise OSError("cable pulled")
                return real(b)
            fake.write = write
        st, fake, patch = self.entered(after)
        app = app_image(3 * 4096 + 100)
        logs = []
        with patch:
            sf.flash_stub("/dev/fake", sf.contiguous(B, app), log=logs.append, opener=lambda dev: fake)
        self.assertEqual(fake.images["progmem"][FLASH_OFF:FLASH_OFF + len(app)], app)
        self.assertTrue(any("carries on" in m for m in logs), logs)

    def test_a_port_that_is_busy_while_it_comes_back_is_tried_again(self):
        gone, opens = [False], []

        def after(radio, fake):
            real, n = fake.write, [0]

            def write(b):
                if gone[0]:
                    raise OSError("device gone")
                if radio.flash_touched:
                    n[0] += 1
                    if n[0] == 5:
                        gone[0] = True          # the USB serial adapter enumerates again
                        raise OSError("cable pulled")
                return real(b)
            fake.write = write
        st, fake, patch = self.entered(after)

        def opener(dev):
            opens.append(dev)
            if gone[0]:
                if len(opens) <= 3:             # the first reopens find the port busy, as open_port says it
                    raise sf.SerialError("can't open %s: busy" % dev)
                gone[0] = False
            return fake
        app = app_image(3 * 4096 + 100)
        logs = []
        with patch:
            sf.flash_stub("/dev/fake", sf.contiguous(B, app), log=logs.append, opener=opener)
        self.assertEqual(fake.images["progmem"][FLASH_OFF:FLASH_OFF + len(app)], app)
        self.assertEqual(len(opens), 4, "the busy port was opened again until it came back")
        self.assertTrue(any("port that came back" in m for m in logs), logs)

    def test_a_link_that_stays_down_says_keep_it_on(self):
        def after(radio, fake):
            real = fake.write
            fake.write = lambda b: (_ for _ in ()).throw(OSError("cable pulled")) if radio.flash_touched else real(b)
        st, fake, patch = self.entered(after)
        with patch, self.assertRaises(sf.SerialError) as e:
            sf.flash_stub("/dev/fake", sf.contiguous(B, app_image(3 * 4096)), log=lambda m: None,
                          opener=lambda dev: fake)
        self.assertIn("no complete firmware", str(e.exception))
        self.assertIn("Do not switch the radio off", str(e.exception))
        self.assertIn("run the same rfoundry flash command again", str(e.exception))

    def test_ctrl_c_after_the_first_erase_says_the_radio_may_have_no_firmware(self):
        def after(radio, fake):
            real = radio.write_sector

            def stop(mem, a, data):
                real(mem, a, data)
                raise KeyboardInterrupt
            radio.write_sector = stop
        st, fake, patch = self.entered(after)
        err = io.StringIO()
        with patch, mock.patch("sys.stderr", err), self.assertRaises(KeyboardInterrupt):
            sf.flash_stub("/dev/fake", sf.contiguous(B, app_image(3 * 4096)), log=lambda m: None,
                          opener=lambda dev: fake)
        self.assertIn("Do not switch the radio off", err.getvalue())
        self.assertIn("the same rfoundry flash command again", err.getvalue())

    def test_a_stub_left_running_takes_the_stub_route(self):
        st, fake, old_slot, patch = self.radio()
        with patch:
            st.Radio(fake, log=lambda *a: None).rfoundry_enter()
        real_hello = st.Radio.hello

        def configured(radio, retries=0):              # the fake runs an older stub: give its HELLO the board
            r = real_hello(radio, retries)
            radio.v6 = {"board": st.C7_BOARDS[B.id]["id"], "run": st.SRAM[0], "stack_top": st.SRAM[1]}
            return r
        with mock.patch.object(st.Radio, "hello", configured):
            self.assertTrue(sf.stub_left_running("/dev/fake", B.id, opener=lambda dev: fake))
        self.assertFalse(sf.stub_left_running("/dev/fake", B.id, opener=lambda dev: fake), "an older stub: not taken")
        self.assertEqual(sf.choose_route("auto", None, False, True)[0], sf.STUB)
        self.assertEqual(sf.choose_route("bootloader", None, False, True)[0], sf.BOOTLOADER)
        class Silent:
            timeout, baudrate = 0.05, 115200

            def read(self, n=1):
                return b""

            def write(self, b):
                return len(b)

            def reset_input_buffer(self):
                pass

            def close(self):
                pass
        self.assertFalse(sf.stub_left_running("/dev/fake", B.id, opener=lambda dev: Silent()))

    def test_the_left_running_probe_is_narrow(self):
        """Only a board the stub serves is probed, with a frame the update loader ignores, and an unconfigured stub
        counts only when its HELLO is the universal stub's with RAM in the chip's SRAM"""
        st = sf.tool("stubtool")
        opened = []
        self.assertFalse(sf.stub_left_running("/dev/fake", "dm1701", opener=lambda dev: opened.append(dev)))
        self.assertEqual(opened, [], "a board the stub doesn't serve: the port is not even opened")
        sent = []

        class Port:
            timeout, baudrate = 0.05, 115200

            def read(self, n=1):
                return b""

            def write(self, b):
                sent.append(bytes(b))
                return len(b)

            def reset_input_buffer(self):
                pass

            def close(self):
                pass

        def hello(v6):
            def h(radio, retries=0):
                radio.port.write(bytes([0x02, 0x01, 0, 0, 0, 0x03]))
                radio.v6 = v6
                return 7, 1024
            return h
        good = {"board": 0, "run": st.SRAM[0] + 0x1000, "stack_top": st.SRAM[0] + 0x8000}
        with mock.patch.object(st.Radio, "hello", hello(good)):
            self.assertTrue(sf.stub_left_running("/dev/fake", B.id, opener=lambda dev: Port()))
        self.assertTrue(sent and all(0x52 not in b for b in sent), "the probe holds no byte the update loader wakes on")
        with mock.patch.object(st.Radio, "hello", hello(None)):
            self.assertFalse(sf.stub_left_running("/dev/fake", B.id, opener=lambda dev: Port()),
                             "an older stub with no board facts: not taken")
        with mock.patch.object(st.Radio, "hello", hello(dict(good, run=0x20000000, stack_top=0x20008000))):
            self.assertFalse(sf.stub_left_running("/dev/fake", B.id, opener=lambda dev: Port()),
                             "an unconfigured stub whose RAM is not the chip's: not taken")
        other = next(b["id"] for k, b in st.C7_BOARDS.items() if b["id"] != st.C7_BOARDS[B.id]["id"])
        with mock.patch.object(st.Radio, "hello", hello(dict(good, board=other))):
            self.assertFalse(sf.stub_left_running("/dev/fake", B.id, opener=lambda dev: Port()))

    def test_a_failed_entry_is_a_serial_error(self):
        st = sf.tool("stubtool")

        def refuse(radio, image=None, board=None, **kw):
            raise st.DumpError("no answer from RadioFoundry's debug link")
        with mock.patch.object(st.Radio, "rfoundry_enter", refuse):
            with self.assertRaises(sf.SerialError):
                sf.flash_stub("/dev/fake", app_image(100), log=lambda m: None, opener=lambda dev: mock.Mock())

    def test_stub_offered_reads_the_stub_info(self):
        st = sf.tool("stubtool")
        good = bytes([0]) + st.STUB_MAGIC.to_bytes(4, "little") + bytes(14)
        with mock.patch.object(st.Radio, "dl_request", lambda self, *a, **k: good):
            self.assertTrue(sf.stub_offered("/dev/fake", opener=lambda dev: mock.Mock()))
        with mock.patch.object(st.Radio, "dl_request", lambda self, *a, **k: bytes([3]) + bytes(18)):
            self.assertFalse(sf.stub_offered("/dev/fake", opener=lambda dev: mock.Mock()))

        def silent(self, *a, **k):
            raise st.DumpError("no answer")
        with mock.patch.object(st.Radio, "dl_request", silent):
            self.assertFalse(sf.stub_offered("/dev/fake", opener=lambda dev: mock.Mock()))


class BootloaderRoute(unittest.TestCase):
    """flash_bootloader drives serial_loader's real Flasher against its simulated loader (FakeBootloader)."""

    def setUp(self):
        self.df = sf.tool("serial_loader")
        self.fast = mock.patch.object(self.df, "Flasher", functools.partial(self.df.Flasher, step_timeout=0.05))

    def test_writes_the_image_through_the_dm1801pro_id(self):
        fake = self.df.FakeBootloader(model=self.df.MODELS["dm1801pro"])
        raw = sf.contiguous(B, app_image(5000), slot_image())
        with self.fast:
            sf.flash_bootloader("/dev/fake", raw, B, log=lambda m: None, opener=lambda dev: fake, name="rfoundry.bin")
        self.assertEqual(fake.image(), raw)
        self.assertFalse(fake.errors)
        self.assertTrue(fake.done)

    def test_waits_for_update_mode(self):
        df = self.df

        class WakesUp(df.FakeBootloader):
            def __init__(self, quiet_writes):
                super().__init__(silent=True, model=df.MODELS["dm1801pro"])
                self.quiet = quiet_writes

            def write(self, b):
                if self.silent:
                    self.quiet -= 1
                    self.silent = self.quiet > 0
                    return
                super().write(b)
        fake = WakesUp(4)	# the first handshake (three tries) goes unanswered: the radio is switched on later
        raw = app_image(3000)
        with self.fast:
            sf.flash_bootloader("/dev/fake", raw, B, log=lambda m: None, opener=lambda dev: fake, wait_s=5)
        self.assertEqual(fake.image(), raw)

    def test_gives_up_and_names_the_step(self):
        fake = self.df.FakeBootloader(silent=True, model=self.df.MODELS["dm1801pro"])
        with self.fast, self.assertRaises(sf.SerialError) as e:
            sf.flash_bootloader("/dev/fake", app_image(3000), B, log=lambda m: None, opener=lambda dev: fake,
                                wait_s=0.2)
        self.assertIn("step 1", str(e.exception))

    def test_a_dm32_loader_stops_a_dm1801pro_flash(self):
        fake = self.df.FakeBootloader(model=self.df.MODELS["dm32"])	# another radio's loader ID
        with self.fast, self.assertRaises(sf.SerialError) as e:
            sf.flash_bootloader("/dev/fake", app_image(3000), B, log=lambda m: None, opener=lambda dev: fake)
        self.assertIn("step 3", str(e.exception))



class LoaderStep1(unittest.TestCase):
    """serial_loader's step 1 and port open against line noise: stray bytes before the 06 are read past, a late 06 from
    a repeated step 1 never reaches step 2, a radio running its firmware still gets the hint, and an opened port waits
    for the line to settle and drops what arrived meanwhile."""

    def setUp(self):
        self.df = sf.tool("serial_loader")
        self.no_wait = mock.patch.object(self.df, "LATE_ACK_WAIT", 0)

    def noisy(self, noise_per_step1, extra_acks=0, answer=True):
        """A loader whose line puts noise_per_step1[i] in front of the i-th 0x52's answer (b"" for none), and
        extra_acks late 06s after the first 06 it gives; answer False: the loader never answers, only the noise."""
        df = self.df

        class Noisy(df.FakeBootloader):
            def __init__(self):
                super().__init__(model=df.MODELS["dm1801pro"])
                self.step1s = 0

            def write(self, b):
                if self.state == 1 and b == b"\x52":
                    i = self.step1s
                    self.step1s += 1
                    self.out += noise_per_step1[i] if i < len(noise_per_step1) else b""
                    if not answer:
                        return
                    super().write(b)
                    if self.state == 2:
                        self.out += b"\x06" * extra_acks
                    return
                super().write(b)
        return Noisy()

    def flash(self, fake, raw):
        flasher = self.df.Flasher(fake, log=lambda m: None, step_timeout=0.05, model=self.df.MODELS["dm1801pro"])
        with self.no_wait:
            flasher.flash(raw, "rfoundry.bin")

    def test_stray_bytes_before_the_answer_are_read_past(self):
        fake = self.noisy([b"\x00", b"\x10\x00"])
        raw = app_image(3000)
        self.flash(fake, raw)
        self.assertEqual(fake.image(), raw)
        self.assertFalse(fake.errors)

    def test_too_much_noise_sends_step_1_again(self):
        # nine stray bytes are more than step 1 reads past: the first try is abandoned and 0x52 sent again
        df = self.df

        class Fussy(df.FakeBootloader):
            def __init__(self):
                super().__init__(model=df.MODELS["dm1801pro"])
                self.step1s = 0

            def write(self, b):
                if self.state == 1 and b == b"\x52":
                    self.step1s += 1
                    if self.step1s == 1:
                        self.out += b"\x00" * 9
                        return
                super().write(b)
        fake = Fussy()
        raw = app_image(2000)
        self.flash(fake, raw)
        self.assertEqual(fake.step1s, 2)
        self.assertEqual(fake.image(), raw)

    def test_a_late_answer_never_reaches_step_2(self):
        fake = self.noisy([b""], extra_acks=2)
        raw = app_image(3000)
        self.flash(fake, raw)
        self.assertEqual(fake.image(), raw)
        self.assertFalse(fake.errors)

    def test_firmware_running_still_gets_the_hint(self):
        fake = self.noisy([b"\x10"] * 3, answer=False)
        with self.assertRaises(self.df.FlashError) as e:
            self.flash(fake, app_image(1000))
        self.assertIn("answered 10 10 10", str(e.exception))
        self.assertIn("screen is on", str(e.exception))
        self.assertEqual(fake.state, 1)

    def test_silence_is_no_answer(self):
        fake = self.df.FakeBootloader(silent=True, model=self.df.MODELS["dm1801pro"])
        with self.assertRaises(self.df.FlashError) as e:
            self.flash(fake, app_image(1000))
        self.assertIn("step 1: no answer", str(e.exception))

    def test_an_opened_port_settles_then_drops_its_input(self):
        events = []
        port = mock.Mock(**{"reset_input_buffer.side_effect": lambda: events.append("reset")})
        serial = mock.MagicMock(Serial=mock.Mock(return_value=port), SerialException=OSError)
        with mock.patch.dict(sys.modules, {"serial": serial}), \
                mock.patch.object(self.df.time, "sleep", side_effect=lambda t: events.append(("sleep", t))):
            self.df.SerialPort("/dev/ttyUSB0")
        self.assertEqual(events, [("sleep", self.df.OPEN_SETTLE), "reset"])
        self.assertGreaterEqual(self.df.OPEN_SETTLE, 0.5)

class Command(unittest.TestCase):
    """rfoundry flash for a DM-1801 Pro, with the cable side replaced by recorders."""

    def run_flash(self, argv, probe=None, offered=False, cable="/dev/fake", left=False, restarted=True, verify=False):
        calls = []

        def stub(dev, raw, log=None, progress=None, opener=None, board_id=None, left_running=False):
            calls.append(("stub", dev, raw) + (("left running",) if left_running else ()))
            return 3, 1, restarted

        def boot(dev, raw, board, log=None, progress=None, wait_s=0, opener=None, name=""):
            calls.append(("bootloader", dev, raw))

        def find(port=None):
            if cable is None:
                raise sf.SerialError("no USB-serial programming cable found")
            return port or cable
        with mock.patch.object(sf, "find_cable", find), mock.patch.object(sf, "probe", lambda dev, log=None: probe), \
                mock.patch.object(sf, "stub_offered", lambda dev, opener=None: offered), \
                mock.patch.object(sf, "stub_left_running", lambda dev, board_id, opener=None: left), \
                mock.patch.object(sf, "flash_stub", stub), mock.patch.object(sf, "flash_bootloader", boot), \
                mock.patch.object(cli.state, "forget_probe", lambda: None), \
                mock.patch.object(cli, "verify_serial", lambda *a, **k: calls.append(("verify",)) or 0):
            rc, out, err = run_cli(["flash"] + argv + ["--no-reporting"] + ([] if verify else ["--no-verify"]))
        return rc, out, err, calls

    def local(self, d, data, name="rfoundry_dm1801pro.bin"):
        p = os.path.join(d, name)
        open(p, "wb").write(data)
        return p

    def test_stub_chosen_when_rfoundry_offers_it(self):
        app = app_image(9000)
        with tempfile.TemporaryDirectory() as d:
            rc, out, err, calls = self.run_flash([self.local(d, app), "--board", "dm1801pro", "--yes"], rfoundry(), True)
        self.assertEqual(rc, 0, out + err)
        self.assertEqual(calls, [("stub", "/dev/fake", app)])
        self.assertIn("route    STUB", out)
        self.assertIn("codec    KEEP", out)

    def test_a_verified_install_that_did_not_restart_is_done(self):
        app = app_image(9000)
        with tempfile.TemporaryDirectory() as d:
            rc, out, err, calls = self.run_flash([self.local(d, app), "--board", "dm1801pro", "--yes"], rfoundry(), True,
                                                 restarted=False, verify=True)
        self.assertEqual(rc, 0, out + err)
        self.assertEqual(calls, [("stub", "/dev/fake", app)])		# no wait for a radio that did not restart
        self.assertIn("turn the radio off and on", out)

    def test_a_stub_left_running_carries_on_without_a_codec_guess(self):
        app = app_image(9000)
        with tempfile.TemporaryDirectory() as d:
            rc, out, err, calls = self.run_flash([self.local(d, app), "--board", "dm1801pro", "--yes"], left=True)
        self.assertEqual(rc, 0, out + err)
        self.assertEqual(calls, [("stub", "/dev/fake", app, "left running")])	# no second debug link probe
        self.assertIn("route    STUB", out)
        self.assertIn("codec    KEEP", out)
        self.assertNotIn("DMR voice stays off", out + err)

    def test_bootloader_when_rfoundry_lacks_stub_entry(self):
        app = app_image(9000)
        with tempfile.TemporaryDirectory() as d:
            merged = sf.contiguous(B, app, slot_image())
            rc, out, err, calls = self.run_flash([self.local(d, merged, "rfoundry_dm1801pro_codec.bin"), "--board",
                                                  "dm1801pro", "--yes"], rfoundry(), False)
        self.assertEqual(rc, 0, out + err)
        self.assertEqual(calls, [("bootloader", "/dev/fake", merged)])
        self.assertIn("CONFIG_STUB_ENTRY", out)
        self.assertIn("codec    MERGE", out)
        self.assertIn("update mode", out)

    def test_bootloader_refuses_an_image_without_the_codec(self):
        with tempfile.TemporaryDirectory() as d:
            rc, out, err, calls = self.run_flash([self.local(d, app_image(9000)), "--board", "dm1801pro", "--yes"])
        self.assertEqual(rc, 2)
        self.assertEqual(calls, [])
        self.assertIn("--stock", err)

    def test_route_forced(self):
        app = app_image(9000)
        with tempfile.TemporaryDirectory() as d:
            p = self.local(d, sf.contiguous(B, app, slot_image()))
            rc, out, err, calls = self.run_flash([p, "--board", "dm1801pro", "--yes", "--route", "bootloader"],
                                                 rfoundry(), True)
            self.assertEqual((rc, calls[0][0]), (0, "bootloader"), out + err)
            rc, out, err, calls = self.run_flash([p, "--board", "dm1801pro", "--yes", "--route", "stub"])
            self.assertEqual((rc, calls), (2, []))
            self.assertIn("stub can't be entered", err)

    def test_dry_run_without_a_cable(self):
        with tempfile.TemporaryDirectory() as d:
            p = self.local(d, sf.contiguous(B, app_image(9000), slot_image()))
            rc, out, err, calls = self.run_flash([p, "--board", "dm1801pro", "--dry-run"], cable=None)
        self.assertEqual((rc, calls), (0, []), out + err)
        self.assertIn("dry run: nothing was erased or written", out)
        self.assertIn("erases the whole application area", out)

    def test_wrong_radio_refused(self):
        other = dict(rfoundry(), board="DM-32UV")
        with tempfile.TemporaryDirectory() as d:
            rc, out, err, calls = self.run_flash([self.local(d, app_image(9000)), "--board", "dm1801pro", "--yes"],
                                                 other, True)
        self.assertEqual((rc, calls), (2, []))
        self.assertIn("DM-32UV", err)

    def test_dm1701_takes_no_route(self):
        with tempfile.TemporaryDirectory() as d:
            p = self.local(d, struct.pack("<II", 0x2001FFFC, 0x0800C1C1) + bytes(5000), "rfoundry_dm1701.bin")
            rc, out, err, calls = self.run_flash([p, "--board", "dm1701", "--route", "bootloader", "--dry-run",
                                                  "--codec", "keep", "--no-probe"])
        self.assertEqual((rc, calls), (2, []))
        self.assertIn("--route is for", err)

    def test_release_package_flashes_over_the_stub(self):
        """tools/release.py --board dm1801pro, then rfoundry flash on its output: the manifest is checked, the image
        is written as packaged and the slot stays."""
        sys.path.insert(0, os.path.join(HERE, "..", ".."))
        import release
        app = app_image(20000, seed=2)
        with tempfile.TemporaryDirectory() as d:
            bp = self.local(d, app)
            out = os.path.join(d, "dist")
            with contextlib.redirect_stdout(io.StringIO()):
                release.main(["--board", "dm1801pro", "--version", "v9.9.9", "--bin", bp, "--out", out, "--git", GIT,
                              "--features", "FM,DMR", "--toolchain", "csky-elf-gcc test"])
            img = os.path.join(out, "rfoundry-dm1801pro-v9.9.9.bin")
            m = mf.load(os.path.join(out, "rfoundry-dm1801pro-v9.9.9.json"))
            self.assertIs(mf.verify(m, open(img, "rb").read()), B)
            self.assertEqual((m["board"], m["sectors"], m["codec"]["included"], m["codec"]["profile"]),
                             ("dm1801pro", [0], False, "dm1801pro-049"))
            sums = open(os.path.join(out, "SHA256SUMS")).read()
            self.assertIn(hashlib.sha256(app).hexdigest() + "  rfoundry-dm1801pro-v9.9.9.bin", sums)
            rc, so, se, calls = self.run_flash([img, "--yes"], rfoundry(), True)
            self.assertEqual(rc, 0, so + se)
            self.assertEqual(calls, [("stub", "/dev/fake", app)])
            self.assertIn("SHA-256 verified", so)

    def test_release_refuses_a_merged_image(self):
        sys.path.insert(0, os.path.join(HERE, "..", ".."))
        import release
        with tempfile.TemporaryDirectory() as d:
            bp = self.local(d, sf.contiguous(B, app_image(20000), slot_image()), "rfoundry_dm1801pro_codec.bin")
            with self.assertRaises(SystemExit) as e:
                release.main(["--board", "dm1801pro", "--version", "v9", "--bin", bp, "--out", os.path.join(d, "o"),
                              "--git", GIT, "--features", "", "--toolchain", ""])
        self.assertIn("codec slot", str(e.exception))


class Verify(unittest.TestCase):
    def check(self, answer, expect_codec=True, git=GIT[:8]):
        man = {"git": git}
        with contextlib.redirect_stdout(io.StringIO()) as out, contextlib.redirect_stderr(io.StringIO()):
            rc = cli.verify_serial("/dev/fake", B, man, expect_codec, wait_s=0, probe_fn=lambda dev: answer,
                                   sleep=lambda s: None)
        return rc, out.getvalue()

    def test_after_the_restart(self):
        self.assertEqual(self.check(rfoundry())[0], 0)
        self.assertIn("DMR voice is ready", self.check(rfoundry())[1])
        self.assertEqual(self.check(rfoundry(git="00000000"))[0], 1)		# another build answers
        self.assertEqual(self.check(rfoundry("absent"))[0], 1)
        self.assertEqual(self.check(rfoundry("absent"), expect_codec=False)[0], 0)
        # the slot of another stock build (DM-32UV: 048 from the L01 file, 050 from NRFB) is a working codec too
        self.assertIn("DMR voice is ready", self.check(rfoundry("dm1801pro-048"))[1])
        self.assertEqual(self.check(rfoundry("dm1801pro-unknown"))[0], 1)
        self.assertEqual(self.check(rfoundry("dm32-049"))[0], 1)
        self.assertEqual(self.check(None)[0], 0)				# no answer: told what to look for


if __name__ == "__main__":
    unittest.main()
