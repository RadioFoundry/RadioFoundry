#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""f4stub: the host side of the STM32F4 flash stub (every STM32F4 board). docs/spec/stub-stm32f4.md.

The stub (stub/stm32f4, built with `make -C stub/stm32f4`) is loaded by a running RadioFoundry built with CONFIG_STUB_ENTRY=y
through the debug link's STUB command, over the radio's USB serial port. It then answers on the same port (or, if it
had to enumerate again, on a port with the same serial number). stubtool.py hands STM32 radios to this module:

    stubtool.py PORT --rfoundry-enter --write-app build/dm1701/rfoundry_dm1701.bin   install a build
    stubtool.py PORT --rfoundry-enter --write-app build/dm1701/rfoundry_dm1701_codec.bin   a build merged with the codec
    stubtool.py PORT --rfoundry-enter --progmem flash.bin                      back up the whole internal flash (1 MB)
    stubtool.py PORT --rfoundry-enter --verify-progmem flash.bin               compare by CRC
    stubtool.py PORT --rfoundry-enter --q128 spi.bin                           back up the external SPI flash (16 MB)
    stubtool.py PORT --rfoundry-enter --write-q128 spi.bin                     put it back (changed 4 KB sectors only)
    stubtool.py PORT --rfoundry-enter --secreg secreg.bin                      back up the SPI flash's security registers
    stubtool.py PORT --attach --board md380 --write-secreg secreg.bin --confirm-secreg   put them back (changed registers only)
    stubtool.py PORT --attach --board md380 --boot reset                  restart into the firmware
    f4stub.py --self-test                                                 against a simulated radio, no hardware
    f4stub.py --embed build/stub-stm32f4/f4stub.bin                       put a new stub build into this file
    f4stub.py --check-embedded build/stub-stm32f4/f4stub.bin              exit 1 when the build differs from it

The tool sends the stub embedded below (checked by its SHA-256), so the host tools and the web flasher send the same
bytes; `--rfoundry-stub FILE` sends another build instead. After a change to stub/stm32f4, rebuild and run --embed; CI
fails while the embedded copy and a fresh build differ.

Framing and the debug link loader are stubtool.Radio's; what differs is here: the ops (ERASE / PROGRAM / RESET are
new, SUMS and READ take a flash address), 4 KB blocks inside coarse erase sectors (16 to 128 KB), the sector 3
interlock and the update order that goes with it, and the bytes a sector shares with other data, which are read back
and kept (no radio has such a sector since the codec moved).

One stub image serves every radio. The board facts (SPI flash wiring, crystal, bootloader end) come from the board
registry (board.toml [flash.stub], pins.h, board.mk; tools/boards.py) into BOARDS below and go to the stub as a CONFIG
record (config_record) right after HELLO; the stub writes nothing until it has one, and the
tool checks its echo in the next HELLO. The board comes from the running RadioFoundry's VERSION reply, or from --board.
"""
import argparse
import base64
import hashlib
import json
import os
import re
import struct
import subprocess
import sys
import time
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import stubtool  # noqa: E402  (the shared framing, LZ4 decoder and debug link loader)
from stubtool import rfoundryboards  # noqa: E402  (the board registry, tools/rfoundry/rfoundry/registry.json)
from stubtool import protect  # noqa: E402  (protected flash regions, board.toml [[flash.protect]])

# --- F4STUB begin (f4stub.py --embed rewrites everything up to the end marker)
F4STUB_SHA256 = "8141381cf472d079dd0b4bea6d187b1351c8a71535956fc3a7561c2dcfada083"
F4STUB_B64 = (
    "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"
)
# --- F4STUB end

MAGIC = 0x46345342                     # 'F4SB': ERASE and RESET (stub/stm32f4/f4stub.h)
OP_HELLO, OP_PEEK, OP_SUMS, OP_READ, OP_RESET, OP_ERASE, OP_PROGRAM = 0x01, 0x02, 0x07, 0x09, 0x0D, 0x10, 0x11
OP_XERASE, OP_XPROGRAM, OP_CONFIG = 0x12, 0x13, 0x14
OP_SREAD, OP_SWRITE = 0x15, 0x16       # the SPI flash's security registers (stub version 5)
MEM_INTERNAL, MEM_SPI = 0, 1           # the memory byte SUMS and READ end with (stub version 2)
OK, BADSUM, BADOP, BADARG, TOOLONG, REFUSED, FLASHERR, NOCONFIG = 0x05, 0x0A, 0x0B, 0x0D, 0x0E, 0x0F, 0x10, 0x11
VERSION = 5                            # the embedded stub's protocol: 3 added the image header and the IWDG feed,
                                       # 4 CONFIG and HELLO's record echo, 5 SREAD and SWRITE
CONFIG_VERSION = 4                     # the first protocol with CONFIG
SREG_VERSION = 5                       # the first protocol with the security registers
SREG_LEN, SREG_COUNT = 256, 3          # registers 1-3 at 0x001000, 0x002000, 0x003000 (stub/common/stubeng.h)
SREG_MFR = 0xEF                        # the JEDEC manufacturer the stub sends their commands to (Winbond)
SR2_LB1 = 0x08                         # status register 2: LB1; LB2 and LB3 are the next bits up (one-time locks)
SREG_TIMEOUT = 3.0                     # an erase (400 ms worst case) and a page program
HELLO_CONFIGURED = 0x80                # HELLO flags: a board record is in force
HELLO_LEN = 26                         # HELLO v4 without the record echo
REC_LEN, REC_LAYOUT = 24, 1            # the board record (stub/stm32f4/f4stub.h)
BLOCK = 4096
FLASH_BASE = 0x08000000
UID_ADDR = 0x1FFF7A10                  # the chip's 96-bit unique ID: names this radio's sector copies
APP_BASE = 0x0800C000                  # sector 3: the bootloader starts the application here; 0-2 are never written
SUM_MAX = 800                          # SUMS records per request (the stub allows 820)
READ_PACK = 16                         # blocks per READ request
ERASE_TIMEOUT = 6.0                    # 128 KB: 2 s worst case in the data sheet, the stub gives up at 4 s
RUN_ADDR = 0x20000000                  # the stub's link address, which RadioFoundry reports as STUB INFO's load_addr
DESC_LEN = 0x80                        # the codec descriptor at the end of the codec flash (platform/stm32f4/codec_desc.h)
DESC_MAGIC = 0x43534544                # "DESC"
SRAM_SIZE = 128 * 1024                 # stub/stm32f4/f4stub.ld: .bss and the stack use all of it after the jump

# Flash the firmware owns on each radio: the application region of its linker script (the board registry,
# tools/boards.py). Everything else in a sector that is rewritten is read back from the radio and written again
# unchanged (no radio shares a sector with the codec any more, since it moved; the rule stays for one that does).
# Sectors with no owned byte are never erased, except "codec": the flash from the application's end to the end of
# flash, the codec's own sectors, written only from an image merged with the codec (docs/spec/codec-placement.md),
# which carries all of them. The radios: every board whose platform builds this stub.
#
# The rest of a profile is the stub's board record (record()), from the registry's [flash.stub] (tools/boards.py
# Board.stub): "id" (echoed by HELLO), the crystal ("hse"), the bootloader's end ("boot_end"), and the SPI flash ("spi"):
# SPI block, mode, the fastest clock, SCK / MISO / MOSI and their alternate function, the chip select, and other chip
# selects on that bus to hold high ("idle").
BOARDS = {b.id: {"name": b.name, "names": tuple(b.debuglink_names), "owned": [b.app_region],
                 "codec": (b.app_region[1], b.flash_end), "id": b.stub["id"], "hse": b.stub["hse"],
                 "boot_end": b.stub["boot_end"], "spi": b.stub["spi"], "protect": b.protect}
          for b in rfoundryboards.BOARDS.values() if b.stub and b.stub["tool"] == "f4stub"}
# The tool installs at one application base, which every profile's record must give
for _bid, _b in BOARDS.items():
    if _b["boot_end"] != APP_BASE:
        raise ImportError("f4stub: the %s's image starts at 0x%08X, the stub's tools know 0x%08X only"
                          % (_bid, _b["boot_end"], APP_BASE))
# The wiring a stub before protocol 4 has built in, as the record after its board id byte: SPI1 mode 0 at 4.5 MHz,
# PB3-PB5 (AF5), chip select PD7, nothing held high, an 8 MHz crystal. Such a stub serves only a board whose record
# matches it
V2_WIRING = (bytes([REC_LAYOUT, 1, 0]) + (8000000).to_bytes(4, "big") + APP_BASE.to_bytes(4, "big")
             + (4500000).to_bytes(4, "big") + bytes([0x13, 0x14, 0x15, 5, 0x37, 0xFF, 0xFF, 0]))


def pin_byte(name):
    """'PB12' -> 0x1C (port << 4 | pin), None -> 0xFF"""
    if name is None:
        return 0xFF
    if len(name) < 3 or name[0] != "P" or not "A" <= name[1] <= "I" or not 0 <= int(name[2:]) <= 15:
        raise ValueError("pin %r" % name)
    return (ord(name[1]) - ord("A")) << 4 | int(name[2:])


def record(b):
    """The 24-byte board record the stub's CONFIG takes (stub/stm32f4/f4stub.h), from a profile's fields (BOARDS)"""
    spi = b["spi"]
    if spi and len(spi["idle"]) > 2:
        raise ValueError("the board record holds at most two chip selects to keep high")
    idle = list(spi["idle"]) + [None] * (2 - len(spi["idle"])) if spi else [None, None]
    rec = bytes([b["id"], REC_LAYOUT, spi["bus"] if spi else 0, spi["mode"] if spi else 0])
    rec += b["hse"].to_bytes(4, "big") + b["boot_end"].to_bytes(4, "big") + (spi["hz"] if spi else 0).to_bytes(4, "big")
    rec += bytes([pin_byte(spi and spi["sck"]), pin_byte(spi and spi["miso"]), pin_byte(spi and spi["mosi"]),
                  spi["af"] if spi else 0, pin_byte(spi and spi["cs"]), pin_byte(idle[0]), pin_byte(idle[1]), 0])
    assert len(rec) == REC_LEN
    return rec


# A profile with the stub id the registry keeps for tests (0xFE, tools/boards.py STUB_TEST_ID), so HELLO never names a
# real board for it, for the tests here, in tests/host/f4stub_wire_check.py and in the web flasher's
# (site/tests/fixtures.py): the SPI flash on SPI2 in mode 3 with chip select PB12, a second chip select on that bus
# (PD14) held high, and application sectors 3-7 with the codec in 8-11
TEST_BOARD = "spi2test"


def test_board():
    return {"name": "SPI2 test board", "names": (), "owned": [(APP_BASE, 0x08080000)], "codec": (0x08080000, 0x08100000),
            "id": 0xFE, "hse": 8000000, "boot_end": APP_BASE,
            "spi": {"bus": 2, "mode": 3, "hz": 4500000, "sck": "PB13", "miso": "PB14", "mosi": "PB15", "af": 5,
                    "cs": "PB12", "idle": ["PD14"]}}


def config_record(board_id):
    """The board record of one of BOARDS"""
    return record(BOARDS[board_id])


def board_by_id(num):
    return next((bid for bid, b in BOARDS.items() if b["id"] == num), None)


class F4Error(stubtool.DumpError):
    pass


class F4Refusal(F4Error, stubtool.Refusal):
    """A request turned down for what it is, before any write (stubtool.Refusal)."""


class CodecGuardError(F4Refusal):
    """guard_codec's refusal: raised before any erase, so the radio's flash is as it was."""


class UncommittedError(F4Error, stubtool.UncommittedError):
    """write_image stopped after it erased sector 3 (a lost link, a failed step, a verify): the application is not
    committed, so the radio starts in its bootloader (DFU) until an install finishes. The message says how to finish."""


def finish_note():
    """How to finish an uncommitted install: through the stub while it runs (the same command finds it, stubtool
    which_stub), else through the radio's update mode (each radio's Installing section has its keys); the same words
    for every radio this loader serves"""
    return ("Do not switch the radio off: the stub still runs from its RAM and holds its power, so the same command "
            "carries on where it stopped, with no keys and no power cycle. %s. If the radio was switched off anyway, the "
            "bootloader itself was not touched: put the radio in its update mode (its Installing section in the user "
            "guide has the keys) and install from there" % stubtool.CABLE_ADVICE)


def uncommitted_note(step, steps, cause):
    return ("the install stopped at step %d of %d (%s). The application is not committed: the radio has no complete "
            "firmware until an install finishes. %s" % (step, steps, cause, finish_note()))


def commit_note(cause):
    """The link went down once the commit word was sent: it may be in, so the radio may start either way"""
    return ("the install stopped while committing (%s): the commit word may already be written. If the radio starts "
            "RadioFoundry, the install finished. Otherwise: %s" % (cause, finish_note()))


def failure_cause(e, port):
    """What stopped an install, with the cable advice when a write stalled (stubtool main prints it only for an error
    that reaches it unwrapped)"""
    if type(e).__name__ == "SerialTimeoutException":
        return "%s: %s" % (e, stubtool.stalled_text(stubtool.unsent_bytes(port)))
    return e


STUB_USB_ID = (0x1FC9, 0x0094)	# RadioFoundry's and the stub's USB identity (same serial number too)
PORT_FALLBACK_S = 10.0		# how long the original port name gets before a look-alike is tried
PORT_WAIT_S = 20.0		# how long attach() waits in all for the stub's port after a fresh enumeration


class PortInfo:
    def __init__(self, device, vid=None, pid=None, serial=None, location=None):
        self.device, self.vid, self.pid, self.serial, self.location = device, vid, pid, serial, location


def usb_ports():
    """The serial ports pyserial can see, as PortInfo."""
    from serial.tools import list_ports
    return [PortInfo(p.device, p.vid, p.pid, p.serial_number, p.location) for p in list_ports.comports()]


def pick_port(ports, orig):
    """The port the stub came back on, when the one it left is gone or stale. ports: PortInfo list; orig: the PortInfo
    of the port RadioFoundry was on (None if it's unknown). The radio keeps its USB serial number, but a re-enumeration can give
    it the next ttyACM number while Linux still holds the old one, so the name is no proof. When the original's USB
    location is known (the physical port, what /dev/serial/by-path encodes) only a port there counts. Otherwise the
    same serial number if only one port has it, else the only port with the stub's USB ID. None when that is not
    unique: a second radio must not be picked up."""
    cands = [p for p in ports if (p.vid, p.pid) == STUB_USB_ID
             and not (orig and os.path.realpath(p.device) == os.path.realpath(orig.device))]
    if orig is not None and orig.location:
        # a known physical port is decisive: the same radio re-enumerates on the same one
        same = [p for p in cands if p.location == orig.location]
        return same[0] if len(same) == 1 else None
    if orig is not None and orig.serial:
        same = [p for p in cands if p.serial == orig.serial]
        if len(same) == 1:
            return same[0]
    return cands[0] if len(cands) == 1 else None


class PortFollower:
    """F4Radio's `reopen`: opens the stub's port again after a fresh enumeration. The original name first; once it
    has had PORT_FALLBACK_S, every other try goes to a look-alike (pick_port), so a radio that came back as ttyACM1 is
    found while a slow ttyACM0 still works."""

    def __init__(self, serial_mod, path, baud=115200, ports=usb_ports, clock=time.monotonic, log=print):
        self.serial, self.path, self.baud, self.ports, self.clock, self.log = serial_mod, path, baud, ports, clock, log
        self.tries = 0
        self.start = None
        self.said = None
        self.orig = None
        try:
            real = os.path.realpath(path)
            self.orig = next((p for p in ports() if os.path.realpath(p.device) == real), None)
        except (ImportError, OSError):
            pass

    def __call__(self):
        now = self.clock()
        if self.start is None:
            self.start = now
        self.tries += 1
        path = self.path
        if now - self.start >= PORT_FALLBACK_S and self.tries % 2 == 0:
            try:
                alt = pick_port(self.ports(), self.orig)
            except (ImportError, OSError):
                alt = None
            if alt is not None:
                if alt.device != self.path and self.said != alt.device:
                    self.said = alt.device
                    self.log("%s did not answer; trying %s (same USB device)" % (self.path, alt.device))
                path = alt.device
        return low_latency(self.serial.serial_for_url(path, self.baud, timeout=0.1))


def low_latency(port):
    """An FTDI cable holds received bytes for its latency timer, 16 ms by default; 1 ms halves every request's round
    trip. pyserial sets it on Linux only; elsewhere, and on URLs and fakes, nothing changes."""
    try:
        port.set_low_latency_mode(True)
    except (AttributeError, NotImplementedError, OSError, ValueError):
        pass
    return port


def f405_sectors(flash_kb=1024):
    """[(index, addr, size)] of a single-bank STM32F4: 4 x 16 KB, 64 KB, then 128 KB each."""
    out = []
    addr = FLASH_BASE
    i = 0
    while addr < FLASH_BASE + flash_kb * 1024 and i < 12:
        size = 0x4000 if i < 4 else (0x10000 if i == 4 else 0x20000)
        out.append((i, addr, size))
        addr += size
        i += 1
    return out


def board_for(name):
    for bid, b in BOARDS.items():
        if name == bid or name in b["names"]:
            return bid
    return None


def inside_git_tree(path):
    """True when path's directory is inside a git work tree: flash dumps hold the proprietary bootloader and the codec,
    and are never written there (docs/spec/debuglink.md 3.10)."""
    d = os.path.dirname(os.path.abspath(path)) or "."
    while not os.path.isdir(d):
        d = os.path.dirname(d)
    try:
        r = subprocess.run(["git", "-C", d, "rev-parse", "--is-inside-work-tree"], capture_output=True, text=True)
    except OSError:
        return False
    return r.returncode == 0 and r.stdout.strip() == "true"


def load_segments(path, board_id):
    """[(addr, bytes)] for a build: the application .bin at 0x0800C000, and for an image merged with the codec
    (rfoundry_<board>_codec.bin, which runs to the end of flash) the codec sectors as a second segment."""
    data = open(path, "rb").read()
    codec = BOARDS[board_id]["codec"]
    if codec is None or APP_BASE + len(data) <= codec[0]:
        return [(APP_BASE, data)]
    if APP_BASE + len(data) != codec[1]:
        raise F4Error("%s runs to 0x%08X: a build merged with the codec runs to 0x%08X, a plain build ends before "
                      "0x%08X" % (path, APP_BASE + len(data), codec[1], codec[0]))
    cut = codec[0] - APP_BASE
    return [(APP_BASE, data[:cut].rstrip(b"\xff")), (codec[0], data[cut:])]


class F4Radio(stubtool.Radio):
    """A radio running the STM32F4 stub. port: a pyserial-like object; reopen: a callable that opens the port again
    (after the stub enumerated afresh) and returns it, or None."""

    def __init__(self, port, log=print, retries=3, reopen=None):
        super().__init__(port, log=log, retries=retries)
        self.reopen = reopen
        self.flash_kb = 0
        self.rdp = 0
        self.adopted = False
        self.version = 0           # from HELLO
        self.board = None          # the BOARDS key the stub is configured for (version 4), or None
        self.planned = None        # (key, new, kept, saved): an install's first plan, kept across its runs (write_image)
        self.record = b""          # the board record HELLO echoes

    def check_stub(self, image, load, size):
        check_stub_fits(image, load, size)

    # ---- talking to the stub
    def hello(self):
        r = self.request(OP_HELLO, retries=0, timeout=0.5)
        if r[:6] != b"F4STUB" or len(r) < 17:
            raise F4Error("unexpected hello %r: not the STM32F4 stub" % r[:16])
        self.version = r[6]
        self.max_payload = (r[7] << 8) | r[8]
        self.flash_kb = (r[9] << 8) | r[10]
        self.rdp = r[11]
        self.adopted = bool(r[12] & 1)
        self.app_base = int.from_bytes(r[13:17], "big")
        self.spi_size = int.from_bytes(r[17:21], "big") if len(r) >= 24 else 0
        self.spi_id = r[21:24].hex() if len(r) >= 24 else ""
        if self.version >= CONFIG_VERSION:
            if len(r) < HELLO_LEN or len(r) != HELLO_LEN + r[25]:
                raise F4Error("HELLO v%d is %d bytes: malformed" % (self.version, len(r)))
            self.record = bytes(r[HELLO_LEN:])
            self.board = board_by_id(r[24]) if r[12] & HELLO_CONFIGURED else None
        elif self.app_base != APP_BASE:
            raise F4Error("the stub reports the application at 0x%08X, this tool knows 0x%08X" % (self.app_base, APP_BASE))
        return self.version, self.max_payload

    def configure(self, board_id):
        """Send the board's record (CONFIG) and check the echo in the next HELLO; the stub writes nothing before. Also
        what stubtool.Radio.rfoundry_enter calls once the stub answers (board_id None there unless run() passed one). A stub
        already configured with exactly this record is left as it is. board_id None: keep what a configured stub has
        (an --attach without --board), else stay unconfigured (reads of the internal flash only). A stub before version
        4 (2, or 3 with only the image header) has no CONFIG: its wiring is built in (V2_WIRING), so it is refused for a
        radio whose record differs."""
        if board_id is not None and board_id not in BOARDS:
            raise F4Error("%s is not an STM32F4 radio this stub knows (%s)" % (board_id, ", ".join(BOARDS)))
        if self.version < CONFIG_VERSION:
            if board_id is not None and config_record(board_id)[1:] != V2_WIRING:
                raise F4Error("this stub (protocol %d) drives the SPI flash wiring built into it and can't serve "
                              "the %s: restart the radio and enter again" % (self.version, BOARDS[board_id]["name"]))
            self.board = board_id
            return
        if board_id is None:
            if self.board is not None:
                self.log("stub already configured for the %s" % BOARDS[self.board]["name"])
            return
        rec = config_record(board_id)
        if self.board == board_id and self.record == rec:
            return
        self.request(OP_CONFIG, rec, retries=0)
        self.hello()
        if self.board != board_id or self.record != rec or self.app_base != APP_BASE:
            self.board = None
            raise F4Error("the stub did not take the %s's board record (HELLO echoes %s): nothing written"
                          % (BOARDS[board_id]["name"], self.record.hex() or "none"))
        self.log("stub configured for the %s: %s" % (BOARDS[board_id]["name"], "SPI flash %d KB (JEDEC %s)" % (
            self.spi_size // 1024, self.spi_id) if self.spi_size else "no SPI flash answered"))

    def need_board(self, board_id=None):
        """Writes need the stub configured, for board_id when given"""
        if self.board is None or (board_id is not None and self.board != board_id):
            raise F4Refusal("the stub is not configured for %s: nothing written" % (
                BOARDS[board_id]["name"] if board_id else "a radio (pass --board)"))

    def attach(self):
        """After ENTER: the stub either adopted RadioFoundry's USB device (same port, answers at once) or enumerated again (the
        port goes away and comes back with the same serial number)."""
        end = time.monotonic() + 2.0
        while time.monotonic() < end:
            try:
                self.drain(0.05)
                self.hello()
                break
            except (stubtool.DumpError, OSError):
                time.sleep(0.1)
        else:
            if self.reopen is None:
                raise F4Error("the stub does not answer on this port, and no way to open it again was given")
            self.log("waiting for the stub's USB port to come back")
            try:
                self.port.close()
            except OSError:
                pass
            end = time.monotonic() + PORT_WAIT_S
            while True:
                try:
                    self.port = self.reopen()
                    self.hello()
                    break
                except (stubtool.DumpError, OSError):
                    if time.monotonic() > end:
                        raise F4Error("the stub's USB port did not come back within %d s: power-cycle the radio "
                                      "(RadioFoundry starts again) and check the cable" % PORT_WAIT_S)
                    time.sleep(0.3)
        self.log("STM32F4 stub v%d: %d KB flash, RDP byte 0x%02X, %s, USB %s" % (
            self.version, self.flash_kb, self.rdp,
            "configured for the %s" % BOARDS[self.board]["name"] if self.board else
            ("SPI flash %d KB (JEDEC %s)" % (self.spi_size // 1024, self.spi_id) if self.spi_size else
             "not configured yet" if self.version >= CONFIG_VERSION else "no SPI flash"),
            "adopted from RadioFoundry" if self.adopted else "enumerated again"))

    def peek(self, addr, n):
        return self.request(OP_PEEK, addr.to_bytes(4, "big") + n.to_bytes(2, "big"))

    @staticmethod
    def mem_byte(mem):
        return b"" if mem == MEM_INTERNAL else bytes([mem])

    def need_spi(self):
        if not self.spi_size:
            raise F4Error("the stub found no SPI flash (stub version %d%s)" % (
                self.version, ", not configured: pass --board" if self.version >= CONFIG_VERSION and self.board is None else ""))

    def sums(self, addr, count, mem=MEM_INTERNAL):
        """[(crc32, blank)] per 4 KB block from addr (internal flash, or the SPI flash from 0)."""
        out = []
        while count > 0:
            k = min(count, SUM_MAX)
            # internal flash reads at memory speed; the SPI flash at about 0.5 MB/s
            r = self.request(OP_SUMS, addr.to_bytes(4, "big") + k.to_bytes(2, "big") + self.mem_byte(mem),
                             timeout=1.0 + k * (0.01 if mem == MEM_INTERNAL else 0.02))
            if len(r) != 5 * k:
                raise F4Error("SUMS reply is %d bytes, wanted %d" % (len(r), 5 * k))
            out += [(int.from_bytes(r[i * 5:i * 5 + 4], "big"), r[i * 5 + 4] == 1) for i in range(k)]
            addr += k * BLOCK
            count -= k
        return out

    def blocks(self, a, count, mem=MEM_INTERNAL, wire=False):
        """Generator of the `count` 4 KB blocks from a, streamed (READ), each checked against the stub's CRC-32
        (FrameError when one doesn't match or a frame is damaged: the rest of the stream must then be drained).
        wire: (block, the bytes its frame took on the cable) instead."""
        self.port.reset_input_buffer()
        payload = a.to_bytes(4, "big") + bytes([count, 0]) + self.mem_byte(mem)
        self.port.write(bytes([0x02, OP_READ, 0, len(payload), stubtool.sum8(payload), 0x03]) + payload)
        for i in range(count):
            status, r = self.read_frame(2.0)
            if status != OK:
                raise F4Error("READ at 0x%08X refused: status 0x%02X" % (a, status))
            if len(r) < 7 or len(r) != 7 + ((r[5] << 8) | r[6]):
                raise stubtool.FrameError("READ record malformed")
            blk = self.unpack(int.from_bytes(r[:4], "big"), r[4], r[7:])
            if blk is None:
                raise stubtool.FrameError("0x%08X: block does not match the stub's CRC" % a)
            yield (blk, len(r) + 6) if wire else blk
            a += BLOCK

    def link_blocks(self, count):
        """check_link's read: blocks of the bootloader (never erased, so full blocks on a rerun too), streamed and
        checked by CRC. Yields the bytes each took on the cable."""
        for _, wire in self.blocks(FLASH_BASE, min(count, (APP_BASE - FLASH_BASE) // BLOCK), wire=True):
            yield wire

    def check_left_board(self, board):
        """A stub found left running serves the radio `board` names (the board its HELLO echoes), else nothing goes on"""
        if board is None and self.board is None:
            raise F4Refusal("a loader an earlier run left running answers, but which radio it serves is unknown: pass "
                            "--board. Nothing was sent")
        if board is not None and self.board is not None and self.board != board:
            raise F4Refusal("the loader left running on this port serves the %s, not the %s that --board or the image "
                          "names: wrong port? Nothing was sent" % (BOARDS[self.board]["name"], BOARDS.get(board, {}).get("name", board)))

    def take_left_running(self, board):
        """stubtool.Radio's, without its rate search: the stub's USB port has no rate. One short HELLO, so a silent
        radio fails fast"""
        self.drain(0.05)
        self.hello()
        self.check_left_board(board)
        self.log("RadioFoundry doesn't answer, but the loader an earlier run left running does: carrying on with it")

    # leave_loader (stubtool.Radio): never on a radio whose commit word reads erased (an install stopped part way):
    # the bootloader would stay in DFU, the radio dark
    UNCOMMITTED = "the commit word reads erased"

    def app_committed(self):
        return self.committed()

    def committed(self):
        """The application's first word is in: an install that stopped part way leaves it erased (sector 3 first)"""
        return self.w0() != 0xFFFFFFFF

    def reconnect(self):
        """After an install stopped mid-write: the stub still runs. Its port answers again, or comes back (attach)"""
        time.sleep(0.3)
        self.attach()

    def read_flash(self, addr, n, mem=MEM_INTERNAL):
        """n bytes (a multiple of 4 KB) from addr, every block checked against the stub's CRC-32."""
        if addr % BLOCK or n % BLOCK:
            raise F4Error("reads are whole 4 KB blocks")
        out = bytearray()
        a = addr
        fails = 0
        while a < addr + n:
            count = min(READ_PACK, (addr + n - a) // BLOCK)
            try:
                for blk in self.blocks(a, count, mem):
                    out += blk
                    a += BLOCK
                fails = 0
            except stubtool.FrameError as e:
                fails += 1
                if fails > self.retries:
                    raise F4Error("0x%08X: no clean read after %d tries (%s)" % (a, fails, e))
                self.log("0x%08X: %s, reading again" % (a, e))
                self.drain()
        return bytes(out)

    def protect(self):
        """The protected regions (board.toml [[flash.protect]], rfoundry/protect.py) of the board the stub is configured
        for. Every erase and program below checks them first, whoever calls it."""
        return BOARDS[self.board].get("protect", []) if self.board in BOARDS else []

    def guard(self, mem, start, end, action="write"):
        try:
            protect.check(self.protect(), mem, start, end, action)
        except protect.ProtectedError as e:
            raise F4Refusal(str(e))

    def erase(self, sector):
        sec = {i: (a, n) for i, a, n in f405_sectors(self.flash_kb)}
        if sector in sec:
            self.guard("progmem", sec[sector][0] - FLASH_BASE, sum(sec[sector]) - FLASH_BASE, "erase")
        self.request(OP_ERASE, bytes([sector]) + MAGIC.to_bytes(4, "big"), retries=0, timeout=ERASE_TIMEOUT)

    def program(self, addr, data):
        """Program data (a multiple of 4 bytes) at addr in pieces of up to 4 KB, skipping all-0xFF pieces (erased)."""
        if addr % 4 or len(data) % 4:
            raise F4Error("program 0x%08X+%d: words only" % (addr, len(data)))
        self.guard("progmem", addr - FLASH_BASE, addr + len(data) - FLASH_BASE)
        for off in range(0, len(data), BLOCK):
            piece = data[off:off + BLOCK]
            if piece != b"\xff" * len(piece):
                self.request(OP_PROGRAM, (addr + off).to_bytes(4, "big") + piece, retries=0, timeout=2.0)

    def reset_chip(self):
        """System reset: the bootloader runs, then the application (or stays in DFU if sector 3 is blank)."""
        self.request(OP_RESET, MAGIC.to_bytes(4, "big"), retries=0)

    # ---- whole-image work
    def check_board(self):
        if self.flash_kb != 1024:
            raise F4Error("the chip reports %d KB of flash; every radio in BOARDS has 1024" % self.flash_kb)

    def plan(self, board_id, segments, backup_dir=None, kept_files=()):
        """{sector index: new content} for every sector that holds firmware-owned flash, and which of those differ
        from the radio. Owned bytes come from the segments (0xFF where they have none); the rest is read back. A
        segment that covers the codec sectors whole (load_segments) makes them owned too."""
        owned = list(BOARDS[board_id]["owned"])
        codec = BOARDS[board_id]["codec"]
        if codec and any(a == codec[0] and len(d) == codec[1] - codec[0] for a, d in segments):
            owned.append(codec)
        for addr, data in segments:
            if not any(lo <= addr and addr + len(data) <= hi for lo, hi in owned):
                raise F4Refusal("image data at 0x%08X..0x%08X is outside the flash the firmware owns on the %s (%s): a "
                              "wrong board?" % (addr, addr + len(data) - 1, BOARDS[board_id]["name"],
                              ", ".join("0x%08X..0x%08X" % (lo, hi - 1) for lo, hi in owned)))
        if not segments or segments[0][0] != APP_BASE or len(segments[0][1]) < 8:
            raise F4Refusal("the image must start at 0x%08X with the vector table" % APP_BASE)
        sp = int.from_bytes(segments[0][1][:4], "little")
        if sp & 0x2FFE0000 != 0x20000000:
            raise F4Refusal("the image's first word 0x%08X is not a RAM stack pointer: the bootloader would not start it" % sp)
        new, changed, kept = {}, [], {}
        for idx, saddr, size in f405_sectors(self.flash_kb):
            parts = [(max(lo, saddr), min(hi, saddr + size)) for lo, hi in owned if lo < saddr + size and hi > saddr]
            if not parts:
                continue
            whole = parts == [(saddr, saddr + size)]
            buf = bytearray(b"\xff" * size) if whole else bytearray(self.read_flash(saddr, size))
            if not whole:
                if self.may_be_incomplete() and backup_dir:
                    buf = bytearray(self.kept_from_backup(board_id, idx, saddr, bytes(buf), parts, backup_dir, kept_files))
                kept[idx] = bytes(buf)
            for lo, hi in parts:
                buf[lo - saddr:hi - saddr] = b"\xff" * (hi - lo)
            for addr, data in segments:
                lo, hi = max(addr, saddr), min(addr + len(data), saddr + size)
                if lo < hi:
                    buf[lo - saddr:hi - saddr] = data[lo - addr:hi - addr]
            new[idx] = bytes(buf)
            have = self.sums(saddr, size // BLOCK)
            if any(zlib.crc32(buf[i * BLOCK:(i + 1) * BLOCK]) != crc for i, (crc, _) in enumerate(have)):
                changed.append(idx)
        if codec and codec not in owned:
            self.guard_codec(codec, [i for i in changed if i in new], {i: (a, s) for i, a, s in f405_sectors(self.flash_kb)})
        return new, changed, kept

    def uid(self):
        """The chip's unique ID as hex: a sector copy and an install's marker carry it, so a copy from another radio
        is never taken for this one"""
        if getattr(self, "_uid", None) is None:
            self._uid = self.peek(UID_ADDR, 12).hex()
        return self._uid

    def backup_stem(self, board_id, idx, saddr):
        return "%s_%s_sector%d_0x%08X" % (board_id, self.uid(), idx, saddr)

    def marker_path(self, board_id, backup_dir):
        """The install marker: written before the first erase, it names the sector copies this install saved, and is
        removed once the commit word verifies. A later run on an uncommitted radio takes the copies it names, and only
        those"""
        return os.path.join(backup_dir, "%s_%s_install.json" % (board_id, self.uid()))

    def kept_from_backup(self, board_id, idx, saddr, have, parts, backup_dir, kept_files=()):
        """On a radio whose last install stopped part way: a sector holding bytes that are not the firmware's may have
        been erased, or erased and partly programmed, before the stop. The copy that install saved (its marker names
        it, for this radio's UID), or one given with --kept, holds what belongs there when the flash outside the owned
        parts reads as that copy with some bytes erased (0xFF). Anything less certain is refused, never guessed."""
        outside = bytearray(b"\x01" * len(have))
        for lo, hi in parts:
            outside[lo - saddr:hi - saddr] = bytes(hi - lo)

        def fits(old):
            """None when old does not fit the flash; else how many bytes outside the owned parts read erased"""
            if len(old) != len(have):
                return None
            diff = [i for i in range(len(have)) if outside[i] and have[i] != old[i]]
            return len(diff) if all(have[i] == 0xFF for i in diff) else None
        named = None
        try:
            with open(self.marker_path(board_id, backup_dir)) as f:
                named = json.load(f).get(str(idx))
        except (OSError, ValueError):
            pass
        def ours(path):
            """A --kept file named for another radio (its UID) or another sector is never taken"""
            m = re.search(r"_([0-9a-f]{24})_sector(\d+)_", os.path.basename(path))
            return m is None or (m.group(1) == self.uid() and int(m.group(2)) == idx)
        given = [p for p in kept_files if ours(p) and fits(open(p, "rb").read()) is not None]
        for path in ([named] if named else []) + given:
            try:
                old = open(path, "rb").read()
            except OSError:
                continue
            n = fits(old)
            if n is None:
                continue
            if n:
                self.log("sector %d: %d bytes that are not the firmware's read erased after the stopped install; "
                         "taken from %s" % (idx, n, path))
            return old
        if named or kept_files:
            raise F4Refusal("sector %d holds codec bytes the stopped install may have erased, and %s does not match the "
                            "radio: give the copy saved for this radio (%s*.bin in %s) with --kept FILE. Nothing was "
                            "written" % (idx, named or "no --kept file", self.backup_stem(board_id, idx, saddr), backup_dir))
        # No marker: no install of this tool stopped after saving a copy. A copy for this radio whose bytes the flash
        # now shows erased says otherwise (a marker lost): ask which copy, never pick one by date
        stem = self.backup_stem(board_id, idx, saddr)
        try:
            names = sorted(n for n in os.listdir(backup_dir) if n.startswith(stem) and n.endswith(".bin"))
        except OSError:
            names = []
        hits = [n for n in names if fits(open(os.path.join(backup_dir, n), "rb").read())]
        if hits:
            raise F4Refusal("sector %d reads partly erased where codec bytes were, and no install marker says which saved "
                            "copy belongs there (%s in %s): give the right one with --kept FILE. Nothing was written"
                            % (idx, ", ".join(hits), backup_dir))
        return have

    def write_marker(self, board_id, backup_dir, saved):
        """The install marker (marker_path): {sector index: the copy saved for it}"""
        path = self.marker_path(board_id, backup_dir)
        if inside_git_tree(path):
            raise F4Refusal("%s is inside a git work tree: flash contents are never written there" % path)
        with open(path, "w") as f:
            json.dump({str(i): p for i, p in saved.items()}, f)

    def clear_marker(self, board_id, backup_dir):
        try:
            os.remove(self.marker_path(board_id, backup_dir))
        except OSError:
            pass

    def save_backup(self, board_id, idx, saddr, data, backup_dir):
        """A copy of a sector before its first erase. An earlier copy is never overwritten: one with the same bytes
        stands, a different one gets a new name beside it"""
        stem = os.path.join(backup_dir, self.backup_stem(board_id, idx, saddr))
        path, n = stem + ".bin", 1
        while os.path.exists(path):
            if open(path, "rb").read() == data:
                return path
            n += 1
            path = "%s_%d.bin" % (stem, n)
        if inside_git_tree(path):
            raise F4Error("%s is inside a git work tree: flash contents are never written there" % path)
        with open(path, "wb") as f:
            f.write(data)
        self.log("sector %d's current content saved to %s (it holds codec bytes)" % (idx, path))
        return path

    def guard_codec(self, codec, changed, sec):
        """Refuse a plain image that would erase a sector holding the radio's codec, before any erase. The codec's
        descriptor at the end of the codec flash says where every window is (docs/spec/codec-placement.md); a codec
        placed by an earlier release can lie in what is now the application's flash. Moving it takes a build merged
        with the codec, which rfoundry and the web flasher make from a copy read back from the radio first."""
        at = codec[1] - DESC_LEN
        w = struct.unpack_from("<%dI" % (DESC_LEN // 4), self.read_flash(codec[1] - BLOCK, BLOCK), BLOCK - DESC_LEN)
        if w[0] != DESC_MAGIC or w[1] != 1 or not 0 < w[6] <= 5:
            return
        wins = [(w[3], w[4])] + [(w[7 + 3 * i], w[8 + 3 * i]) for i in range(w[6])]
        hit = sorted({i for i in changed for a, n in wins if a < sum(sec[i]) and a + n > sec[i][0]})
        if hit:
            raise CodecGuardError("sector(s) %s hold the radio's codec (its descriptor at 0x%08X says so), which this build "
                          "would erase: nothing was written. Install with rfoundry flash or the web flasher, which read "
                          "the codec back and move it, or write a build merged with the codec (_codec.bin)"
                          % (", ".join(map(str, hit)), at))

    def write_image(self, board_id, segments, backup_dir=None, progress=None, kept_files=()):
        """Install a build. Order (the stub's interlock enforces it): erase sector 3 first, so the bootloader stays in
        DFU from here until the end; erase and program every other changed sector; program sector 3 except its first
        word; verify everything by CRC; program the first word (the commit); verify it. Returns (written, unchanged)."""
        check_kept_files(kept_files)
        self.read_state()                       # first, before any step that can fail: an earlier install that stopped
        self.check_board()
        self.need_board(board_id)
        sec = {i: (a, s) for i, a, s in f405_sectors(self.flash_kb)}
        # Planned once per install: a later run (keep_installing) would read sectors this one left erased or half
        # written, so it keeps the first plan's content and only asks again which sectors still differ
        key = (board_id, tuple((a, hashlib.sha256(d).digest()) for a, d in segments))
        if self.planned and self.planned[0] == key:
            new, kept, saved = self.planned[1], self.planned[2], self.planned[3]
            changed = [i for i in new if self.differs(sec[i][0], new[i])]
        else:
            new, changed, kept = self.plan(board_id, segments, backup_dir, kept_files)
            for idx in changed:			# refused before the first erase, not halfway through
                self.guard("progmem", sec[idx][0] - FLASH_BASE, sum(sec[idx]) - FLASH_BASE, "erase")
            saved = {}
            for idx in changed:
                if idx in kept:			# bytes that are not ours: a copy first
                    if backup_dir is None:
                        raise F4Refusal("sector %d holds bytes that are not the firmware's (the codec): give a backup "
                                      "directory outside any git tree" % idx)
                    saved[idx] = self.save_backup(board_id, idx, sec[idx][0], kept[idx], backup_dir)
            if not saved and backup_dir and not self.may_be_incomplete():
                self.clear_marker(board_id, backup_dir)     # a complete radio: a marker left behind names nothing now
            self.planned = (key, new, kept, saved)
        if not changed:
            # every sector holds the build already: the same build again, or a rerun after a stop that came once the
            # commit word was in. The commit checked as at the end of an install, then the same clean-up
            if self.differs(APP_BASE, new[3][:BLOCK]):
                raise F4Error("the commit word did not verify")
            self.log("every sector already holds this build: the install is complete")
            self.flash_touched = False
            self.planned = None
            if saved:
                self.clear_marker(board_id, backup_dir)
            return 0, len(new)
        order = [3] + [i for i in changed if i != 3]
        steps = len(order)
        n = 0
        committing = False
        if not self.link_checked:
            self.check_link()           # nothing erased yet: a link that damages frames stops here
            self.link_checked = True
        if saved:                       # right before the first erase: a link check that failed leaves no marker
            self.write_marker(board_id, backup_dir, saved)
        self.flash_touched = self.run_wrote = True
        try:
            self.erase(3)			# a failure in it leaves sector 3 partly erased: no longer committed either
            for n, idx in enumerate(order[1:], 1):
                if progress:
                    progress(n, steps)
                a, _ = sec[idx]
                self.sector_again("sector %d" % idx, lambda: (self.erase(idx), self.program(a, new[idx])))
            n = steps
            if progress:
                progress(steps, steps)
            self.sector_again("sector 3", lambda: self.program(APP_BASE + 4, new[3][4:]),
                              lambda: (self.erase(3), self.program(APP_BASE + 4, new[3][4:])))
            expect = {i: new[i] for i in order}
            expect[3] = b"\xff\xff\xff\xff" + new[3][4:]
            bad = [i for i in order if self.differs(sec[i][0], expect[i])]
            if bad:
                raise F4Error("verify before the commit: sector(s) %s differ" % bad)
            committing = True
            try:
                self.program(APP_BASE, new[3][:4])
            except stubtool.StatusError:
                raise
            except stubtool.DumpError as e:
                # Its reply lost: the word may be in. Written or still erased, the CRC below says which
                self.resync("the commit word", e)
                if self.w0() == 0xFFFFFFFF:
                    self.program(APP_BASE, new[3][:4])
            if self.differs(APP_BASE, new[3][:BLOCK]):
                raise F4Error("the commit word did not verify")
            self.flash_touched = False          # the commit word written and verified: complete again
            self.planned = None                 # the next install plans afresh
            if saved:
                self.clear_marker(board_id, backup_dir)
        except (stubtool.DumpError, OSError) as e:
            # From the first erase on, any failure leaves the radio in DFU. Said plainly: a bare "cable pulled" or
            # "no answer" read as harmless, and a script that went on (reset, cleanup) left the owner to find it
            cause = failure_cause(e, self.port)
            raise UncommittedError(commit_note(cause) if committing else
                                   uncommitted_note(n or 1, steps, cause), str(cause)) from e
        except KeyboardInterrupt:
            # Stopped by hand: the same state, said before the stop goes on (main prints only "stopped")
            self.log(commit_note("stopped by hand") if committing else
                     uncommitted_note(n or 1, steps, "stopped by hand"))
            raise
        return len(order), len(new) - len(order)

    def resync(self, what, e):
        """After a request with no clean reply: let the stub finish what it was doing, drop whatever came late, and
        check it answers again (else the error stands)"""
        self.log("%s: %s; once more" % (what, e))
        time.sleep(0.3)
        self.port.reset_input_buffer()
        self.request(OP_HELLO, retries=2, timeout=0.5)

    def sector_again(self, what, job, again=None):
        """job (a sector's erase and program), and once more (again, else job) when a request in it had no clean reply.
        The stub may have done the request whose reply was lost: a program again over it is refused (not blank), so the
        second try erases the sector first. A refusal (a status) is not retried"""
        try:
            job()
        except stubtool.StatusError:
            raise
        except stubtool.DumpError as e:
            self.resync(what, e)
            (again or job)()

    def w0(self):
        """The application's first word (the commit): 0xFFFFFFFF while the install is uncommitted"""
        return int.from_bytes(self.request(OP_PEEK, APP_BASE.to_bytes(4, "big") + (4).to_bytes(2, "big")), "little")

    def differs(self, addr, data):
        sums = self.sums(addr, len(data) // BLOCK)
        return any(zlib.crc32(data[i * BLOCK:(i + 1) * BLOCK]) != crc for i, (crc, _) in enumerate(sums))

    def verify_file(self, data, start=FLASH_BASE, mem=MEM_INTERNAL):
        """Block addresses where the flash differs from data (a whole number of 4 KB blocks from start)."""
        sums = []
        for off in range(0, len(data) // BLOCK, 256):         # 1 MB per request: a slow SPI flash stays in its time-out
            sums += self.sums(start + off * BLOCK, min(256, len(data) // BLOCK - off), mem)
        return [start + i * BLOCK for i, (crc, _) in enumerate(sums) if zlib.crc32(data[i * BLOCK:(i + 1) * BLOCK]) != crc]

    def spi_erase(self, addr):
        self.guard("data", addr, addr + BLOCK, "erase")
        self.request(OP_XERASE, addr.to_bytes(4, "big") + MAGIC.to_bytes(4, "big"), retries=0, timeout=2.0)

    def spi_write(self, data, start=0, progress=None):
        """Write data (whole 4 KB sectors) into the SPI flash from start: only the sectors whose CRC differs are erased
        and programmed (blank pieces skipped), each read back by the stub, then all checked again. A restore: the
        board's protected regions are carved out, so the radio keeps its own factory data there whatever the file
        holds. Returns (written, unchanged); protected sectors count as unchanged."""
        self.need_spi()
        self.need_board()
        if start % BLOCK or len(data) % BLOCK or start + len(data) > self.spi_size:
            raise F4Error("SPI flash writes are whole 4 KB sectors inside the chip's %d KB" % (self.spi_size // 1024))
        keep = protect.overlapping(self.protect(), "data", start, start + len(data))
        if keep:
            self.log("left as the radio has them (protected): %s" % "; ".join(protect.describe(p) for p in keep))
        free = set(protect.carved_units(self.protect(), "data", start, start + len(data), BLOCK))
        todo = [a for a in self.verify_file(data, start, MEM_SPI) if a in free]
        for n, a in enumerate(todo, 1):
            sec = data[a - start:a - start + BLOCK]
            self.spi_erase(a)
            for off in range(0, BLOCK, 1024):
                piece = sec[off:off + 1024]
                if piece != b"\xff" * len(piece):
                    self.request(OP_XPROGRAM, (a + off).to_bytes(4, "big") + piece, retries=0, timeout=2.0)
            if progress:
                progress(n, len(todo))
        bad = [a for a in self.verify_file(data, start, MEM_SPI) if a in free] if todo else []
        if bad:
            raise F4Error("SPI flash verify: %d sector(s) differ, first at 0x%06X" % (len(bad), bad[0]))
        return len(todo), len(data) // BLOCK - len(todo)

    # ---- the SPI flash's security registers (docs/spec/stub-stm32f4.md 6.2): three 256-byte registers, which the
    # DM-1701 family's factory fills with calibration (1, 2) and flags (3). Each has a one-time lock bit in status
    # register 2 (LB1-LB3); nothing here, or in the stub, ever writes a status register
    def need_sreg(self):
        self.need_spi()
        if self.version < SREG_VERSION:
            raise F4Error("this stub (protocol %d) has no security register ops: restart the radio and enter again "
                          "with this tool's stub" % self.version)
        if self.spi_id[:2] != "%02x" % SREG_MFR:
            raise F4Error("the SPI flash (JEDEC %s) is not a Winbond part: its security register commands are not "
                          "known, nothing sent" % self.spi_id)

    def sr2(self):
        """Status register 2 (read only)"""
        self.need_sreg()
        r = self.request(OP_SREAD, b"\x00")
        if len(r) != 1:
            raise F4Error("SREAD 0 reply is %d bytes, wanted 1" % len(r))
        return r[0]

    @staticmethod
    def sreg_locks(sr2):
        """[locked] for registers 1-3, from status register 2's LB1-LB3"""
        return [bool(sr2 & (SR2_LB1 << i)) for i in range(SREG_COUNT)]

    def sreg_read(self, reg):
        """(status register 2, register reg's 256 bytes), checked against the stub's CRC-32"""
        self.need_sreg()
        if not 1 <= reg <= SREG_COUNT:
            raise F4Error("security registers are 1 to %d" % SREG_COUNT)
        for _ in range(self.retries + 1):
            r = self.request(OP_SREAD, bytes([reg]))
            if len(r) != 5 + SREG_LEN:
                raise F4Error("SREAD %d reply is %d bytes, wanted %d" % (reg, len(r), 5 + SREG_LEN))
            data = bytes(r[5:])
            if zlib.crc32(data) & 0xFFFFFFFF == int.from_bytes(r[1:5], "big"):
                return r[0], data
            self.log("security register %d: CRC mismatch, reading again" % reg)
        raise F4Error("security register %d: no read matching the stub's CRC after %d tries" % (reg, self.retries + 1))

    def sreg_read_all(self):
        """(status register 2, the three registers: 768 bytes)"""
        out, sr2 = b"", 0
        for reg in range(1, SREG_COUNT + 1):
            sr2, data = self.sreg_read(reg)
            out += data
        return sr2, out

    @staticmethod
    def sreg_slice(data, reg):
        return data[(reg - 1) * SREG_LEN:reg * SREG_LEN]

    def sreg_write(self, data, backup_dir):
        """Put data (768 bytes: registers 1-3) into the security registers, writing only the registers that differ.
        Refused before anything is sent when a register to write is locked, or data has another length. The current
        content is saved to backup_dir first (never inside a work tree). Each register is erased, programmed and read
        back by the stub, then all three are read again here. Returns the registers written."""
        self.need_board()
        self.need_sreg()
        if len(data) != SREG_COUNT * SREG_LEN:
            raise F4Error("security register data is %d bytes, not %d (registers 1-%d): nothing written"
                          % (len(data), SREG_COUNT * SREG_LEN, SREG_COUNT))
        sr2, have = self.sreg_read_all()
        todo = [reg for reg in range(1, SREG_COUNT + 1) if self.sreg_slice(have, reg) != self.sreg_slice(data, reg)]
        if not todo:
            return []
        for reg in todo:		# factory calibration and flags: refused, not carved (a register is all or nothing)
            self.guard("secreg", (reg - 1) * SREG_LEN, reg * SREG_LEN)
        locked = [reg for reg in todo if self.sreg_locks(sr2)[reg - 1]]
        if locked:
            raise F4Error("security register(s) %s differ but are locked for good (status register 2 = 0x%02X): "
                          "nothing written" % (", ".join(map(str, locked)), sr2))
        if backup_dir is None:
            raise F4Error("give a backup directory: the security registers' current content is saved first")
        path = os.path.join(backup_dir, "%s_secreg_%s.bin" % (self.board, time.strftime("%Y%m%d-%H%M%S")))
        if inside_git_tree(path):
            raise F4Error("%s is inside a work tree: factory calibration is never written there" % path)
        with open(path, "wb") as f:
            f.write(have)
        self.log("security registers' current content saved to %s" % path)
        for reg in todo:
            try:
                self.request(OP_SWRITE, bytes([reg]) + MAGIC.to_bytes(4, "big") + self.sreg_slice(data, reg),
                             retries=0, timeout=SREG_TIMEOUT)
            except stubtool.DumpError as e:
                raise F4Error("security register %d: %s (0x0F: refused, locked; 0x10: did not read back as written). "
                              "The old content is in %s" % (reg, e, path))
        _, now = self.sreg_read_all()
        bad = [reg for reg in range(1, SREG_COUNT + 1) if self.sreg_slice(now, reg) != self.sreg_slice(data, reg)]
        if bad:
            raise F4Error("security register(s) %s differ after the write. The old content is in %s"
                          % (", ".join(map(str, bad)), path))
        return todo

    def dump(self, path, start=FLASH_BASE, end=None, progress=None, mem=MEM_INTERNAL):
        if end is None:
            end = start + (self.spi_size if mem == MEM_SPI else self.flash_kb * 1024)
        if inside_git_tree(path):
            raise F4Error("%s is inside a git work tree: a flash dump holds the stock bootloader and the codec, which "
                          "are never committed" % path)
        with open(path, "wb") as f:
            a = start
            while a < end:
                n = min(64 * BLOCK, end - a)
                f.write(self.read_flash(a, n, mem))
                a += n
                if progress:
                    progress(a, end)


def board_from_version(radio, version=None):
    """The board id from a running RadioFoundry's debug link VERSION reply (board=...), or None (also when nothing
    answers: a stub an earlier install left running, which rfoundry_enter takes over). version: what
    stubtool.debuglink_version already read."""
    name = (version if version is not None else stubtool.debuglink_version(radio))[1]
    return board_for(name) if name else None


def stub_stack_top(image):
    """The initial stack pointer the image's entry code loads, or None if the image does not start with f4stub_entry
    (stub/stm32f4/f4stub_main.c): `ldr r1, [pc, #imm]` and `mov sp, r1`, the literal in the pool after the branch."""
    if len(image) < 8 or image[1] != 0x49 or image[2:4] != b"\x8d\x46":
        return None
    lit = 4 + image[0] * 4                     # Thumb LDR literal: Align(PC, 4) + imm8 * 4, PC = 4 here
    if lit + 4 > len(image):
        return None
    return int.from_bytes(image[lit:lit + 4], "little")


def check_stub_fits(image, load, size):
    """Refuse an image that is not the STM32F4 stub, or a span RadioFoundry reports that is not where the stub runs. RadioFoundry stages
    the image in an 8 KB buffer and copies it to its link address before the jump (docs/spec/debuglink.md 3.18), so
    the HR_C7000 rule (bss and stack inside the span) does not apply: after the jump the stub owns all of SRAM."""
    top = stub_stack_top(image)
    if top is None or b"F4STUB" not in image:
        raise F4Error("this does not look like the STM32F4 stub image (no f4stub_entry code at its start)")
    if load != RUN_ADDR:
        raise F4Error("RadioFoundry reports its stub span at 0x%X; the STM32F4 stub runs at 0x%X" % (load, RUN_ADDR))
    if not RUN_ADDR + len(image) < top <= RUN_ADDR + SRAM_SIZE:
        raise F4Error("this stub image's stack top 0x%X is outside the SRAM it runs in (0x%X-0x%X)"
                      % (top, RUN_ADDR, RUN_ADDR + SRAM_SIZE))


# The image header (stub/stm32f4/f4stub_header.h, docs/spec/stub-stm32f4.md 3.1): 16 bytes at offset 0x10, little
# endian. RadioFoundry started with CONFIG_WATCHDOG enters only a stub whose header has the magic, a version of at least
# HDR_VERSION_FEEDS_IWDG and the feed flag. --self-test checks these numbers against f4stub_header.h
HDR_OFFSET, HDR_MAGIC, HDR_LAYOUT, HDR_SIZE = 0x10, 0x48533446, 1, 16
HDR_VERSION_FEEDS_IWDG, HDR_FLAG_FEEDS_IWDG = 3, 0x1


def stub_header(image):
    """The image header as a dict (layout, size, version, flags, feeds_iwdg), or None when the image has none (every
    stub before version 3)."""
    if len(image) < HDR_OFFSET + HDR_SIZE:
        return None
    magic, layout, size, version, flags = struct.unpack_from("<IHHII", image, HDR_OFFSET)
    if magic != HDR_MAGIC or layout < HDR_LAYOUT or size < HDR_SIZE:
        return None
    return {"layout": layout, "size": size, "version": version, "flags": flags,
            "feeds_iwdg": version >= HDR_VERSION_FEEDS_IWDG and bool(flags & HDR_FLAG_FEEDS_IWDG)}


def describe_stub(image):
    h = stub_header(image)
    if h is None:
        return "STM32F4 stub image (%d bytes, no header: older than version %d, which a watchdog build refuses)" % (
            len(image), HDR_VERSION_FEEDS_IWDG)
    return "STM32F4 stub image v%d (%d bytes%s)" % (h["version"], len(image),
                                                    ", feeds the IWDG" if h["feeds_iwdg"] else "")


def stub_image():
    """The embedded stub build, checked against its SHA-256"""
    blob = zlib.decompress(base64.b64decode("".join(F4STUB_B64)))
    if hashlib.sha256(blob).hexdigest() != F4STUB_SHA256:
        raise F4Error("the embedded STM32F4 stub fails its own checksum")
    return blob


def embed(path):
    """Rewrite the embedded stub in this file from a build"""
    blob = open(path, "rb").read()
    b64 = base64.b64encode(zlib.compress(blob, 9)).decode()
    lines = ["# --- F4STUB begin (f4stub.py --embed rewrites everything up to the end marker)",
             'F4STUB_SHA256 = "%s"' % hashlib.sha256(blob).hexdigest(), "F4STUB_B64 = ("]
    lines += ['    "%s"' % b64[i:i + 104] for i in range(0, len(b64), 104)]
    lines += [")", "# --- F4STUB end"]
    me = os.path.abspath(__file__)
    text = open(me).read()
    a = text.index("# --- F4STUB begin")
    b = text.index("# --- F4STUB end") + len("# --- F4STUB end")
    open(me, "w").write(text[:a] + "\n".join(lines) + text[b:])
    print("embedded %s: %d bytes, sha256 %s" % (path, len(blob), hashlib.sha256(blob).hexdigest()))


def check_kept_files(paths):
    """Every --kept file is there and readable, before anything is sent or read: a missing one is the user's typo,
    never a sign that the radio may have no firmware"""
    for path in paths or ():
        if not os.path.isfile(path) or not os.access(path, os.R_OK):
            raise F4Refusal("--kept %s: no such file. Nothing was written" % path)


def leave_stub(radio, a, board, log=print):
    """After a refusal that wrote nothing: reset the radio out of the stub, so it starts its firmware as before, and
    say how to leave the stub by hand if the reset did not get through."""
    cmd = "stubtool.py %s --attach --board %s --boot reset" % (getattr(a, "port", None) or "PORT", board)
    try:
        radio.restart_firmware()            # refused unless the radio's commit word reads in (fails closed)
        log("nothing was written; the radio was reset out of the stub and starts its firmware as before")
    except (stubtool.DumpError, OSError) as e:
        log("nothing was written, but the reset out of the stub failed (%s)" % e)
    log("if the radio still runs the stub, leave it with: %s" % cmd)


def run(a, port, reopen, log=print):
    """stubtool.py's STM32 branch: a is its parsed arguments, port the open serial port."""
    radio = F4Radio(port, log=log, retries=a.retries, reopen=reopen)
    board = a.board
    check_kept_files(getattr(a, "kept", None))
    if a.rfoundry_enter:
        version = getattr(a, "dl_version", None) or stubtool.debuglink_version(radio)     # the one debug link probe
        found = board_from_version(radio, version)
        if board is None:
            board = found
        elif found is not None and found != board:
            raise F4Error("the radio says it is a %s, not a %s" % (found, board))
        if board is None and not version[0] and a.write_app:
            # RadioFoundry silent (an install that stopped part way, run again as it was): the image names the radio
            # when the loader left running doesn't (check_left_board compares the two)
            board = stubtool.image_board(open(a.write_app, "rb").read(), BOARDS)
        image = open(a.rfoundry_stub, "rb").read() if a.rfoundry_stub else stub_image()
        log(describe_stub(image))
        radio.rfoundry_enter(image, RUN_ADDR, board=board, version=version)
        if board is None and radio.board is not None:
            board = radio.board            # the radio a stub left running was configured for (check_left_board)
    else:
        radio.attach()                     # whether the flash is complete is read from the radio (write_image)
        if board is None and radio.board is not None:
            board = radio.board            # a stub configured by an earlier run
    radio.check_board()
    radio.configure(board)
    if a.write_app:
        if board is None:
            raise F4Error("which radio? pass --board (%s)" % ", ".join(sorted(BOARDS)))
        segs = load_segments(a.write_app, board)
        t0 = time.monotonic()
        try:
            nw, nk = stubtool.keep_installing(radio, lambda: radio.write_image(
                board, segs, backup_dir=a.backup_dir or os.path.expanduser("~"), kept_files=getattr(a, "kept", None) or (),
                progress=lambda i, n: log("sector step %d of %d" % (i, n))), log=log)
        except stubtool.Refusal as e:
            if not radio.may_be_incomplete():
                if isinstance(e, CodecGuardError):
                    leave_stub(radio, a, board, log)
                raise
            # never restarted: the application may not be committed. The refusal alone would leave out that the radio
            # has no complete firmware and must stay on (the web page's stubPanel says it too)
            raise F4Refusal("%s. The radio has no complete firmware: an install stopped part way. %s"
                            % (str(e).rstrip("."), finish_note())) from e
        except stubtool.LinkError:
            leave_stub(radio, a, board, log)   # the firmware as it was: restarted into it
            raise
        log("%s: %s, %s, verified by CRC, %.0f s" % (
            a.write_app, " + ".join("%d bytes at 0x%08X" % (len(d), ad) for ad, d in segs),
            "%d sector(s) written, %d unchanged" % (nw, nk) if nw else "already complete (%d sectors unchanged)" % nk,
            time.monotonic() - t0))
    if a.peek:
        addr, n = stubtool.parse_range(a.peek, 0)
        data = b"".join(radio.peek(addr + i, min(1024, n - i)) for i in range(0, n, 1024))
        for i in range(0, len(data), 16):
            log("%08X  %s" % (addr + i, data[i:i + 16].hex(" ")))
    if a.verify_progmem:
        data = open(a.verify_progmem, "rb").read()
        bad = radio.verify_file(data[:len(data) // BLOCK * BLOCK])
        log("internal flash vs %s: %s" % (a.verify_progmem, "identical" if not bad else
            "%d blocks differ, first at 0x%08X" % (len(bad), bad[0])))
    if a.progmem:
        lo, hi = stubtool.parse_range(a.progmem_range, radio.flash_kb * 1024)
        t0 = time.monotonic()
        radio.dump(a.progmem, FLASH_BASE + lo // BLOCK * BLOCK, FLASH_BASE + (hi + BLOCK - 1) // BLOCK * BLOCK)
        log("%s: internal flash 0x%X..0x%X in %.0f s; sha256 %s" % (a.progmem, lo, hi, time.monotonic() - t0,
                                                                    stubtool.fingerprint(a.progmem)))
    if a.q128 or a.verify_q128 or a.write_q128:
        radio.need_spi()
    if a.verify_q128:
        data = open(a.verify_q128, "rb").read()
        bad = radio.verify_file(data[:len(data) // BLOCK * BLOCK], 0, MEM_SPI)
        log("SPI flash vs %s: %s" % (a.verify_q128, "identical" if not bad else
            "%d blocks differ, first at 0x%06X" % (len(bad), bad[0])))
    if a.q128:
        lo, hi = stubtool.parse_range(a.q128_range, radio.spi_size)
        lo, hi = lo // BLOCK * BLOCK, min(radio.spi_size, (hi + BLOCK - 1) // BLOCK * BLOCK)
        t0 = time.monotonic()
        radio.dump(a.q128, lo, hi, mem=MEM_SPI)
        log("%s: SPI flash 0x%X..0x%X in %.0f s; sha256 %s" % (a.q128, lo, hi, time.monotonic() - t0,
                                                              stubtool.fingerprint(a.q128)))
    if a.write_q128:
        data = open(a.write_q128, "rb").read()
        start = stubtool.parse_range(a.q128_range, radio.spi_size)[0] if a.q128_range else 0
        t0 = time.monotonic()
        nw, nk = radio.spi_write(data, start, progress=lambda i, n: log("SPI sector %d of %d" % (i, n)) if i % 64 == 0 or i == n else None)
        log("%s: SPI flash from 0x%06X, %d sector(s) written, %d unchanged, verified by CRC, %.0f s" % (
            a.write_q128, start, nw, nk, time.monotonic() - t0))
    if a.secreg or a.write_secreg:
        def locks(sr2):
            return "status register 2 = 0x%02X, %s" % (sr2, ", ".join(
                "register %d %s" % (i + 1, "LOCKED (one-time)" if lk else "unlocked")
                for i, lk in enumerate(F4Radio.sreg_locks(sr2))))
        log("SPI flash security registers: %s" % locks(radio.sr2()))
    if a.secreg:
        if inside_git_tree(a.secreg):
            raise F4Error("%s is inside a git work tree: factory calibration is never written there" % a.secreg)
        _, data = radio.sreg_read_all()
        with open(a.secreg, "wb") as f:
            f.write(data)
        log("%s: security registers 1-3 (768 bytes, each checked by CRC); sha256 %s" % (
            a.secreg, stubtool.fingerprint(a.secreg)))
    if a.write_secreg:
        if not a.confirm_secreg:
            raise F4Error("--write-secreg rewrites the factory calibration: add --confirm-secreg")
        if board is None:
            raise F4Error("which radio? pass --board (%s)" % ", ".join(sorted(BOARDS)))
        data = open(a.write_secreg, "rb").read()
        done = radio.sreg_write(data, a.backup_dir or os.path.expanduser("~"))
        log("%s: %s" % (a.write_secreg, "security register(s) %s written, each read back" % ", ".join(map(str, done))
                        if done else "all three registers already hold it, nothing written"))
    if a.boot:
        if a.boot != "reset":
            raise F4Error("on the STM32 radios --boot takes only reset")
        if not a.write_app:
            radio.restart_firmware()
        elif not stubtool.restart_after_install(radio, log=log):
            return 0                       # installed and verified; the radio is restarted by hand
        log("reset sent: the bootloader starts the application (or stays in DFU if none is committed)")
    else:
        log(stubtool.restart_hint(board))
    return 0


# ---- self-test: the stub's rules simulated behind a fake serial port

class FakeF4:
    """The stub's protocol and safety rules (stub/common/stubeng.c) on a simulated 1 MB flash."""

    def __init__(self, flash, flash_kb=1024, fail_after=None, spi=None, version=VERSION):
        self.version = version
        self.record = b"" if version >= CONFIG_VERSION else bytes([1]) + V2_WIRING     # version 2: wiring built in
        self.configs = 0
        self.flash = bytearray(flash)
        self.spi = bytearray(spi) if spi is not None else None
        self.flash_kb = flash_kb
        self.inb = bytearray()
        self.out = bytearray()
        self.timeout = 0.02
        self.erased, self.programs, self.resets = [], 0, 0
        self.fail_after = fail_after        # programs before the "cable" is pulled
        self.fail_once = False              # ... and plugged back in at once (the stub still runs)
        self.read_flips = 0                 # this many READ blocks arrive with a byte changed (their CRC then fails)
        self.badsum = 0                     # this many requests arrive damaged (the stub answers BADSUM)
        self.probes = 0                     # link check frames seen (an op no stub takes)
        self.reads = []                     # (address, blocks) of each READ
        self.on_probe = None                # (attribute, count): damage set once the link check starts
        self.lose = {}                      # {op: [n, ...]}: the reply to that op's nth request (from 1) never comes
        self.seen = {}                      # ... the op's requests so far
        self.jedec = bytes([0xEF, 0x40, 0x18])
        self.uid = bytes(range(0x31, 0x3D))   # the chip's unique ID (PEEK at UID_ADDR)
        # The security registers (version 5): 3 x 256 bytes, status register 2 (QE set, as many chips ship) and the
        # registers each SWRITE erased
        self.sregs = [bytearray((i * 17 + r * 5) & 0xFF for i in range(SREG_LEN)) for r in range(SREG_COUNT)]
        self.sr2 = 0x02
        self.sreg_writes = []
        self.crc_flips = 0

    def reset_input_buffer(self):
        self.out.clear()

    def flush(self):
        pass

    def close(self):
        pass

    def read(self, n):
        r = bytes(self.out[:n])
        del self.out[:n]
        return r

    def frame(self, st, body=b""):
        self.out += bytes([0x02, st, len(body) >> 8, len(body) & 0xFF, stubtool.sum8(body), 0x03]) + bytes(body)

    def write(self, b):
        if self.fail_after is not None and self.programs >= self.fail_after:
            if self.fail_once:
                self.fail_after = None
            raise OSError("cable pulled")
        self.inb += b
        while len(self.inb) >= 6:
            n = (self.inb[2] << 8) | self.inb[3]
            if len(self.inb) < 6 + n:
                return
            op, body = self.inb[1], bytes(self.inb[6:6 + n])
            del self.inb[:6 + n]
            if op == 0x0E and self.on_probe:
                setattr(self, *self.on_probe)
                self.on_probe = None
            if self.badsum:
                self.badsum -= 1
                self.frame(stubtool.BADSUM)
                continue
            self.handle(op, body)

    def mem(self, p, base_len, addr):
        """(buffer, offset) for a SUMS / READ request's memory byte"""
        if len(p) > base_len and p[base_len] == MEM_SPI:
            return self.spi, addr
        return self.flash, addr - FLASH_BASE

    def w(self, addr):
        o = addr - FLASH_BASE
        return int.from_bytes(self.flash[o:o + 4], "little")

    def handle(self, op, p):
        self.seen[op] = self.seen.get(op, 0) + 1
        if self.seen[op] in self.lose.get(op, ()):
            mark = len(self.out)
            self.handle_op(op, p)           # done, the reply lost on the way
            del self.out[mark:]
            return
        self.handle_op(op, p)

    def handle_op(self, op, p):
        if op in (OP_ERASE, OP_PROGRAM, OP_XERASE, OP_XPROGRAM, OP_SWRITE) and not self.record:
            return self.frame(NOCONFIG)
        if op == OP_HELLO:
            rec = self.record
            on = bool(rec) and self.version >= CONFIG_VERSION
            body = (b"F4STUB" + bytes([self.version]) + (4104).to_bytes(2, "big") + self.flash_kb.to_bytes(2, "big")
                    + bytes([0x55, 1 | (HELLO_CONFIGURED if on else 0)])
                    + (int.from_bytes(rec[8:12], "big") if rec else 0).to_bytes(4, "big")
                    + (len(self.spi) if self.spi and rec else 0).to_bytes(4, "big") + self.jedec)
            if self.version >= CONFIG_VERSION:
                body += bytes([rec[0] if on else 0, len(rec)]) + rec
            self.frame(OK, body)
        elif op == OP_CONFIG and self.version >= CONFIG_VERSION:
            self.configs += 1
            ok = len(p) == REC_LEN and p[0] != 0 and p[1] == REC_LAYOUT and int.from_bytes(p[8:12], "big") == APP_BASE
            self.record = bytes(p) if ok else b""
            self.frame(OK if ok else BADARG)
        elif op == OP_SUMS:
            a, k = int.from_bytes(p[:4], "big"), int.from_bytes(p[4:6], "big")
            mem, o = self.mem(p, 6, a)
            body = b""
            for i in range(k):
                blk = bytes(mem[o + i * BLOCK:o + (i + 1) * BLOCK])
                body += (zlib.crc32(blk) & 0xFFFFFFFF).to_bytes(4, "big") + bytes([blk == b"\xff" * BLOCK])
            self.frame(OK, body)
        elif op == OP_READ:
            a, k = int.from_bytes(p[:4], "big"), p[4]
            self.reads.append((a, k))
            mem, o0 = self.mem(p, 6, a)
            for i in range(k):
                o = o0 + i * BLOCK
                blk = bytes(mem[o:o + BLOCK])
                blank = blk == b"\xff" * BLOCK
                data = b"" if blank else blk
                if data and self.read_flips:
                    self.read_flips -= 1
                    data = data[:100] + bytes([data[100] ^ 0x10]) + data[101:]
                self.frame(OK, (zlib.crc32(blk) & 0xFFFFFFFF).to_bytes(4, "big") + bytes([2 if blank else 0])
                           + len(data).to_bytes(2, "big") + data)
        elif op == OP_PEEK:
            a, n = int.from_bytes(p[:4], "big"), int.from_bytes(p[4:6], "big")
            if a == UID_ADDR:
                return self.frame(OK, self.uid[:n])
            self.frame(OK, bytes(self.flash[a - FLASH_BASE:a - FLASH_BASE + n]))
        elif op == OP_ERASE:
            s = p[0]
            if int.from_bytes(p[1:5], "big") != MAGIC or s < 3 or (s != 3 and self.w(APP_BASE) != 0xFFFFFFFF):
                return self.frame(REFUSED)
            _, a, size = f405_sectors()[s]
            self.flash[a - FLASH_BASE:a - FLASH_BASE + size] = b"\xff" * size
            self.erased.append(s)
            self.frame(OK)
        elif op == OP_PROGRAM:
            a, data = int.from_bytes(p[:4], "big"), p[4:]
            if a < APP_BASE or (a + len(data) > 0x08010000 and self.w(APP_BASE) != 0xFFFFFFFF):
                return self.frame(REFUSED)
            o = a - FLASH_BASE
            if self.flash[o:o + len(data)] != b"\xff" * len(data):
                return self.frame(REFUSED)
            self.flash[o:o + len(data)] = data
            self.programs += 1
            self.frame(OK)
        elif op == OP_XERASE:
            a = int.from_bytes(p[:4], "big")
            if int.from_bytes(p[4:8], "big") != MAGIC:
                return self.frame(REFUSED)
            self.spi[a:a + BLOCK] = b"\xff" * BLOCK
            self.spi_erases = getattr(self, "spi_erases", 0) + 1
            self.frame(OK)
        elif op == OP_XPROGRAM:
            a, data = int.from_bytes(p[:4], "big"), p[4:]
            if self.spi[a:a + len(data)] != b"\xff" * len(data):
                return self.frame(REFUSED)
            self.spi[a:a + len(data)] = data
            self.frame(OK)
        elif op in (OP_SREAD, OP_SWRITE) and self.version >= SREG_VERSION:
            write = op == OP_SWRITE
            reg = p[0] if p else 99
            if (len(p) != (5 + SREG_LEN if write else 1) or not (1 if write else 0) <= reg <= SREG_COUNT
                    or not (self.spi and self.record) or self.jedec[0] != SREG_MFR):
                return self.frame(BADARG)
            if write and int.from_bytes(p[1:5], "big") != MAGIC:
                return self.frame(REFUSED)
            if write:
                if self.sr2 & (SR2_LB1 << (reg - 1)):
                    return self.frame(REFUSED)
                self.sregs[reg - 1][:] = p[5:]
                self.sreg_writes.append(reg)
                return self.frame(OK)
            if reg == 0:
                return self.frame(OK, bytes([self.sr2]))
            data = bytes(self.sregs[reg - 1])
            crc = zlib.crc32(data) & 0xFFFFFFFF
            if self.crc_flips:              # a reply damaged on the way (the frame sum still right)
                self.crc_flips -= 1
                crc ^= 1
            self.frame(OK, bytes([self.sr2]) + crc.to_bytes(4, "big") + data)
        elif op == OP_RESET:
            self.resets += 1
            self.frame(OK)
        else:
            self.probes += op == 0x0E
            self.frame(BADOP)


def self_test():
    fails = []

    def check(c, what):
        if not c:
            fails.append(what)
            print("FAIL: " + what)

    quiet = lambda *a: None
    # The image header: RadioFoundry with CONFIG_WATCHDOG enters only a stub whose header says it feeds the IWDG
    # (docs/spec/watchdog.md 3.1). The numbers here match f4stub_header.h, and the embedded image has the header
    import re
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    try:
        hdr_src = open(os.path.join(root, "stub", "stm32f4", "f4stub_header.h")).read()
    except OSError:
        hdr_src = None  # run outside the repository: only the image checks below
    if hdr_src is not None:
        defs = dict((m.group(1), int(m.group(2), 0)) for m in
                    re.finditer(r"#define\s+(F4STUB_\w+)\s+(0x[0-9A-Fa-f]+|\d+)u", hdr_src))
        for name, mine in (("F4STUB_HDR_OFFSET", HDR_OFFSET), ("F4STUB_HDR_MAGIC", HDR_MAGIC),
                           ("F4STUB_HDR_LAYOUT", HDR_LAYOUT), ("F4STUB_HDR_SIZE", HDR_SIZE),
                           ("F4STUB_VERSION_FEEDS_IWDG", HDR_VERSION_FEEDS_IWDG),
                           ("F4STUB_FLAG_FEEDS_IWDG", HDR_FLAG_FEEDS_IWDG)):
            check(defs.get(name) == mine, "f4stub.py's %s matches f4stub_header.h (%r, %r)" % (name, mine, defs.get(name)))
    h = stub_header(stub_image())
    check(h is not None, "the embedded stub has the image header")
    if h is not None:
        check(h["version"] >= HDR_VERSION_FEEDS_IWDG and h["flags"] & HDR_FLAG_FEEDS_IWDG and h["feeds_iwdg"],
              "the embedded stub's header: version %d >= %d and the feed flag" % (h["version"], HDR_VERSION_FEEDS_IWDG))
        if hdr_src is not None:
            check(h["version"] == defs.get("F4STUB_VERSION"), "the embedded stub is the current version (%d)" % h["version"])
    old = bytearray(stub_image())
    old[HDR_OFFSET:HDR_OFFSET + 4] = b"\0\0\0\0"
    check(stub_header(bytes(old)) is None, "an image without the magic has no header")
    old = bytearray(stub_image())
    old[HDR_OFFSET + 8:HDR_OFFSET + 12] = (HDR_VERSION_FEEDS_IWDG - 1).to_bytes(4, "little")
    check(not stub_header(bytes(old))["feeds_iwdg"], "a version before the feeds doesn't feed")
    boot = bytes((i * 7 + 1) & 0xFF for i in range(0xC000))

    def stock(seed):
        f = bytearray(b"\xff" * 0x100000)
        f[:0xC000] = boot
        f[0xC000:] = bytes((i * seed + 3) & 0xFF for i in range(0x100000 - 0xC000))
        f[0xC000:0xC004] = (0x2001FFFC).to_bytes(4, "little")
        return f

    def app(n, seed):
        d = bytearray((i * seed + (i >> 9)) & 0xFF for i in range(n))
        d[:4] = (0x2001FFFC).to_bytes(4, "little")
        return bytes(d)

    import shutil
    import tempfile
    tmpdir = tempfile.TemporaryDirectory(prefix="rfoundry-f4stub-")
    tmp = tmpdir.name

    # DM-1701: the application in sectors 3-9; codec sectors 10 and 11 and the bootloader never touched
    f = stock(5)
    fake = FakeF4(f)
    r = F4Radio(fake, log=quiet)
    r.hello()
    check(r.board is None and r.record == b"", "hello: a fresh stub is unconfigured")
    r.configure("dm1701")
    check(r.flash_kb == 1024 and r.adopted, "hello parsed")
    segs = [(APP_BASE, app(300000, 3))]
    nw, nk = r.write_image("dm1701", segs, backup_dir=tmp)
    fl = fake.flash
    check(nw == 7 and nk == 0, "dm1701: sectors 3-9 written (%d, %d)" % (nw, nk))
    check(fake.erased[0] == 3 and sorted(fake.erased) == [3, 4, 5, 6, 7, 8, 9],
          "dm1701: sector 3 erased first, only owned sectors %s" % fake.erased)
    check(bytes(fl[:0xC000]) == boot, "dm1701: bootloader untouched")
    check(bytes(fl[0xC0000:]) == bytes(f[0xC0000:]), "dm1701: codec sectors untouched")
    check(bytes(fl[0xC000:0xC000 + 300000]) == segs[0][1], "dm1701: application in place")
    check(bytes(fl[0xC000 + 300000:0xC0000]) == b"\xff" * (0xC0000 - 0xC000 - 300000), "dm1701: the old tail is cleared")
    check(not r.may_be_incomplete(), "dm1701: the commit word written and verified: complete again")
    check(r.planned is None, "dm1701: a committed install leaves no plan for the next one")
    fake.erased = []
    nw, nk = r.write_image("dm1701", segs, backup_dir=tmp)
    check(nw == 0 and nk == 7 and fake.erased == [], "dm1701: the same image again writes nothing")
    segs2 = [(APP_BASE, app(300000, 3)[:200000] + app(100000, 9))]
    fake.erased = []
    nw, _ = r.write_image("dm1701", segs2, backup_dir=tmp)
    check(sorted(fake.erased) == [3, 5, 6] and nw == 3, "dm1701: only changed sectors (plus 3) %s" % fake.erased)

    # A build merged with the codec (load_segments splits it): sectors 10 and 11 written whole, too
    merged = bytearray(b"\xff" * (0x100000 - 0xC000))
    merged[:300000] = app(300000, 3)
    merged[0xD19F0 - 0xC000:0xD19F0 - 0xC000 + 0x12082] = app(0x12082, 13)
    merged[0xE3A74 - 0xC000:0xE3A74 - 0xC000 + 0x1021C] = app(0x1021C, 17)
    merged[0xFFF80 - 0xC000:] = app(0x80, 19)
    mp = os.path.join(tmp, "rfoundry_dm1701_codec.bin")
    open(mp, "wb").write(merged)
    msegs = load_segments(mp, "dm1701")
    check([(a, len(d)) for a, d in msegs] == [(APP_BASE, 300000), (0x080C0000, 0x40000)], "merged image split in two")
    fake.erased = []
    nw, _ = r.write_image("dm1701", msegs, backup_dir=tmp)
    check(sorted(fake.erased) == [3, 5, 6, 10, 11], "merged image: the codec sectors written too %s" % fake.erased)
    check(bytes(fake.flash[0xC000:]) == bytes(merged), "merged image in place")
    pp = os.path.join(tmp, "plain.bin")
    open(pp, "wb").write(app(5000, 3))
    check(load_segments(pp, "md380") == [(APP_BASE, app(5000, 3))], "md380: a plain image is one segment")

    # An image into the codec sectors that is not a whole merged image, and a bad vector table, are refused before
    # anything is erased
    fake.erased = []
    for bad, what in (([(APP_BASE, app(0xB8000, 3))], "reaches the codec sectors"),
                      ([(APP_BASE, app(5000, 3)), (0x080C0000, app(0x1000, 3))], "part of the codec sectors"),
                      ([(APP_BASE, b"\x00" * 64)], "no stack pointer"),
                      ([(0x08004000, app(64, 3))], "bootloader")):
        try:
            r.write_image("dm1701", bad, backup_dir=tmp)
            check(False, "refused: " + what)
        except F4Error:
            check(fake.erased == [], "refused before erasing: " + what)
    short = os.path.join(tmp, "short_codec.bin")
    open(short, "wb").write(bytes(merged[:-0x1000]))
    try:
        load_segments(short, "dm1701")
        check(False, "an image ending inside the codec sectors refused")
    except F4Error:
        check(True, "an image ending inside the codec sectors refused")

    # Interrupted after a few programs: the first word is still erased, so the bootloader stays in DFU
    f = stock(7)
    fake = FakeF4(f, fail_after=10)
    r = F4Radio(fake, log=quiet)
    r.hello()
    r.configure("dm1701")
    try:
        r.write_image("dm1701", segs, backup_dir=tmp)
        check(False, "interrupted write raises")
    except UncommittedError as e:
        check(isinstance(e.__cause__, OSError) and "update mode" in str(e) and "same command carries on" in str(e)
              and "--board" not in str(e) and "Do not switch the radio off" in str(e) and "DFU" not in str(e) and "--stock" not in str(e),
              "interrupted: the error says to keep the radio on, DFU and how to finish (%s)" % e)
    check(fake.w(APP_BASE) == 0xFFFFFFFF, "interrupted: the application is not committed (DFU on the next start)")
    check(bytes(fake.flash[:0xC000]) == boot, "interrupted: bootloader untouched")
    fake.fail_after = None
    nw, _ = r.write_image("dm1701", segs, backup_dir=tmp)

    clean = fake.probes
    check(fake.probes >= 8, "the link check sent full frames to the radio before the first erase (%d)" % fake.probes)

    # The link check before the first erase: a damaged read (its CRC fails) or a damaged frame to the radio stops the
    # install with nothing erased or written, and the error names the cable
    for what, damage in (("a read that fails its CRC", "read_flips"), ("a frame to the radio damaged", "badsum")):
        fake = FakeF4(stock(7))
        r = F4Radio(fake, log=quiet)
        r.hello()
        r.configure("dm1701")
        fake.on_probe = (damage, 1)
        try:
            stubtool.keep_installing(r, lambda: r.write_image("dm1701", segs, backup_dir=tmp), log=quiet)
            check(False, "link check, %s: refused" % what)
        except stubtool.LinkError as e:
            check(fake.erased == [] and fake.programs == 0 and fake.w(APP_BASE) != 0xFFFFFFFF
                  and "USB extension cable" in str(e) and not r.flash_touched,
                  "link check, %s: nothing erased, the cable named (%s)" % (what, e))

    # A link that drops after the first erase and comes back while the stub runs: the same run carries on with the
    # sectors still differing, the commit word last, and finishes
    f = stock(7)
    fake = FakeF4(f, fail_after=10)
    fake.fail_once = True
    r = F4Radio(fake, log=quiet)
    r.hello()
    r.configure("dm1701")
    logs = []
    nw, _ = stubtool.keep_installing(r, lambda: r.write_image("dm1701", segs, backup_dir=tmp), log=logs.append)
    check(bytes(fake.flash[0xC000:0xC000 + 300000]) == segs[0][1] and fake.w(APP_BASE) != 0xFFFFFFFF
          and bytes(fake.flash[:0xC000]) == boot and any("carries on" in m for m in logs),
          "a drop mid-install: carried on in the same run and committed (%s)" % logs)
    check(fake.probes == clean, "a drop mid-install: no second link check once flash was touched (%d)" % fake.probes)

    # A link that stays down: after the tries, the error says the radio has no firmware and to keep it on; the next
    # command (a new session) finishes it against the stub that still runs
    fake = FakeF4(stock(7), fail_after=10)
    r = F4Radio(fake, log=quiet)
    r.hello()
    r.configure("dm1701")
    r.reconnect = lambda: (_ for _ in ()).throw(OSError("no port"))
    try:
        stubtool.keep_installing(r, lambda: r.write_image("dm1701", segs, backup_dir=tmp), log=quiet)
        check(False, "a link that stays down: raises")
    except stubtool.UncommittedError as e:
        check("no complete firmware" in str(e) and "Do not switch" in str(e) and "USB extension" in str(e)
              and fake.w(APP_BASE) == 0xFFFFFFFF, "a link that stays down: no firmware, keep it on, said (%s)" % e)
    fake.fail_after = None
    r = F4Radio(fake, log=quiet)
    r.hello()
    r.configure("dm1701")
    stubtool.keep_installing(r, lambda: r.write_image("dm1701", segs, backup_dir=tmp), log=quiet)
    check(bytes(fake.flash[0xC000:0xC000 + 300000]) == segs[0][1] and fake.w(APP_BASE) != 0xFFFFFFFF,
          "a rerun against the stub that still runs finishes the install")
    # The link check reads the bootloader (never erased: full blocks on a rerun too) and counts what crossed the cable
    reads = [x for x in fake.reads if x[0] == FLASH_BASE]
    check(reads and all(k == 8 for _, k in reads), "the link check reads the bootloader's blocks (%s)" % fake.reads[:4])
    r = F4Radio(fake, log=quiet)
    r.hello()
    moved = sum(r.link_blocks(8))
    check(moved > 8 * BLOCK // 2, "the link check counts the bytes on the cable (%d for 8 blocks)" % moved)
    # LINK_CHECK_S ends the check after its first round, so a slow cable stays near the time it is given
    saved_s = stubtool.LINK_CHECK_S
    stubtool.LINK_CHECK_S = 0
    try:
        n0 = fake.probes
        r.check_link()
        check(fake.probes - n0 == 4, "LINK_CHECK_S ends the link check after one round (%d frames)" % (fake.probes - n0))
    finally:
        stubtool.LINK_CHECK_S = saved_s

    # A rerun on a radio whose install stopped (its commit word erased), with a link check that fails: the flash is
    # judged from the radio, so the error says the radio may have no firmware, never that nothing was erased; and no
    # restart is offered. The carry-on lines name no route of one platform
    fake = FakeF4(stock(7), fail_after=10)
    r = F4Radio(fake, log=quiet)
    r.hello()
    r.configure("dm1701")
    r.reconnect = lambda: (_ for _ in ()).throw(OSError("no port"))
    try:
        stubtool.keep_installing(r, lambda: r.write_image("dm1701", segs, backup_dir=tmp), log=quiet)
    except stubtool.UncommittedError:
        pass
    fake.fail_after = None
    r = F4Radio(fake, log=quiet)
    r.hello()
    r.configure("dm1701")
    fake.read_flips = 99
    logs = []
    try:
        stubtool.keep_installing(r, lambda: r.write_image("dm1701", segs, backup_dir=tmp), log=logs.append)
        check(False, "a rerun whose link check fails: raises")
    except stubtool.LinkError as e:
        check(False, "a rerun whose link check fails: said the firmware is intact (%s)" % e)
    except stubtool.UncommittedError as e:
        check(r.flash_touched and "nothing was erased" not in str(e) and "Do not switch" in str(e)
              and not any("DFU" in m or "--stock" in m for m in logs),
              "a rerun whose link check fails: no firmware, keep it on, no other platform's route (%s, %s)" % (e, logs))
    except stubtool.DumpError as e:
        check(False, "a rerun whose link check fails: a plain error, as if the firmware were complete (%s)" % e)
    fake.read_flips = 0
    try:
        r.restart_firmware()
        check(False, "--boot reset on an uncommitted radio: refused")
    except stubtool.Refusal as e:
        check(fake.resets == 0 and "nothing was sent" in str(e), "--boot reset on an uncommitted radio: refused (%s)" % e)
    r = F4Radio(fake, log=quiet)            # the state is read before any step that can fail
    r.hello()
    r.configure("dm1701")
    r.check_board = lambda: (_ for _ in ()).throw(F4Error("the board check failed"))
    try:
        r.write_image("dm1701", segs, backup_dir=tmp)
        check(False, "a failed board check stops the install")
    except F4Error:
        check(r.may_be_incomplete(), "an uncommitted radio read before the board check: the no-firmware wording")
    # A stub found left running serves only the radio --board names; the debug link is not asked again
    fake.record = config_record("md380")
    r = F4Radio(fake, log=quiet)
    asked = []
    r.dl_request = lambda *a, **k: asked.append(a) or (_ for _ in ()).throw(stubtool.NoAnswer("silent"))
    try:
        r.rfoundry_enter(stub_image(), RUN_ADDR, board="dm1701", version=(False, None))
        check(False, "a stub left running for another radio: refused")
    except F4Error as e:
        check("serves the" in str(e) and fake.record == config_record("md380") and not asked,
              "a stub left running for another radio: refused, the debug link not asked again (%s)" % e)
    fake.record = config_record("dm1701")
    r = F4Radio(fake, log=quiet)
    r.rfoundry_enter(stub_image(), RUN_ADDR, board="dm1701", version=(False, None))
    check(not r.flash_touched and r.board == "dm1701", "a stub left running for this radio: taken over, the flash "
          "judged from the radio")
    # A healthy radio (committed) whose stub was left running: a failed link check names the cable, nothing more
    fake = FakeF4(stock(7))
    fake.record = config_record("dm1701")
    r = F4Radio(fake, log=quiet)
    r.rfoundry_enter(stub_image(), RUN_ADDR, board="dm1701", version=(False, None))
    fake.on_probe = ("read_flips", 1)
    try:
        stubtool.keep_installing(r, lambda: r.write_image("dm1701", segs, backup_dir=tmp), log=quiet)
        check(False, "a healthy radio's stub left running, a damaged link: refused")
    except stubtool.LinkError as e:
        check(fake.erased == [], "a healthy radio's stub left running, a damaged link: the cable named (%s)" % e)
    except stubtool.DumpError as e:
        check(False, "a healthy radio's stub left running: said the firmware may be gone (%s)" % e)
    # Nothing answers on the port: one short HELLO there and NoAnswer at once, never a wait for another port and
    # never the power-cycle advice of a stub that enumerated again
    r = F4Radio(FakeF4(stock(7)), log=quiet, reopen=lambda: check(False, "no answer: another port opened"))
    r.hello = lambda *a, **k: (_ for _ in ()).throw(stubtool.DumpError("silent"))
    t0 = time.monotonic()
    try:
        r.rfoundry_enter(stub_image(), RUN_ADDR, board="dm1701", version=(False, None))
        check(False, "nothing answers: raises")
    except stubtool.NoAnswer as e:
        check(time.monotonic() - t0 < 1.0 and "power-cycle" not in str(e), "nothing answers: NoAnswer at once (%s)" % e)
    # The same command again after a stop, with no --board and RadioFoundry silent: the loader's HELLO picks the STM32
    # host side (stubtool which_stub), and the loader's own reply names the radio
    import types

    def stub_args(**k):
        return types.SimpleNamespace(**dict({"board": None, "rfoundry_enter": True, "attach": False,
                                             "dl_version": (False, None)}, **k))
    fake = FakeF4(stock(7))
    fake.record = config_record("dm1701")
    a = stub_args()
    check(stubtool.which_stub(a, stubtool.Radio(fake, log=quiet), BOARDS) == "stm32f4" and a.board is None,
          "a rerun with no --board, RadioFoundry silent: the STM32 loader left running picks its host side")
    check(stubtool.which_stub(stub_args(rfoundry_enter=False, attach=True, dl_version=None),
                              stubtool.Radio(fake, log=quiet), BOARDS) == "stm32f4", "--attach with no --board: the same")
    r = F4Radio(fake, log=quiet)
    r.rfoundry_enter(stub_image(), RUN_ADDR, board=None, version=(False, None))
    check(r.board == "dm1701" and not r.flash_touched, "a rerun with no --board: taken over, the radio from the loader's reply")
    # RadioFoundry answering decides by its VERSION: no HELLO goes out (the port is RadioFoundry's, not a stub's)
    sent = []
    probe = types.SimpleNamespace(drain=lambda *x: None, request=lambda *x, **k: sent.append(x) or b"F4STUB")
    a = stub_args(dl_version=(True, "DM-1701"))
    check(stubtool.which_stub(a, probe, BOARDS) == "stm32f4" and a.board == "dm1701" and not sent,
          "RadioFoundry answering: the board from VERSION, no HELLO probe")
    a = stub_args(board="md380", dl_version=(False, None))
    check(stubtool.which_stub(a, probe, BOARDS) == "stm32f4" and not sent, "--board given: no HELLO probe")
    silent = types.SimpleNamespace(drain=lambda *x: None,
                                   request=lambda *x, **k: (_ for _ in ()).throw(stubtool.NoReply("silent")))
    check(stubtool.which_stub(stub_args(), silent, BOARDS) == "hrc7000",
          "nothing answers a HELLO: the HR_C7000 side, whose rate search and NoAnswer follow")
    # An unconfigured loader names no radio: the image does, and a loader serving another radio is refused
    img = b"\0RadioFoundry\0DM-1701\0" + bytes(64)
    check(stubtool.image_board(img, BOARDS) == "dm1701", "the image names its radio")
    check(stubtool.image_board(b"DM-1701\0", BOARDS) is None and
          stubtool.image_board(img + b"MD-380\0", BOARDS) is None, "an image that names no radio, or two: none")
    fake.record = config_record("md380")
    try:
        F4Radio(fake, log=quiet).rfoundry_enter(stub_image(), RUN_ADDR, board=stubtool.image_board(img, BOARDS),
                                                version=(False, None))
        check(False, "a loader left running for another radio than the image's: refused")
    except F4Refusal as e:
        check("the image" in str(e) and "Nothing was sent" in str(e), "a loader for another radio than the image's: "
              "refused (%s)" % e)
    check("--board" not in finish_note() and "same command" in finish_note(), "the stop note asks for the same command")
    # A refusal (here the codec guard's kind: the stub configured for another radio) passes through keep_installing
    # as itself, tried once, on a radio that may have no firmware too
    fake = FakeF4(stock(7))
    fake.flash[0xC000:0xC004] = b"\xff" * 4
    r = F4Radio(fake, log=quiet)
    r.hello()
    r.configure("dm1701")
    runs = []
    try:
        stubtool.keep_installing(r, lambda: runs.append(1) or r.write_image("md380", segs, backup_dir=tmp), log=quiet)
        check(False, "a refusal on an uncommitted radio: raises")
    except F4Refusal as e:
        check(len(runs) == 1 and "not configured for" in str(e), "a refusal passes through as itself, once (%s)" % e)

    # The commit word sent, its reply lost and the link gone: the word is in, and the error says it may be
    probe = FakeF4(stock(7))
    r = F4Radio(probe, log=quiet)
    r.hello()
    r.configure("dm1701")
    r.write_image("dm1701", segs, backup_dir=tmp)
    fake = FakeF4(stock(7))
    r = F4Radio(fake, log=quiet)
    r.hello()
    r.configure("dm1701")
    fake.lose = {OP_PROGRAM: [probe.programs]}
    fake.fail_after = probe.programs
    try:
        r.write_image("dm1701", segs, backup_dir=tmp)
        check(False, "link lost at the commit: raises")
    except UncommittedError as e:
        check("may already be written" in str(e) and fake.w(APP_BASE) != 0xFFFFFFFF,
              "link lost at the commit: the word is in and the error says it may be (%s)" % e)
    check(isinstance(failure_cause(OSError("x"), fake), OSError), "a plain failure is its own cause")
    stall = type("SerialTimeoutException", (OSError,), {})("Write timeout")
    check("stopped taking data" in str(failure_cause(stall, fake)), "a stalled write keeps the cable advice")
    check(bytes(fake.flash[0xC000:0xC000 + 300000]) == segs[0][1], "a second run completes the install")

    # A reply lost on the way (the stub did the request): the sector is erased and written once more, and the install
    # completes. Seen on a radio: the first PROGRAM after an erase went unanswered, twice in a row, then a third run
    # went through. The lost reply to the commit word: written, the CRC says so. Two in one sector: the error stands
    for op, nth, what in ((OP_PROGRAM, [1], "a program"), (OP_ERASE, [2], "an erase"), (OP_PROGRAM, [5], "a later program")):
        fake = FakeF4(stock(7))
        r = F4Radio(fake, log=quiet)
        r.hello()
        r.configure("dm1701")
        fake.lose = {op: nth}
        fake.seen = {}
        try:
            r.write_image("dm1701", segs, backup_dir=tmp)
            check(bytes(fake.flash[0xC000:0xC000 + 300000]) == segs[0][1] and fake.w(APP_BASE) != 0xFFFFFFFF,
                  "the reply to %s lost: the install completes" % what)
        except F4Error as e:
            check(False, "the reply to %s lost: the install completes (%s)" % (what, e))
    fake = FakeF4(stock(7))
    r = F4Radio(fake, log=quiet)
    r.hello()
    r.configure("dm1701")
    fake.seen = {}
    r.write_image("dm1701", segs, backup_dir=tmp)       # the count of programs, the commit word's the last
    commit_at = fake.seen[OP_PROGRAM]
    fake = FakeF4(stock(7))
    r = F4Radio(fake, log=quiet)
    r.hello()
    r.configure("dm1701")
    fake.seen = {}
    fake.lose = {OP_PROGRAM: [commit_at]}
    try:
        r.write_image("dm1701", segs, backup_dir=tmp)
        check(bytes(fake.flash[0xC000:0xC000 + 300000]) == segs[0][1], "the commit word's reply lost: committed")
    except F4Error as e:
        check(False, "the commit word's reply lost: committed (%s)" % e)
    fake = FakeF4(stock(7))
    r = F4Radio(fake, log=quiet)
    r.hello()
    r.configure("dm1701")
    fake.seen = {}
    fake.lose = {OP_PROGRAM: [1, 2]}
    try:
        r.write_image("dm1701", segs, backup_dir=tmp)
        check(False, "two lost replies in one sector: the error stands")
    except UncommittedError as e:
        check("no complete firmware" in str(e) and fake.w(APP_BASE) == 0xFFFFFFFF, "two lost replies in one sector: uncommitted, said")

    # MD-380: sectors 3-10 for the application, the codec sector 11 untouched
    f = stock(13)
    fake = FakeF4(f)
    r = F4Radio(fake, log=quiet)
    r.hello()
    r.configure("md380")
    segs = [(APP_BASE, app(0x080E0000 - APP_BASE, 17))]
    nw, nk = r.write_image("md380", segs, backup_dir=tmp)
    fl = fake.flash
    check(sorted(fake.erased) == [3, 4, 5, 6, 7, 8, 9, 10], "md380: sectors 3-10 %s" % fake.erased)
    check(bytes(fl[0xE0000:]) == bytes(f[0xE0000:]), "md380: codec sector untouched")
    check(bytes(fl[0xC000:0xE0000]) == segs[0][1], "md380: application in place")
    try:
        r.write_image("md380", [(APP_BASE, app(0x080E0000 - APP_BASE + 4, 3))], backup_dir=tmp)
        check(False, "md380: an image into the codec sectors is refused")
    except F4Error:
        pass

    # A codec where an earlier layout put it (its descriptor names windows in sector 8, now the application's): a plain
    # build is refused before anything is erased; a build merged with the codec (the move) is written
    f = stock(14)
    words = [DESC_MAGIC, 1, 0x2032, 0x080E0000, 0x10000, 0, 1, 0x0808FC64, 0xB000, 0] + [0] * 9
    body = struct.pack("<%dI" % len(words), *words)
    body += b"\0" * (DESC_LEN - 4 - len(body))
    f[0xFFF80:0x100000] = body + struct.pack("<I", zlib.crc32(body))
    fake = FakeF4(f)
    r = F4Radio(fake, log=quiet)
    r.hello()
    r.configure("md380")
    try:
        r.write_image("md380", [(APP_BASE, app(0x080E0000 - APP_BASE, 5))], backup_dir=tmp)
        check(False, "md380: a plain build over a codec in sector 8 is refused")
    except F4Error as e:
        check(fake.erased == [] and "sector(s) 8 hold the radio's codec" in str(e),
              "md380: a plain build over a codec in sector 8 refused before any erase (%s)" % e)
    lines = []
    leave_stub(r, argparse.Namespace(port="/dev/ttyACM0"), "md380", log=lines.append)
    check(fake.resets == 1 and fake.erased == []
          and any("stubtool.py /dev/ttyACM0 --attach --board md380 --boot reset" in x for x in lines),
          "md380: after the refusal the radio is reset out of the stub and the command to leave it is shown (%s)" % lines)
    moved = app(0x08100000 - APP_BASE, 6)
    nw, _ = r.write_image("md380", [(APP_BASE, moved[:0xE0000 - 0xC000]), (0x080E0000, moved[0xE0000 - 0xC000:])],
                          backup_dir=tmp)
    check(sorted(fake.erased) == list(range(3, 12)) and bytes(fake.flash[0xC000:]) == moved,
          "md380: a merged build moves the codec (sectors 3-11)")
    nw, _ = r.write_image("md380", [(APP_BASE, app(0x080E0000 - APP_BASE, 7))], backup_dir=tmp)
    check(nw == 8, "md380: no descriptor naming sectors 3-10 any more: a plain build installs (%d)" % nw)
    # run(): a failed link check with nothing erased restarts the radio into its firmware as it was; a verified
    # install whose restart read fails is done (exit 0), the radio restarted by hand
    img = os.path.join(tmp, "run_app.bin")
    open(img, "wb").write(app(200000, 9))

    def run_args(**kw):
        d = dict(port="/dev/x", board="dm1701", rfoundry_enter=False, write_app=img, retries=3, backup_dir=tmp, kept=None,
                 peek=None, verify_progmem=None, progmem=None, q128=None, verify_q128=None, write_q128=None, secreg=None,
                 write_secreg=None, boot="reset", rfoundry_stub=None)
        d.update(kw)
        return argparse.Namespace(**d)
    fake = FakeF4(stock(21))
    fake.on_probe = ("read_flips", 1)
    lines = []
    try:
        run(run_args(), fake, None, log=lines.append)
        check(False, "run: a damaged link stops the install")
    except stubtool.LinkError:
        check(fake.resets == 1 and fake.erased == [] and any("starts its firmware as before" in x for x in lines),
              "run: a failed link check, nothing erased: the radio restarted into its firmware (%s)" % lines)
    fake, lines = FakeF4(stock(22)), []
    real_restart = F4Radio.restart_firmware
    F4Radio.restart_firmware = lambda self: (_ for _ in ()).throw(stubtool.NoReply("no clean reply"))
    try:
        rc = run(run_args(), fake, None, log=lines.append)
        check(rc == 0 and any("complete and verified" in x and "off and on" in x for x in lines),
              "run: a verified install whose restart read fails is done, the restart by hand (%s)" % lines[-2:])
    finally:
        F4Radio.restart_firmware = real_restart
    # A refusal (the codec guard) on a radio whose install stopped part way: never restarted, and the error says the
    # radio has no complete firmware, to keep it on and how to finish, as the web page does
    fake, lines = FakeF4(stock(25)), []
    fake.flash[0xC000:0xC004] = b"\xff" * 4
    real_write = F4Radio.write_image

    def guarded(self, *x, **k):
        self.read_state()
        raise CodecGuardError("sector(s) 10 hold the radio's codec, which this build would erase: nothing was written")
    F4Radio.write_image = guarded
    try:
        run(run_args(), fake, None, log=lines.append)
        check(False, "run: the codec guard refuses")
    except F4Refusal as e:
        check(fake.resets == 0 and "hold the radio's codec" in str(e) and "no complete firmware" in str(e)
              and "Do not switch the radio off" in str(e) and "same command carries on" in str(e) and "--board" not in str(e),
              "run: a refusal on a radio that may be incomplete adds the no-firmware note, no restart (%s)" % e)
    finally:
        F4Radio.write_image = real_write
    # A --kept file that is not there: a plain refusal before anything is sent, never "no complete firmware"
    fake = FakeF4(stock(23))
    fake.flash[0xC000:0xC004] = b"\xff" * 4
    r = F4Radio(fake, log=quiet)
    r.hello()
    r.configure("md380")
    try:
        stubtool.keep_installing(r, lambda: r.write_image("md380", segs, backup_dir=tmp,
                                                          kept_files=[os.path.join(tmp, "typo.bin")]), log=quiet)
        check(False, "a missing --kept file is refused")
    except stubtool.DumpError as e:
        check(isinstance(e, F4Refusal) and "no such file" in str(e) and fake.erased == [],
              "a missing --kept file: a plain refusal, nothing erased (%s: %s)" % (type(e).__name__, e))
    real_attach, attached = F4Radio.attach, []
    F4Radio.attach = lambda self: attached.append(1)
    try:
        run(run_args(kept=[os.path.join(tmp, "typo.bin")]), FakeF4(stock(24)), None, log=quiet)
        check(False, "run: a missing --kept file is refused")
    except F4Refusal as e:
        check("no such file" in str(e) and not attached, "run: a missing --kept file is refused before the stub is "
              "asked anything (%s)" % e)
    finally:
        F4Radio.attach = real_attach

    # A board with other wiring: the MD-380's application sectors, the SPI flash on SPI2 in mode 3 with chip select
    # PB12, and a second chip select on that bus (PD14) held high. A fixture, so the test doesn't need such a board
    check(all(b["id"] != test_board()["id"] for b in BOARDS.values()),
          "the test profile's id 0x%02X is no board's (tools/boards.py STUB_TEST_ID)" % test_board()["id"])
    BOARDS[TEST_BOARD] = test_board()
    rec = config_record(TEST_BOARD)
    check(rec.hex() == "fe010203007a12000800c0000044aa201d1e1f051c3eff00", "test board record %s" % rec.hex())
    check(config_record("dm1701")[2:4] == b"\x01\x00" and config_record("dm1701")[16:24] == bytes(
        [0x13, 0x14, 0x15, 5, 0x37, 0xFF, 0xFF, 0]), "dm1701 board record: SPI1 mode 0, PB3-PB5, PD7")
    real = [bid for bid in BOARDS if bid != TEST_BOARD]
    check(len({BOARDS[bid]["id"] for bid in real}) == len(real) and
          all(config_record(bid)[0] == BOARDS[bid]["id"] for bid in real),
          "every board's record starts with its own stub id %s" % sorted((bid, BOARDS[bid]["id"]) for bid in real))
    f = stock(11)
    fake = FakeF4(f)
    r = F4Radio(fake, log=quiet)
    r.hello()
    try:
        r.write_image(TEST_BOARD, [(APP_BASE, app(5000, 3))], backup_dir=tmp)
        check(False, "spi2test: no write before the board record")
    except F4Error:
        check(fake.erased == [] and fake.configs == 0, "spi2test: refused by the tool before anything is sent")
    r.configure(TEST_BOARD)
    check(r.board == TEST_BOARD and r.record == rec and fake.record == rec, "spi2test: configured, the echo checked")
    segs = [(APP_BASE, app(400000, 7))]
    nw, nk = r.write_image(TEST_BOARD, segs, backup_dir=tmp)
    check(sorted(fake.erased) == [3, 4, 5, 6, 7] and bytes(fake.flash[0x80000:]) == bytes(f[0x80000:]),
          "spi2test: sectors 3-7 written, the codec sectors 8-11 untouched %s" % fake.erased)
    check(bytes(fake.flash[0xC000:0xC000 + 400000]) == segs[0][1], "spi2test: application in place")
    try:
        r.write_image("dm1701", segs, backup_dir=tmp)
        check(False, "a stub configured for the SPI2 test board is not used for a DM-1701 image")
    except F4Error:
        pass
    r.configure(TEST_BOARD)
    check(fake.configs == 1, "the same record twice is sent once")
    r2 = F4Radio(fake, log=quiet)          # --attach without --board: the stub's own record says which radio
    r2.hello()
    check(r2.board == TEST_BOARD, "attach: the configured board read back from HELLO")
    mp = os.path.join(tmp, "rfoundry_spi2test_codec.bin")
    merged = bytearray(b"\xff" * (0x100000 - 0xC000))
    merged[:400000] = app(400000, 7)
    merged[0xE0000 - 0xC000:0xE0000 - 0xC000 + 0x9000] = app(0x9000, 5)
    open(mp, "wb").write(merged)
    check([(a, len(d)) for a, d in load_segments(mp, TEST_BOARD)] == [(APP_BASE, 400000), (0x08080000, 0x80000)],
          "spi2test: a merged image splits at sector 8")

    # A stub that answers CONFIG but doesn't echo the record: nothing written
    fake = FakeF4(stock(11))
    fake.handle_orig = fake.handle
    fake.handle = lambda op, p: (fake.frame(OK) if op == OP_CONFIG else fake.handle_orig(op, p))
    r = F4Radio(fake, log=quiet)
    r.hello()
    try:
        r.configure(TEST_BOARD)
        check(False, "a missing echo is refused")
    except F4Error:
        check(r.board is None, "a missing echo leaves the tool unconfigured")

    # A protocol 2 stub (attached from an older run): the wiring built in, so not the SPI2 test board
    fake = FakeF4(stock(11), version=2)
    r = F4Radio(fake, log=quiet)
    r.hello()
    try:
        r.configure(TEST_BOARD)
        check(False, "a protocol 2 stub is refused for the SPI2 test board")
    except F4Error:
        pass
    r.configure("md380")
    nw, _ = r.write_image("md380", [(APP_BASE, app(5000, 3))], backup_dir=tmp)
    check(nw == 8 and fake.configs == 0, "a protocol 2 stub still installs on the MD-380 (%d)" % nw)
    # Protocol 3 (the image header and the IWDG feed, no CONFIG yet) is treated the same way
    r = F4Radio(FakeF4(stock(11), version=3), log=quiet)
    r.hello()
    try:
        r.configure(TEST_BOARD)
        check(False, "a protocol 3 stub is refused for the SPI2 test board")
    except F4Error:
        pass
    del BOARDS[TEST_BOARD]

    # A sector shared with other data (no radio has one since the codec moved; the rule stays): the bytes after the
    # owned range are read back and kept, and the sector saved first
    BOARDS["shared"] = dict(BOARDS["md380"], id=99, name="test", names=(), owned=[(0x0800C000, 0x08050C44)], codec=None)
    try:
        f = stock(13)
        fake = FakeF4(f)
        r = F4Radio(fake, log=quiet)
        r.hello()
        r.configure("shared")
        segs = [(APP_BASE, app(0x08050C44 - APP_BASE - 1000, 17))]
        r.write_image("shared", segs, backup_dir=tmp)
        fl = fake.flash
        check(sorted(fake.erased) == [3, 4, 5, 6], "shared: sectors 3-6 %s" % fake.erased)
        check(bytes(fl[0x50C44:]) == bytes(f[0x50C44:]), "shared: the bytes after the owned range kept")
        check(bytes(fl[0xC000:0xC000 + len(segs[0][1])]) == segs[0][1], "shared: application in place")
        uid = bytes(range(0x31, 0x3D)).hex()
        saved = os.path.join(tmp, "shared_%s_sector6_0x08040000.bin" % uid)
        check(os.path.exists(saved) and open(saved, "rb").read() == bytes(f[0x40000:0x60000]), "shared: sector 6 saved first")
        # A link check that fails leaves no install marker: nothing was erased, so no later run may take a copy by it
        fake = FakeF4(bytes(fl))
        r = F4Radio(fake, log=quiet)
        r.hello()
        r.configure("shared")
        fake.on_probe = ("badsum", 1)
        try:
            r.write_image("shared", [(APP_BASE, app(0x08050C44 - APP_BASE - 1000, 29))], backup_dir=tmp)
            check(False, "shared, a link check that fails: refused")
        except stubtool.LinkError:
            check(fake.erased == [] and not os.path.exists(r.marker_path("shared", tmp)),
                  "shared, a link check that fails: nothing erased, no install marker left")
        # A stop right after sector 6 was erased: the next run keeps the first plan's copy of the bytes that are not
        # the firmware's (sector 6 reads erased now), and the saved copy is never overwritten
        segs2 = [(APP_BASE, app(0x08050C44 - APP_BASE - 1000, 19))]
        fake = FakeF4(bytes(fl))
        r = F4Radio(fake, log=quiet)
        r.hello()
        r.configure("shared")
        real = fake.handle_op

        def cut_after_6(op, p):
            real(op, p)
            if op == OP_ERASE and p[0] == 6 and fake.fail_after is None and getattr(fake, "cut", 0) == 0:
                fake.cut, fake.fail_after, fake.fail_once = 1, fake.programs, True
        fake.handle_op = cut_after_6
        r.kept_from_backup = lambda *x, **k: (_ for _ in ()).throw(AssertionError("re-planned from the flash"))
        stubtool.keep_installing(r, lambda: r.write_image("shared", segs2, backup_dir=tmp), log=quiet)
        check(getattr(fake, "cut", 0) == 1 and bytes(fake.flash[0x50C44:0x60000]) == bytes(f[0x50C44:0x60000])
              and open(saved, "rb").read() == bytes(f[0x40000:0x60000]),
              "shared, a stop after sector 6's erase: the next run keeps the first copy, the saved file intact")
        # The same stop with the link staying down, then a new command: the copy saved before the first erase gives
        # back what the erased sector held
        fake = FakeF4(bytes(fl))
        r = F4Radio(fake, log=quiet)
        r.hello()
        r.configure("shared")
        fake.cut = 0

        def cut_for_good(op, p):
            real2(op, p)
            if op == OP_ERASE and p[0] == 6 and not fake.cut:
                fake.cut, fake.fail_after = 1, fake.programs
        real2 = fake.handle_op
        fake.handle_op = cut_for_good
        r.reconnect = lambda: (_ for _ in ()).throw(OSError("no port"))
        try:
            stubtool.keep_installing(r, lambda: r.write_image("shared", segs2, backup_dir=tmp), log=quiet)
            check(False, "shared, the link stays down: raises")
        except stubtool.UncommittedError:
            pass
        check(bytes(fake.flash[0x50C44:0x60000]) == b"\xff" * (0x60000 - 0x50C44), "shared: sector 6 left erased")
        fake.fail_after = None
        r = F4Radio(fake, log=quiet)
        r.hello()
        r.configure("shared")
        r.write_image("shared", segs2, backup_dir=tmp)
        check(bytes(fake.flash[0x50C44:0x60000]) == bytes(f[0x50C44:0x60000]) and fake.w(APP_BASE) != 0xFFFFFFFF
              and open(saved, "rb").read() == bytes(f[0x40000:0x60000]),
              "shared, a rerun after the stop: the bytes that are not the firmware's back from the saved copy")
        check(not os.path.exists(r.marker_path("shared", tmp)), "shared: the install marker removed after the commit")
        # A stop right after the commit word went in: the rerun finds every sector matching, and ends the install as
        # its own commit would (the commit checked, the marker removed, complete again, no plan kept), said so
        segs3 = [(APP_BASE, app(0x08050C44 - APP_BASE - 1000, 23))]
        fake = FakeF4(bytes(fake.flash))
        r = F4Radio(fake, log=quiet)
        r.hello()
        r.configure("shared")
        real3 = fake.handle_op

        def cut_after_commit(op, p):
            real3(op, p)
            if op == OP_PROGRAM and int.from_bytes(p[:4], "big") == APP_BASE and not getattr(fake, "cut", 0):
                fake.cut, fake.fail_after, fake.fail_once = 1, fake.programs, True
        fake.handle_op = cut_after_commit
        logs = []
        r.log = logs.append
        nw, nk = stubtool.keep_installing(r, lambda: r.write_image("shared", segs3, backup_dir=tmp), log=logs.append)
        check(fake.cut == 1 and nw == 0 and not r.may_be_incomplete() and r.planned is None
              and not os.path.exists(r.marker_path("shared", tmp)) and any("already holds" in m for m in logs),
              "shared, a stop after the commit word: the rerun ends the install (%d written, %s)" % (nw, logs[-3:]))
        # No marker (no install of this tool stopped after saving a copy): a copy of this radio's sector whose bytes
        # the flash shows erased is never taken by date, nor another radio's; the right one is asked for (--kept)
        gone = bytearray(fl)
        gone[0x40000:0x60000] = b"\xff" * 0x20000
        gone[0xC000:0xC004] = b"\xff" * 4
        side = tempfile.mkdtemp(prefix="f4kept")
        mine = os.path.join(side, "shared_%s_sector6_0x08040000.bin" % uid)
        open(mine, "wb").write(bytes(f[0x40000:0x60000]))
        theirs = os.path.join(side, "shared_%s_sector6_0x08040000.bin" % ("ab" * 12))
        open(theirs, "wb").write(bytes(f[0x40000:0x5F000]) + b"\x5a" * 0x1000)
        fake = FakeF4(bytes(gone))
        r = F4Radio(fake, log=quiet)
        r.hello()
        r.configure("shared")
        try:
            r.write_image("shared", segs2, backup_dir=side)
            check(False, "shared, no marker: a saved copy is not guessed")
        except F4Refusal as e:
            check("--kept" in str(e) and fake.erased == [] and fake.programs == 0,
                  "shared, no marker: refused before any erase, the copy asked for (%s)" % e)
        try:
            stubtool.keep_installing(r, lambda: r.write_image("shared", segs2, backup_dir=side, kept_files=[theirs]), log=quiet)
            check(False, "shared: another radio's copy given with --kept is refused")
        except F4Refusal as e:
            check(fake.erased == [], "shared: a --kept copy that does not match is refused (%s)" % e)
        r = F4Radio(fake, log=quiet)
        r.hello()
        r.configure("shared")
        r.write_image("shared", segs2, backup_dir=side, kept_files=[mine])
        check(bytes(fake.flash[0x50C44:0x60000]) == bytes(f[0x50C44:0x60000]) and fake.w(APP_BASE) != 0xFFFFFFFF,
              "shared: the --kept copy gives back the codec bytes")
        shutil.rmtree(side)
        r = F4Radio(FakeF4(bytes(fl)), log=quiet)
        r.hello()
    finally:
        del BOARDS["shared"]

    # Reads check every block's CRC
    data = r.read_flash(0x08040000, 0x20000)
    check(data == bytes(fl[0x40000:0x60000]), "read_flash")
    check(r.verify_file(bytes(fl[:0x20000])) == [], "verify_file")
    check(board_for("DM-1701") == "dm1701" and board_for("MD-380 VHF") == "md380" and board_for("DM-32UV") is None,
          "board names")
    check(inside_git_tree(os.path.abspath(__file__)), "dumps are refused inside this git tree")

    # The SPI flash: a backup read back, a changed copy written (only its changed sectors), and a stub without one
    spi = bytearray((i * 13 + (i >> 12)) & 0xFF for i in range(0x100000))
    fake = FakeF4(stock(5), spi=spi)
    r = F4Radio(fake, log=quiet)
    r.hello()
    r.configure("dm1701")
    check(r.spi_size == 0x100000 and r.spi_id == "ef4018", "hello: SPI flash size and ID")
    path = os.path.join(tmp, "spi.bin")
    r.dump(path, 0, mem=MEM_SPI)
    check(open(path, "rb").read() == bytes(spi), "SPI flash dump")
    new = bytearray(spi)
    new[0x3000:0x3010] = b"\x00" * 16
    new[0x80000:0x81000] = b"\xff" * BLOCK
    fake.spi_erases = 0
    nw, nk = r.spi_write(bytes(new), 0)
    check(bytes(fake.spi) == bytes(new) and (nw, nk) == (2, 254) and fake.spi_erases == 2,
          "SPI write: only the 2 changed sectors (%d, %d)" % (nw, nk))
    check(r.verify_file(bytes(new), 0, MEM_SPI) == [], "SPI verify")
    fake = FakeF4(stock(5))
    r = F4Radio(fake, log=quiet)
    r.hello()
    r.configure("dm1701")
    try:
        r.spi_write(b"\xff" * BLOCK)
        check(False, "no SPI flash: refused")
    except F4Error:
        pass

    # Protected regions (board.toml [[flash.protect]]): the DM-1701's security registers 1-3 are its factory data. A
    # write to a differing register is refused before anything is sent; an SPI flash restore keeps the radio's bytes
    # in a protected range, writing the rest; an install never erases a protected sector, and the primitives check too
    fake = FakeF4(stock(5), spi=spi)
    r = F4Radio(fake, log=quiet)
    r.hello()
    r.configure("dm1701")
    sr2, regs = r.sreg_read_all()
    for reg in (1, 3):
        new = bytearray(regs)
        new[(reg - 1) * 256] ^= 0xFF
        try:
            r.sreg_write(bytes(new), tmp)
            check(False, "a protected security register %d: refused" % reg)
        except F4Error as e:
            check("protected region" in str(e) and fake.sreg_writes == [], "a protected security register %d: refused, "
                  "nothing sent (%s)" % (reg, e))
    keep = BOARDS["dm1701"]["protect"]
    BOARDS["dm1701"]["protect"] = keep + [{"mem": "data", "start": 0x2000, "end": 0x4000, "what": "test (x.md 1)"},
                                          {"mem": "progmem", "start": 0x60000, "end": 0x80000, "what": "test (x.md 1)"}]
    try:
        before = bytes(fake.spi)
        new = bytearray(before)
        new[0x1000:0x5000] = b"\x5a" * 0x4000
        fake.spi_erases = 0
        nw, nk = r.spi_write(bytes(new), 0)
        check(bytes(fake.spi[0x2000:0x4000]) == before[0x2000:0x4000] and bytes(fake.spi[0x1000:0x2000]) == new[0x1000:0x2000]
              and bytes(fake.spi[0x4000:0x5000]) == new[0x4000:0x5000] and (nw, fake.spi_erases) == (2, 2),
              "SPI restore: the protected sectors carved out, the rest written (%d, %d)" % (nw, nk))
        for what, call in (("an SPI sector erase", lambda: r.spi_erase(0x3000)),
                           ("an internal sector erase", lambda: r.erase(7)),
                           ("an internal program", lambda: r.program(0x08060000, b"\0" * 4))):
            try:
                call()
                check(False, "%s in a protected region: refused" % what)
            except F4Error as e:
                check("protected region" in str(e), "%s in a protected region: refused" % what)
        erased = list(fake.erased)
        try:
            r.write_image("dm1701", [(APP_BASE, app(0x80000 - 0xC000, 23))], backup_dir=tmp)
            check(False, "an install over a protected sector: refused")
        except F4Error as e:
            check("protected region" in str(e) and fake.erased == erased, "an install over a protected sector: "
                  "refused before the first erase")
    finally:
        BOARDS["dm1701"]["protect"] = keep

    # The security registers: read with CRC, written only where they differ (the old content saved first), a locked
    # register refused by the tool before anything is sent and by the stub when asked anyway. On a board without
    # protected registers (the DM-1701's own are protected)
    BOARDS["dm1701"]["protect"] = []
    fake = FakeF4(stock(5), spi=spi)
    r = F4Radio(fake, log=quiet)
    r.hello()
    try:
        r.sreg_write(b"\xff" * 768, tmp)
        check(False, "security registers: no write before the board record")
    except F4Error:
        check(fake.sreg_writes == [], "security registers: no write before the board record")
    r.configure("dm1701")
    check(r.sr2() == 0x02 and r.sreg_locks(r.sr2()) == [False] * 3, "security registers: status register 2, no locks")
    sr2, regs = r.sreg_read_all()
    check(regs == b"".join(bytes(x) for x in fake.sregs) and len(regs) == 768, "security registers read")
    fake.crc_flips = 1
    check(r.sreg_read(2)[1] == bytes(fake.sregs[1]), "security register read again after a CRC mismatch")
    new = bytearray(regs)
    new[256 + 0x10] ^= 0xFF
    check(r.sreg_write(bytes(new), tmp) == [2] and fake.sreg_writes == [2] and bytes(fake.sregs[1]) == new[256:512],
          "security registers: only register 2 written %s" % fake.sreg_writes)
    saved = [f for f in os.listdir(tmp) if f.startswith("dm1701_secreg_")]
    check(len(saved) == 1 and open(os.path.join(tmp, saved[0]), "rb").read() == regs, "the old registers saved first")
    check(r.sreg_write(bytes(new), tmp) == [] and fake.sreg_writes == [2], "the same registers again: nothing written")
    fake.sr2 |= SR2_LB1 << 2                # LB3: register 3 locked for good
    check(r.sreg_locks(r.sr2()) == [False, False, True], "LB3 read as register 3 locked")
    new2 = bytearray(new)
    new2[0] ^= 0xFF
    new2[512] ^= 0xFF
    try:
        r.sreg_write(bytes(new2), tmp)
        check(False, "a locked register to write: refused")
    except F4Error:
        check(fake.sreg_writes == [2] and bytes(fake.sregs[0]) == new[:256], "a locked register: refused, nothing sent")
    try:
        r.request(OP_SWRITE, bytes([3]) + MAGIC.to_bytes(4, "big") + bytes(256), retries=0)
        check(False, "the stub refuses a locked register")
    except stubtool.DumpError as e:
        check("status 0x0F" in str(e) and bytes(fake.sregs[2]) == new[512:], "the stub refuses a locked register")
    check(r.sreg_write(bytes(new2[:512]) + bytes(new[512:]), tmp) == [1], "an unlocked register still written")
    for bad in (b"\xff" * 767, b"\xff" * 1024):
        try:
            r.sreg_write(bad, tmp)
            check(False, "security registers: %d bytes refused" % len(bad))
        except F4Error:
            pass
    fake.jedec = bytes([0xC2, 0x20, 0x18])  # another maker: its 0x35 / 0x48 mean other things
    r.hello()
    try:
        r.sr2()
        check(False, "a non-Winbond SPI flash: refused")
    except F4Error:
        check(True, "")
    r = F4Radio(FakeF4(stock(5), spi=spi, version=4), log=quiet)
    r.hello()
    r.configure("dm1701")
    try:
        r.sreg_read_all()
        check(False, "a protocol 4 stub has no security register ops")
    except F4Error:
        pass
    BOARDS["dm1701"]["protect"] = keep
    import contextlib
    import io
    sp = os.path.join(tmp, "secreg.bin")
    open(sp, "wb").write(bytes(new))
    for args, what in ((["X", "--write-secreg", sp], "no --confirm-secreg"),
                       (["X", "--write-secreg", pp, "--confirm-secreg"], "a file that is not 768 bytes"),
                       (["X", "--board", sorted(stubtool.C7_BOARDS)[0], "--secreg", sp], "an HR_C7000 board")):
        try:
            with contextlib.redirect_stderr(io.StringIO()):
                stubtool.main(args)
            check(False, "stubtool refuses --write-secreg with %s" % what)
        except SystemExit as e:
            check(e.code == 2, "stubtool refuses %s before opening the port" % what)

    check(len(stub_image()) > 4096 and stub_image()[:4] != b"\xff" * 4, "the embedded stub decodes and checks")

    # Entering the stub from a running RadioFoundry: the debug link reports the SRAM base and the 8 KB staging buffer
    # (docs/spec/debuglink.md 3.18). The HR_C7000 image check must not reject the STM32F4 stub, and the reverse.
    top = stub_stack_top(stub_image())
    check(top == RUN_ADDR + SRAM_SIZE, "the embedded stub's entry code loads the stack top 0x%X" % (top or 0))
    rfoundry = stubtool.FakeRFoundry((RUN_ADDR, 8192))
    r = F4Radio(rfoundry, log=quiet)
    r.attach = lambda: None
    try:
        r.rfoundry_enter(stub_image(), RUN_ADDR, board="dm1701")
    except stubtool.DumpError as e:
        check(False, "rfoundry_enter refused the embedded STM32F4 stub: %s" % e)
    check(rfoundry.entered and bytes(rfoundry.mem[:len(stub_image())]) == stub_image(), "rfoundry_enter sends the embedded STM32F4 stub")
    c7 = stubtool.rfoundry_stubs()[0x17000][1]
    noise = bytes((i * 37 + 11) & 0xFF for i in range(4096))
    fake_top = stub_image()[:8] + (RUN_ADDR + 0x100).to_bytes(4, "little") + stub_image()[12:]
    for what, img, span in (("an HR_C7000 stub", c7, (RUN_ADDR, 8192)), ("a file that is not a stub", noise, (RUN_ADDR, 8192)),
                            ("the stub on a span that is not the SRAM base", stub_image(), (0x2001C000, 8192)),
                            ("a stub whose stack is inside its own image", fake_top, (RUN_ADDR, 8192))):
        rfoundry = stubtool.FakeRFoundry(span)
        r = F4Radio(rfoundry, log=quiet)
        r.attach = lambda: None
        try:
            r.rfoundry_enter(img, RUN_ADDR, board="dm1701")
            check(False, "STM32F4 rfoundry_enter refuses %s" % what)
        except stubtool.DumpError:
            check(not rfoundry.entered and rfoundry.total is None, "STM32F4 rfoundry_enter refuses %s before BEGIN" % what)
    rfoundry = stubtool.FakeRFoundry((0x17000, 0x18000))
    r = stubtool.Radio(rfoundry, log=quiet)
    r.attach = lambda: None
    try:
        r.rfoundry_enter(stub_image())
        check(False, "the HR_C7000 path refuses the STM32F4 stub")
    except stubtool.DumpError:
        check(rfoundry.total is None, "the HR_C7000 path refuses the STM32F4 stub before BEGIN")

    # Finding the stub's port again: it came back as ttyACM1 while ttyACM0 is still held, or not at all
    ID = STUB_USB_ID
    old = PortInfo("/dev/ttyACM0", ID[0], ID[1], "00000000010C", "1-1.3")
    new1 = PortInfo("/dev/ttyACM1", ID[0], ID[1], "00000000010C", "1-1.3")
    other = PortInfo("/dev/ttyACM2", ID[0], ID[1], "00000000010C", "1-1.5")
    ftdi = PortInfo("/dev/ttyUSB0", 0x0403, 0x6001, "A50285BI", "1-1.4")
    check(pick_port([new1, ftdi], old) is new1, "port: the same USB ID, the only one")
    check(pick_port([new1, other], old) is new1, "port: the same USB location wins over a second radio")
    check(pick_port([other, ftdi], old) is None, "port: a look-alike on another USB port is a different radio")
    check(pick_port([other, ftdi], PortInfo("/dev/ttyACM0", ID[0], ID[1], None, None)) is other,
          "port: the lone look-alike when the location is unknown")
    check(pick_port([new1, other], None) is None, "port: two look-alikes and no identity: none")
    check(pick_port([other, PortInfo("/dev/ttyACM3", ID[0], ID[1], "00000000010C", "1-1.6")],
                    PortInfo("/dev/ttyACM0", ID[0], ID[1], "00000000010C", "1-1.3")) is None,
          "port: two other radios with the same serial number are not guessed")
    check(pick_port([old, ftdi], old) is None, "port: the original itself is not a look-alike")

    class Clock:
        t = 0.0

        def __call__(self):
            return Clock.t

    class FakeSerial:
        opened = []

        @staticmethod
        def serial_for_url(path, baud, timeout):
            FakeSerial.opened.append(path)

    clock = Clock()
    pf = PortFollower(FakeSerial, "/dev/ttyACM0", ports=lambda: [old, ftdi], clock=clock, log=quiet)
    check(pf.orig is old, "follower: knows the port it started on")
    pf.ports = lambda: [new1, ftdi]
    for _ in range(4):
        pf()
        Clock.t += 1.0
    check(FakeSerial.opened == ["/dev/ttyACM0"] * 4, "follower: the original name only for the first 10 s")
    Clock.t = 10.0
    FakeSerial.opened.clear()
    for _ in range(4):
        pf()
    check("/dev/ttyACM1" in FakeSerial.opened and "/dev/ttyACM0" in FakeSerial.opened,
          "follower: after 10 s it alternates between the original and the look-alike (%s)" % FakeSerial.opened)

    tmpdir.cleanup()
    print("f4stub self-test %s (%d failure%s)" % ("PASSED" if not fails else "FAILED", len(fails),
                                                  "" if len(fails) == 1 else "s"))
    return 0 if not fails else 1


if __name__ == "__main__":
    if sys.argv[1:] == ["--self-test"]:
        sys.exit(self_test())
    if len(sys.argv) == 3 and sys.argv[1] == "--embed":
        embed(sys.argv[2])
        sys.exit(0)
    if len(sys.argv) == 3 and sys.argv[1] == "--check-embedded":
        same = open(sys.argv[2], "rb").read() == stub_image()
        print("the embedded STM32F4 stub %s %s" % ("matches" if same else "differs from", sys.argv[2]))
        sys.exit(0 if same else 1)
    print(__doc__)
    sys.exit(2)
