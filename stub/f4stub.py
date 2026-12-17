#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""f4stub: the host side of the Cortex-M flash stubs that share the protocol engine (stub/common): the STM32F4 stub
(stub/stm32f4, docs/spec/stub-stm32f4.md), the GD32F30x stub (stub/gd32f30x, docs/spec/stub-gd32f30x.md) and the
AT32F43x stub (stub/at32f43x, docs/spec/stub-at32f43x.md).

A stub (built with `make -C stub/<target>`) is loaded by a running RadioFoundry built with CONFIG_STUB_ENTRY=y
through the debug link's STUB command, over the radio's USB serial port. It then answers on the same port (or, if it
had to enumerate again, on a port with the same serial number). stubtool.py hands the radios in BOARDS to it:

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
    f4stub.py --embed build/stub-gd32f30x/gd32stub.bin                    (each target's image has its own place)
    f4stub.py --embed build/stub-at32f43x/at32stub.bin
    f4stub.py --check-embedded build/stub-stm32f4/f4stub.bin              exit 1 when the build differs from it

The tool sends the stubs embedded below (checked by their SHA-256), so the host tools and the web flasher send the same
bytes; `--rfoundry-stub FILE` sends another build instead. After a change to a stub, rebuild and run --embed; CI fails
while an embedded copy and a fresh build differ.

Framing and the debug link loader are stubtool.Radio's; what differs is here: the ops (ERASE / PROGRAM / RESET are
new, SUMS and READ take a flash address), 4 KB blocks inside the target's erase sectors, the interlock on the sector
that holds the application base and the update order that goes with it, and the bytes a sector shares with other data,
which are read back and kept (no radio has such a sector since the codec moved).

The target (TARGETS) is a property of the image and of the chip, never of a radio: an image says which it is by its
header's magic, a running stub by HELLO's name, and a board by its platform's stub (platform.toml stubs). One image
per target serves every radio on it. The board facts (bootloader end; on the STM32F4 the SPI flash wiring and the
crystal) come from the board registry (board.toml [flash.stub], pins.h, board.mk; tools/boards.py) into BOARDS below
and go to the stub as a CONFIG record (config_record) right after HELLO; the stub writes nothing until it has one, and
the tool checks its echo in the next HELLO. The board comes from the running RadioFoundry's VERSION reply, or from
--board.
"""
import argparse
import base64
import hashlib
import os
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
F4STUB_SHA256 = "c46f8b6ccfa0a15ec6e6f35d21dffd52cd57570fe9aec7070dd0194d99df2cc9"
F4STUB_B64 = (
    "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"
)
# --- F4STUB end
# --- GDSTUB begin (f4stub.py --embed rewrites everything up to the end marker)
GDSTUB_SHA256 = "5115664b5b0dd0f589a71e43c8c051a2860bc136a90fb472a3f0bd3fcfad8bf1"
GDSTUB_B64 = (
    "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"
    "9D/g5Qj9H04mS7c="
)
# --- GDSTUB end
# --- ATSTUB begin (f4stub.py --embed rewrites everything up to the end marker)
ATSTUB_SHA256 = "d5cd22b71350c88bb9f018a7477a52a2fb54d4ea902f1178218ba5afa9a1d478"
ATSTUB_B64 = (
    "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"
    "mWX/Lzpf+8T66qo1CH1A/9GtRuh/AHqFPBA="
)
# --- ATSTUB end

MAGIC = 0x46345342                     # 'F4SB': the STM32F4 stub's ERASE and RESET (stub/stm32f4/f4stub.h)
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
APP_BASE = 0x0800C000                  # sector 3: the bootloader starts the application here; 0-2 are never written
SUM_MAX = 800                          # SUMS records per request (the stub allows 820)
READ_PACK = 16                         # blocks per READ request
ERASE_TIMEOUT = 6.0                    # 128 KB: 2 s worst case in the data sheet, the stub gives up at 4 s
RUN_ADDR = 0x20000000                  # the stub's link address, which RadioFoundry reports as STUB INFO's load_addr
DESC_LEN = 0x80                        # the codec descriptor at the end of the codec flash (platform/stm32f4/codec_desc.h)
DESC_MAGIC = 0x43534544                # "DESC"
SRAM_SIZE = 128 * 1024                 # stub/stm32f4/f4stub.ld: .bss and the stack use all of it after the jump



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


GD32_SECTOR, GD32_SECTORS = 0x1000, 768  # stub/gd32f30x/gd32stub.h: 4 KB logical sectors, up to 3 MB


def gd32_sectors(flash_kb=1024):
    """[(index, addr, size)] the GD32F30x stub's engine sees: 4 KB sectors over the flash it reports (a stub before
    the two-byte ERASE reports 1 MB at most; docs/spec/stub-gd32f30x.md 2)."""
    n = min(flash_kb * 1024 // GD32_SECTOR, GD32_SECTORS)
    return [(i, FLASH_BASE + i * GD32_SECTOR, GD32_SECTOR) for i in range(n)]


AT32_SECTOR, AT32_SECTORS = 0x1000, 1008  # stub/at32f43x/at32stub.h: 4 KB logical sectors, up to 4032 KB


def at32_sectors(flash_kb=1024):
    """[(index, addr, size)] the AT32F43x stub's engine sees: 4 KB sectors over the flash it reports (a stub before
    the two-byte ERASE reports 1 MB at most); the stub erases the 2 KB or 4 KB physical sectors each holds
    (docs/spec/stub-at32f43x.md 2)."""
    n = min(flash_kb * 1024 // AT32_SECTOR, AT32_SECTORS)
    return [(i, FLASH_BASE + i * AT32_SECTOR, AT32_SECTOR) for i in range(n)]


class Target:
    """A stub target: its image (embedded in this file as <var>_B64), the header that names it, its HELLO name and op
    magic, the protocol versions, the flash map its engine sees, the board record CONFIG takes, and where RadioFoundry
    runs the image (run, the link address; ram, what the stub may use from there, its stack top included)."""

    def __init__(self, key, label, hello, magic, hdr_magic, hdr_min_version, version, config_version, rec_len, run, ram,
                 sectors, var, watchdog):
        self.key, self.label, self.hello, self.magic = key, label, hello, magic
        self.hdr_magic, self.hdr_min_version, self.version, self.config_version = (hdr_magic, hdr_min_version, version,
                                                                                    config_version)
        self.rec_len, self.run, self.ram, self.sectors, self.var, self.watchdog = (rec_len, run, ram, sectors, var,
                                                                                    watchdog)

    @property
    def stub_dir(self):
        return "stub/" + self.key


# The targets, by their directory under stub/ (a platform.toml stubs entry names it). The STM32F4 header's version and
# feed flag: a watchdog build of RadioFoundry enters only an image of version 3 or later with the flag; the GD32F30x
# and AT32F43x headers exist from their first version (stub/*/..._header.h)
TARGETS = {
    "stm32f4": Target("stm32f4", "STM32F4", b"F4STUB", MAGIC, 0x48533446, 3, VERSION, CONFIG_VERSION, REC_LEN, RUN_ADDR,
                      SRAM_SIZE, f405_sectors, "F4STUB", "IWDG"),
    "gd32f30x": Target("gd32f30x", "GD32F30x", b"GDSTUB", 0x47445342, 0x48534447, 1, 1, 1, 8, 0x20000000, 32 * 1024,
                       gd32_sectors, "GDSTUB", "FWDGT"),
    "at32f43x": Target("at32f43x", "AT32F43x", b"ATSTUB", 0x41545342, 0x48535441, 1, 1, 1, 8, 0x20000000, 32 * 1024,
                       at32_sectors, "ATSTUB", "WDT"),
}


def board_target(b):
    """The target of a registry board: the one its platform builds (platform.toml stubs), None if none."""
    return next((k for k, t in TARGETS.items() if t.stub_dir in b.platform_stubs), None)


# Flash the firmware owns on each radio: the application region of its linker script (the board registry,
# tools/boards.py). Everything else in a sector that is rewritten is read back from the radio and written again
# unchanged (no radio shares a sector with the codec any more, since it moved; the rule stays for one that does).
# Sectors with no owned byte are never erased, except "codec": the flash from the application's end to the end of
# flash, the codec's own sectors (or slot), written only from an image merged with it (docs/spec/codec-placement.md),
# which carries all of them; None on a radio whose image runs to the end of flash (no codec in flash). The radios:
# every board whose platform's stub takes this tool's profiles.
#
# The rest of a profile is the stub's board record (record()), from the registry's [flash.stub] (tools/boards.py
# Board.stub): "id" (echoed by HELLO), the bootloader's end ("boot_end", where the image starts), the target, and on the
# STM32F4 the crystal ("hse") and the SPI flash ("spi"): SPI block, mode, the fastest clock, SCK / MISO / MOSI and their
# alternate function, the chip select, and other chip selects on that bus to hold high ("idle").
BOARDS = {b.id: {"name": b.name, "names": tuple(b.debuglink_names), "owned": [b.app_region],
                 "codec": (b.app_region[1], b.flash_end) if b.app_region[1] < b.flash_end else None, "id": b.stub["id"], "target": board_target(b),
                 "hse": b.stub.get("hse"), "boot_end": b.stub["boot_end"], "spi": b.stub.get("spi"),
                 "spi_nand": b.stub.get("spi_nand"),
                 "protect": b.protect}
          for b in rfoundryboards.BOARDS.values() if b.stub and b.stub["tool"] == "f4stub"}


def sector_of(sectors, addr):
    """The (index, addr, size) of the sector starting at addr, or None"""
    return next((s for s in sectors if s[1] == addr), None)


# Every profile's image starts on a sector of its target's map above the first (the engine refuses anything else)
for _bid, _b in BOARDS.items():
    if _b["target"] not in TARGETS:
        raise ImportError("f4stub: the %s's platform builds none of the stubs this tool drives (%s)"
                          % (_bid, ", ".join(t.stub_dir for t in TARGETS.values())))
    _s = sector_of(TARGETS[_b["target"]].sectors(1024), _b["boot_end"])
    if _s is None or _s[0] == 0:
        raise ImportError("f4stub: the %s's image starts at 0x%08X, not on a sector of the %s stub's map above the first"
                          % (_bid, _b["boot_end"], TARGETS[_b["target"]].label))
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
    """The board record the stub's CONFIG takes, from a profile's fields (BOARDS): the GD32F30x and AT32F43x stubs' 8
    bytes (stub/gd32f30x/gd32stub.h, stub/at32f43x/at32stub.h: board id, layout, 0, the bootloader's end) or the
    STM32F4 stub's 24 (stub/stm32f4/f4stub.h)"""
    if b.get("target", "stm32f4") != "stm32f4":
        nand = b.get("spi_nand")
        rec = bytes([b["id"], 2 if nand else 1, 0, 0]) + b["boot_end"].to_bytes(4, "big")
        if nand:
            # Layout 2: the SPI NAND the stub reads as the external memory (stub/gd32f30x/gd32stub.h)
            rec += bytes([pin_byte(nand["cs"]), pin_byte(nand["clk"]), pin_byte(nand["io0"]), pin_byte(nand["io1"]),
                          1 if nand["dual"] else 0, 0]) + nand["mb"].to_bytes(2, "big")
        assert len(rec) == TARGETS[b["target"]].rec_len + (8 if nand else 0)
        return rec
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
            "id": 0xFE, "target": "stm32f4", "hse": 8000000, "boot_end": APP_BASE,
            "spi": {"bus": 2, "mode": 3, "hz": 4500000, "sck": "PB13", "miso": "PB14", "mosi": "PB15", "af": 5,
                    "cs": "PB12", "idle": ["PD14"]}}


def config_record(board_id):
    """The board record of one of BOARDS"""
    return record(BOARDS[board_id])


def board_by_id(num, target=None):
    """The board whose stub id is num (among target's boards when given: ids are unique per tool, the check is cheap)"""
    return next((bid for bid, b in BOARDS.items() if b["id"] == num and target in (None, b["target"])), None)


class F4Error(stubtool.DumpError):
    pass


class CodecGuardError(F4Error):
    """guard_codec's refusal: raised before any erase, so the radio's flash is as it was."""


class UncommittedError(F4Error):
    """write_image stopped after it erased sector 3 (a lost link, a failed step, a verify): the application is not
    committed, so the radio starts in its bootloader (DFU) until an install finishes. The message says how to finish."""


def uncommitted_note(board_id, step, steps, cause):
    return ("the install stopped at step %d of %d (%s). The application is not committed: the radio starts in its "
            "bootloader (DFU, its screen dark) until an install finishes; the bootloader itself was not touched. "
            "Finish it: if the stub still runs, stubtool.py PORT --attach --board %s --write-app IMAGE --boot reset; "
            "else rfoundry flash IMAGE (no --route), which takes the bootloader route (with --stock FILE for the key and "
            "codec)"
            % (step, steps, cause, board_id))


def commit_note(board_id, cause):
    """The link went down once the commit word was sent: it may be in, so the radio may start either way"""
    return ("the install stopped while committing (%s): the commit word may already be written. If the radio starts "
            "RadioFoundry, the install finished. If it starts in its bootloader (DFU, its screen dark), finish it: if the "
            "stub still runs, stubtool.py PORT --attach --board %s --write-app IMAGE --boot reset; else rfoundry flash "
            "IMAGE (no --route), which takes the bootloader route (with --stock FILE for the key and codec)"
            % (cause, board_id))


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
    """[(addr, bytes)] for a build: the application .bin at the board's application base, and for an image merged with
    the codec (rfoundry_<board>_codec.bin, which runs to the end of flash) the codec sectors as a second segment."""
    data = open(path, "rb").read()
    base = BOARDS[board_id]["boot_end"]
    codec = BOARDS[board_id]["codec"]
    if codec is None or base + len(data) <= codec[0]:
        return [(base, data)]
    if base + len(data) != codec[1]:
        raise F4Error("%s runs to 0x%08X: a build merged with the codec runs to 0x%08X, a plain build ends before "
                      "0x%08X" % (path, base + len(data), codec[1], codec[0]))
    cut = codec[0] - base
    return [(base, data[:cut].rstrip(b"\xff")), (codec[0], data[cut:])]


class F4Radio(stubtool.Radio):
    """A radio running one of the stubs in TARGETS. port: a pyserial-like object; reopen: a callable that opens the port
    again (after the stub enumerated afresh) and returns it, or None. target: the TARGETS key the stub to load is (set by
    run() before the hand-over, so a wrong image is refused before it is sent), then the one HELLO names."""

    def __init__(self, port, log=print, retries=3, reopen=None, target=None):
        super().__init__(port, log=log, retries=retries)
        self.reopen = reopen
        self.install_started = False    # write_image erased the commit sector: the application is uncommitted until it ends
        self.target = target
        self.flash_kb = 0
        self.rdp = 0
        self.adopted = False
        self.version = 0           # from HELLO
        self.board = None          # the BOARDS key the stub is configured for (version 4), or None
        self.record = b""          # the board record HELLO echoes

    def check_stub(self, image, load, size):
        check_stub_fits(image, load, size, self.target)

    @property
    def t(self):
        """The Target of the stub this radio runs (the STM32F4 one until a HELLO or the caller says otherwise)"""
        return TARGETS[self.target or "stm32f4"]

    def sectors(self):
        return self.t.sectors(self.flash_kb)

    # ---- talking to the stub
    def hello(self):
        r = self.request(OP_HELLO, retries=0, timeout=0.5)
        t = next((t for t in TARGETS.values() if r[:6] == t.hello), None)
        if t is None or len(r) < 17:
            raise F4Error("unexpected hello %r: not a stub this tool drives (%s)" % (
                r[:16], ", ".join(t.label for t in TARGETS.values())))
        if self.target is not None and t.key != self.target:
            raise F4Error("the %s stub answers, but this radio needs the %s stub" % (t.label, self.t.label))
        self.target = t.key
        self.version = r[6]
        self.max_payload = (r[7] << 8) | r[8]
        self.flash_kb = (r[9] << 8) | r[10]
        self.rdp = r[11]
        self.adopted = bool(r[12] & 1)
        self.app_base = int.from_bytes(r[13:17], "big")
        self.spi_size = int.from_bytes(r[17:21], "big") if len(r) >= 24 else 0
        self.spi_id = r[21:24].hex() if len(r) >= 24 else ""
        if self.version >= t.config_version:
            if len(r) < HELLO_LEN or len(r) != HELLO_LEN + r[25]:
                raise F4Error("HELLO v%d is %d bytes: malformed" % (self.version, len(r)))
            self.record = bytes(r[HELLO_LEN:])
            self.board = board_by_id(r[24], t.key) if r[12] & HELLO_CONFIGURED else None
            # Layout 2: the external memory is an SPI NAND, served up to the record's size (the largest part fitted);
            # the chip's own size from its ID, by the driver's part table
            if self.spi_size and self.record[1:2] == b"\x02":
                self.spi_size = rfoundryboards.nand_size(self.spi_id, self.spi_size)
        elif self.app_base != APP_BASE:
            raise F4Error("the stub reports the application at 0x%08X, this tool knows 0x%08X" % (self.app_base, APP_BASE))
        return self.version, self.max_payload

    def configure(self, board_id):
        """Send the board's record (CONFIG) and check the echo in the next HELLO; the stub writes nothing before. Also
        what stubtool.Radio.rfoundry_enter calls once the stub answers (board_id None there unless run() passed one). A stub
        already configured with exactly this record is left as it is. board_id None: keep what a configured stub has
        (an --attach without --board), else stay unconfigured (reads of the internal flash only). A stub before version
        4 (2, or 3 with only the image header) has no CONFIG: its wiring is built in (V2_WIRING), so it is refused for a
        radio whose record differs. A board of another target than the running stub's is refused."""
        if board_id is not None and board_id not in BOARDS:
            raise F4Error("%s is not a radio these stubs know (%s)" % (board_id, ", ".join(BOARDS)))
        if board_id is not None and BOARDS[board_id]["target"] != self.t.key:
            raise F4Error("the %s takes the %s stub, but the %s stub runs: nothing written" % (
                BOARDS[board_id]["name"], TARGETS[BOARDS[board_id]["target"]].label, self.t.label))
        if self.version < self.t.config_version:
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
        if self.board != board_id or self.record != rec or self.app_base != BOARDS[board_id]["boot_end"]:
            self.board = None
            raise F4Error("the stub did not take the %s's board record (HELLO echoes %s): nothing written"
                          % (BOARDS[board_id]["name"], self.record.hex() or "none"))
        self.log("stub configured for the %s: %s" % (BOARDS[board_id]["name"], "SPI flash %d KB (JEDEC %s)" % (
            self.spi_size // 1024, self.spi_id) if self.spi_size else "no SPI flash answered"))

    def need_board(self, board_id=None):
        """Writes need the stub configured, for board_id when given"""
        if self.board is None or (board_id is not None and self.board != board_id):
            raise F4Error("the stub is not configured for %s: nothing written" % (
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
                                      "(RadioFoundry starts again, unless an install was cut short: then the radio "
                                      "needs its bootloader's update mode) and check the cable" % PORT_WAIT_S)
                    time.sleep(0.3)
        self.log("%s stub v%d: %d KB flash, security byte 0x%02X, %s, USB %s" % (
            self.t.label, self.version, self.flash_kb, self.rdp,
            "configured for the %s" % BOARDS[self.board]["name"] if self.board else
            ("SPI flash %d KB (JEDEC %s)" % (self.spi_size // 1024, self.spi_id) if self.spi_size else
             "not configured yet" if self.version >= self.t.config_version else "no SPI flash"),
            "adopted from RadioFoundry" if self.adopted else "enumerated again"))

    def peek(self, addr, n):
        return self.request(OP_PEEK, addr.to_bytes(4, "big") + n.to_bytes(2, "big"))

    def committed(self, board_id):
        """Whether the application's first word (the commit, programmed last) is there: an install cut short leaves
        it erased, and the bootloader doesn't start the application"""
        return int.from_bytes(self.peek(BOARDS[board_id]["boot_end"], 4), "little") != 0xFFFFFFFF

    @staticmethod
    def mem_byte(mem):
        return b"" if mem == MEM_INTERNAL else bytes([mem])

    def need_spi(self):
        if not self.spi_size:
            raise F4Error("the %s stub found no SPI flash (stub version %d%s)" % (
                self.t.label, self.version,
                ", not configured: pass --board" if self.version >= self.t.config_version and self.board is None else ""))

    def sums(self, addr, count, mem=MEM_INTERNAL):
        """[(crc32, blank)] per 4 KB block from addr (internal flash, or the SPI flash from 0)."""
        out = []
        while count > 0:
            k = min(count, SUM_MAX)
            # internal flash reads at memory speed; the SPI flash at about 0.5 MB/s; a bit-banged SPI NAND (layout 2)
            # at about 36 ms a block for READ, and SUMS loads each page twice
            per = 0.01 if mem == MEM_INTERNAL else 0.1 if self.record[1:2] == b"\x02" else 0.02
            r = self.request(OP_SUMS, addr.to_bytes(4, "big") + k.to_bytes(2, "big") + self.mem_byte(mem),
                             timeout=1.0 + k * per)
            if len(r) != 5 * k:
                raise F4Error("SUMS reply is %d bytes, wanted %d" % (len(r), 5 * k))
            out += [(int.from_bytes(r[i * 5:i * 5 + 4], "big"), r[i * 5 + 4] == 1) for i in range(k)]
            addr += k * BLOCK
            count -= k
        return out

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
            raise F4Error(str(e))

    def erase(self, sector):
        sec = {i: (a, n) for i, a, n in self.sectors()}
        if sector in sec:
            self.guard("progmem", sec[sector][0] - FLASH_BASE, sum(sec[sector]) - FLASH_BASE, "erase")
        # One byte up to sector 255, two (big endian) past it: a stub that reports a map that large takes them
        num = bytes([sector]) if sector < 256 else sector.to_bytes(2, "big")
        self.request(OP_ERASE, num + self.t.magic.to_bytes(4, "big"), retries=0, timeout=ERASE_TIMEOUT)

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
        """System reset: the bootloader runs, then the application (or stays in its update mode if the application's
        first word is blank)."""
        self.request(OP_RESET, self.t.magic.to_bytes(4, "big"), retries=0)

    # ---- whole-image work
    def check_board(self, board_id=None):
        """The flash the stub reports must hold the board's (the application and its codec), on the map of the board's
        target"""
        if not self.flash_kb:
            raise F4Error("the chip reports no flash")
        if board_id is None:
            return
        b = BOARDS[board_id]
        end = max(hi for _, hi in b["owned"] + ([b["codec"]] if b["codec"] else []))
        have = self.sectors()
        if not have or have[-1][1] + have[-1][2] < end:
            raise F4Error("the %s stub sees %d KB of flash; the %s's runs to 0x%08X" % (
                self.t.label, self.flash_kb, b["name"], end))

    def commit_sector(self, board_id):
        """The sector holding the board's application base: erased first, its first word programmed last (the commit)"""
        s = sector_of(self.sectors(), BOARDS[board_id]["boot_end"])
        if s is None:
            raise F4Error("the %s's application base 0x%08X is not a sector start of the %s stub's map" % (
                BOARDS[board_id]["name"], BOARDS[board_id]["boot_end"], self.t.label))
        return s[0]

    def plan(self, board_id, segments):
        """{sector index: new content} for every sector that holds firmware-owned flash, and which of those differ
        from the radio. Owned bytes come from the segments (0xFF where they have none); the rest is read back. A
        segment that covers the codec sectors whole (load_segments) makes them owned too."""
        base = BOARDS[board_id]["boot_end"]
        owned = list(BOARDS[board_id]["owned"])
        codec = BOARDS[board_id]["codec"]
        if codec and any(a == codec[0] and len(d) == codec[1] - codec[0] for a, d in segments):
            owned.append(codec)
        for addr, data in segments:
            if not any(lo <= addr and addr + len(data) <= hi for lo, hi in owned):
                raise F4Error("image data at 0x%08X..0x%08X is outside the flash the firmware owns on the %s (%s): a "
                              "wrong board?" % (addr, addr + len(data) - 1, BOARDS[board_id]["name"],
                              ", ".join("0x%08X..0x%08X" % (lo, hi - 1) for lo, hi in owned)))
        if not segments or segments[0][0] != base or len(segments[0][1]) < 8:
            raise F4Error("the image must start at 0x%08X with the vector table" % base)
        sp = int.from_bytes(segments[0][1][:4], "little")
        if sp & 0x2FFE0000 != 0x20000000:
            raise F4Error("the image's first word 0x%08X is not a RAM stack pointer: the bootloader would not start it" % sp)
        new, changed, kept = {}, [], {}
        for idx, saddr, size in self.sectors():
            parts = [(max(lo, saddr), min(hi, saddr + size)) for lo, hi in owned if lo < saddr + size and hi > saddr]
            if not parts:
                continue
            whole = parts == [(saddr, saddr + size)]
            buf = bytearray(b"\xff" * size) if whole else bytearray(self.read_flash(saddr, size))
            if not whole:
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

    def write_image(self, board_id, segments, backup_dir=None, progress=None):
        """Install a build. Order (the stub's interlock enforces it): erase the commit sector (the one holding the
        application base) first, so the bootloader stays in its update mode from here until the end; erase and program
        every other changed sector; program the commit sector except its first word; verify everything by CRC; program
        the first word (the commit); verify it. Returns (written, unchanged)."""
        self.check_board(board_id)
        self.need_board(board_id)
        base = BOARDS[board_id]["boot_end"]
        first = self.commit_sector(board_id)
        new, changed, kept = self.plan(board_id, segments)
        sec = {i: (a, s) for i, a, s in self.sectors()}
        for idx in changed:			# refused before the first erase, not halfway through
            self.guard("progmem", sec[idx][0] - FLASH_BASE, sum(sec[idx]) - FLASH_BASE, "erase")
        if not changed:
            return 0, len(new)
        for idx in changed:
            if idx in kept:			# bytes that are not ours: a copy first
                if backup_dir is None:
                    raise F4Error("sector %d holds bytes that are not the firmware's (the codec): give a backup "
                                  "directory outside any git tree" % idx)
                path = os.path.join(backup_dir, "%s_sector%d_0x%08X.bin" % (board_id, idx, sec[idx][0]))
                if inside_git_tree(path):
                    raise F4Error("%s is inside a git work tree: flash contents are never written there" % path)
                with open(path, "wb") as f:
                    f.write(kept[idx])
                self.log("sector %d's current content saved to %s (it holds codec bytes)" % (idx, path))
        order = [first] + [i for i in changed if i != first]
        steps = len(order)
        self.install_started = True
        n = 0
        committing = False
        try:
            self.erase(first)		# a failure in it leaves the commit sector partly erased: no longer committed either
            for n, idx in enumerate(order[1:], 1):
                if progress:
                    progress(n, steps)
                a, _ = sec[idx]
                self.sector_again("sector %d" % idx, lambda: (self.erase(idx), self.program(a, new[idx])))
            n = steps
            if progress:
                progress(steps, steps)
            self.sector_again("sector %d" % first, lambda: self.program(base + 4, new[first][4:]),
                              lambda: (self.erase(first), self.program(base + 4, new[first][4:])))
            expect = {i: new[i] for i in order}
            expect[first] = b"\xff\xff\xff\xff" + new[first][4:]
            bad = [i for i in order if self.differs(sec[i][0], expect[i])]
            if bad:
                raise F4Error("verify before the commit: sector(s) %s differ" % bad)
            committing = True
            try:
                self.program(base, new[first][:4])
            except stubtool.StatusError:
                raise
            except stubtool.DumpError as e:
                # Its reply lost: the word may be in. Written or still erased, the CRC below says which
                self.resync("the commit word", e)
                if not self.committed(board_id):
                    self.program(base, new[first][:4])
            if self.differs(base, new[first][:BLOCK]):
                raise F4Error("the commit word did not verify")
        except (stubtool.DumpError, OSError) as e:
            # From the first erase on, any failure leaves the radio in DFU. Said plainly: a bare "cable pulled" or
            # "no answer" read as harmless, and a script that went on (reset, cleanup) left the owner to find it
            cause = failure_cause(e, self.port)
            raise UncommittedError(commit_note(board_id, cause) if committing else
                                   uncommitted_note(board_id, n or 1, steps, cause)) from e
        except KeyboardInterrupt:
            # Stopped by hand: the same state, said before the stop goes on (main prints only "stopped")
            self.log(commit_note(board_id, "stopped by hand") if committing else
                     uncommitted_note(board_id, n or 1, steps, "stopped by hand"))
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
        self.request(OP_XERASE, addr.to_bytes(4, "big") + self.t.magic.to_bytes(4, "big"), retries=0, timeout=2.0)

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
                self.request(OP_SWRITE, bytes([reg]) + self.t.magic.to_bytes(4, "big") + self.sreg_slice(data, reg),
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


def board_from_version(radio):
    """The board id from a running RadioFoundry's debug link VERSION reply (board=...), or None."""
    r = radio.dl_request(0x02, b"")
    if not r or r[0] != 0:
        return None
    for line in r[1:].decode("ascii", "replace").splitlines():
        if line.startswith("board="):
            return board_for(line[6:].strip())
    return None


def stub_stack_top(image):
    """The initial stack pointer the image's entry code loads, or None if the image does not start with a stub's entry
    (f4stub_entry, gd32stub_entry, at32stub_entry): `ldr rN, [pc, #imm]` and `mov sp, rN`, the literal in the pool after the branch."""
    if len(image) < 8 or image[1] & 0xF8 != 0x48:
        return None
    rn = image[1] & 7
    if int.from_bytes(image[2:4], "little") != 0x4685 | (rn << 3):
        return None
    lit = 4 + image[0] * 4                     # Thumb LDR literal: Align(PC, 4) + imm8 * 4, PC = 4 here
    if lit + 4 > len(image):
        return None
    return int.from_bytes(image[lit:lit + 4], "little")


# The image header (stub/stm32f4/f4stub_header.h, stub/gd32f30x/gd32stub_header.h, stub/at32f43x/at32stub_header.h;
# docs/spec/stub-stm32f4.md 3.1, stub-gd32f30x.md 3, stub-at32f43x.md 3): 16 bytes at offset 0x10, little endian, the magic naming the target. RadioFoundry
# enters only a stub whose header has the magic, a version of at least the target's hdr_min_version and
# the feed flag. --self-test checks these numbers against the headers
HDR_OFFSET, HDR_MAGIC, HDR_LAYOUT, HDR_SIZE = 0x10, 0x48533446, 1, 16
HDR_VERSION_FEEDS_IWDG, HDR_FLAG_FEEDS_IWDG = 3, 0x1
HDR_FLAG_FEEDS = HDR_FLAG_FEEDS_IWDG           # bit 0 on every target: feeds the watchdog the target has


def stub_header(image):
    """The image header as a dict (target, layout, size, version, flags, feeds: it feeds its target's watchdog;
    feeds_iwdg: the same for an STM32F4 image), or None when the image has none (every STM32F4 stub before version 3)
    or names no target."""
    if len(image) < HDR_OFFSET + HDR_SIZE:
        return None
    magic, layout, size, version, flags = struct.unpack_from("<IHHII", image, HDR_OFFSET)
    t = next((t for t in TARGETS.values() if t.hdr_magic == magic), None)
    if t is None or layout < HDR_LAYOUT or size < HDR_SIZE:
        return None
    feeds = version >= t.hdr_min_version and bool(flags & HDR_FLAG_FEEDS)
    return {"target": t.key, "layout": layout, "size": size, "version": version, "flags": flags, "feeds": feeds,
            "feeds_iwdg": feeds and t.key == "stm32f4"}


def image_target(image):
    """The target a stub image is built for: its header's, or for a header-less image (STM32F4 before version 3) the
    target whose HELLO name it carries. None when neither tells."""
    h = stub_header(image)
    if h is not None:
        return h["target"]
    if len(image) >= HDR_OFFSET + 4 and struct.unpack_from("<I", image, HDR_OFFSET)[0] in [
            t.hdr_magic for t in TARGETS.values()]:
        return None                            # a header too short or of an unknown layout
    return next((t.key for t in TARGETS.values() if t.hdr_magic == HDR_MAGIC and t.hello in image), None)


def check_stub_fits(image, load, size, target=None):
    """Refuse an image that is not a stub of the target (None: any target), or a span RadioFoundry reports that is not
    where that stub runs. RadioFoundry stages the image in a buffer and copies it to its link address before the jump
    (docs/spec/debuglink.md 3.18), so the HR_C7000 rule (bss and stack inside the span) does not apply: after the jump
    the stub owns its RAM."""
    top = stub_stack_top(image)
    key = image_target(image)
    want = TARGETS[target].label if target else "a flash stub"
    if top is None or key is None or TARGETS[key].hello not in image:
        raise F4Error("this does not look like %s image (no stub entry code or header at its start)" % (
            "the %s stub" % want if target else want))
    t = TARGETS[key]
    if target is not None and key != target:
        raise F4Error("this is the %s stub image; this radio takes the %s stub" % (t.label, TARGETS[target].label))
    if load != t.run:
        raise F4Error("RadioFoundry reports its stub span at 0x%X; the %s stub runs at 0x%X" % (load, t.label, t.run))
    if not t.run + len(image) < top <= t.run + t.ram:
        raise F4Error("this stub image's stack top 0x%X is outside the RAM it runs in (0x%X-0x%X)"
                      % (top, t.run, t.run + t.ram))


def describe_stub(image):
    key = image_target(image)
    t = TARGETS.get(key)
    h = stub_header(image)
    if t is None:
        return "stub image of no known target (%d bytes)" % len(image)
    if h is None:
        return "%s stub image (%d bytes, no header: older than version %d, which a watchdog build refuses)" % (
            t.label, len(image), t.hdr_min_version)
    return "%s stub image v%d (%d bytes%s)" % (t.label, h["version"], len(image),
                                               ", feeds the %s" % t.watchdog if h["feeds"] else "")


def embedded(target):
    """(sha256, base64 lines) of the target's embedded build, () when none is embedded yet"""
    var = TARGETS[target].var
    return globals()[var + "_SHA256"], globals()[var + "_B64"]


def stub_image(target="stm32f4"):
    """The target's embedded stub build, checked against its SHA-256"""
    sha, b64 = embedded(target)
    if not b64:
        raise F4Error("no %s stub is embedded in this tool" % TARGETS[target].label)
    blob = zlib.decompress(base64.b64decode("".join(b64)))
    if hashlib.sha256(blob).hexdigest() != sha:
        raise F4Error("the embedded %s stub fails its own checksum" % TARGETS[target].label)
    return blob


def embed(path):
    """Rewrite the embedded stub of the build's target (its header says which) in this file from a build"""
    blob = open(path, "rb").read()
    key = image_target(blob)
    if key is None or stub_stack_top(blob) is None:
        raise F4Error("%s is not a stub build of a known target" % path)
    var = TARGETS[key].var
    b64 = base64.b64encode(zlib.compress(blob, 9)).decode()
    lines = ["# --- %s begin (f4stub.py --embed rewrites everything up to the end marker)" % var,
             '%s_SHA256 = "%s"' % (var, hashlib.sha256(blob).hexdigest()), "%s_B64 = (" % var]
    lines += ['    "%s"' % b64[i:i + 104] for i in range(0, len(b64), 104)]
    lines += [")", "# --- %s end" % var]
    me = os.path.abspath(__file__)
    text = open(me).read()
    a = text.index("# --- %s begin" % var)
    b = text.index("# --- %s end" % var) + len("# --- %s end" % var)
    open(me, "w").write(text[:a] + "\n".join(lines) + text[b:])
    print("embedded %s (%s): %d bytes, sha256 %s" % (path, TARGETS[key].label, len(blob),
                                                     hashlib.sha256(blob).hexdigest()))


def leave_stub(radio, a, board, log=print):
    """After a refusal that wrote nothing: reset the radio out of the stub, so it starts its firmware as before, and
    say how to leave the stub by hand if the reset did not get through."""
    cmd = "stubtool.py %s --attach --board %s --boot reset" % (getattr(a, "port", None) or "PORT", board)
    try:
        radio.reset_chip()
        log("nothing was written; the radio was reset out of the stub and starts its firmware as before")
    except (stubtool.DumpError, OSError) as e:
        log("nothing was written, but the reset out of the stub failed (%s)" % e)
    log("if the radio still runs the stub, leave it with: %s" % cmd)


def run(a, port, reopen, log=print):
    """stubtool.py's branch for the radios in BOARDS: a is its parsed arguments, port the open serial port."""
    board = a.board
    radio = F4Radio(port, log=log, retries=a.retries, reopen=reopen,
                    target=BOARDS[board]["target"] if board in BOARDS else None)
    if a.rfoundry_enter:
        found = board_from_version(radio)
        if board is None:
            board = found
        elif found is not None and found != board:
            raise F4Error("the radio says it is a %s, not a %s" % (found, board))
        radio.target = BOARDS[board]["target"] if board else "stm32f4"     # a radio that names no board: as before
        image = open(a.rfoundry_stub, "rb").read() if a.rfoundry_stub else stub_image(radio.target)
        log(describe_stub(image))
        radio.rfoundry_enter(image, radio.t.run, board=board)
    else:
        radio.attach()
        if board is None and radio.board is not None:
            board = radio.board            # a stub configured by an earlier run
    radio.check_board(board)
    radio.configure(board)
    if a.write_app:
        if board is None:
            raise F4Error("which radio? pass --board (%s)" % ", ".join(sorted(BOARDS)))
        segs = load_segments(a.write_app, board)
        t0 = time.monotonic()
        try:
            nw, nk = radio.write_image(board, segs, backup_dir=a.backup_dir or os.path.expanduser("~"),
                                       progress=lambda i, n: log("sector step %d of %d" % (i, n)))
        except CodecGuardError:
            leave_stub(radio, a, board, log)
            raise
        except (OSError, stubtool.DumpError) as e:
            if not radio.install_started:
                raise
            raise F4Error("%s\nThe install stopped part way: the application is not committed, and the bootloader won't "
                          "start it (some then start nothing until their update-mode keys). Don't reset the radio "
                          "or switch it off: reconnect the port if it dropped, then run the same write again with "
                          "--attach --board %s --write-app %s" % (e, board, a.write_app))
        log("%s: %s, %d sector(s) written, %d unchanged, verified by CRC, %.0f s" % (
            a.write_app, " + ".join("%d bytes at 0x%08X" % (len(d), ad) for ad, d in segs), nw, nk, time.monotonic() - t0))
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
    if getattr(a, "nand", None) or getattr(a, "verify_nand", None):
        # A board whose stub record names an SPI NAND: the stub serves it as the external memory, read only
        if not (board in BOARDS and BOARDS[board].get("spi_nand")):
            raise F4Error("the %s has no SPI NAND the stub reads (board.toml [flash.stub] spi_nand)" % (board or "radio"))
        if not radio.spi_size:
            raise F4Error("the %s stub found no SPI NAND answering (stub version %d)" % (radio.t.label, radio.version))
    if getattr(a, "verify_nand", None):
        data = open(a.verify_nand, "rb").read()
        start = stubtool.parse_range(a.nand_range, radio.spi_size)[0] if a.nand_range else 0
        bad = radio.verify_file(data[:len(data) // BLOCK * BLOCK], start, MEM_SPI)
        log("SPI NAND vs %s: %s" % (a.verify_nand, "identical" if not bad else
            "%d blocks differ, first at 0x%08X" % (len(bad), bad[0])))
    if getattr(a, "nand", None):
        lo, hi = stubtool.parse_range(a.nand_range, radio.spi_size)
        lo, hi = lo // BLOCK * BLOCK, min(radio.spi_size, (hi + BLOCK - 1) // BLOCK * BLOCK)
        t0 = time.monotonic()
        radio.dump(a.nand, lo, hi, mem=MEM_SPI)
        log("%s: SPI NAND 0x%X..0x%X (main areas) in %.0f s; sha256 %s" % (a.nand, lo, hi, time.monotonic() - t0,
                                                                          stubtool.fingerprint(a.nand)))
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
            raise F4Error("with these stubs --boot takes only reset")
        if board in BOARDS and not radio.committed(board) and not a.force:
            raise F4Error("the application at 0x%08X is not committed (an install was cut short): after a reset the "
                          "bootloader won't start it, and some start nothing until their update-mode keys. Finish "
                          "the install first: --attach --board %s --write-app IMAGE (--force resets anyway)"
                          % (BOARDS[board]["boot_end"], board))
        radio.reset_chip()
        log("reset sent: the bootloader starts the application")
    else:
        log(stubtool.restart_hint(board))
    return 0


# ---- self-test: the stub's rules simulated behind a fake serial port

class FakeF4:
    """The stub's protocol and safety rules (stub/common/stubeng.c) on a simulated 1 MB flash."""

    def __init__(self, flash, flash_kb=1024, fail_after=None, spi=None, version=None, target="stm32f4"):
        self.t = TARGETS[target]
        self.version = version = self.t.version if version is None else version
        self.record = b"" if version >= self.t.config_version else bytes([1]) + V2_WIRING     # version 2: wiring built in
        self.configs = 0
        self.flash = bytearray(flash)
        self.spi = bytearray(spi) if spi is not None else None
        self.flash_kb = flash_kb
        self.inb = bytearray()
        self.out = bytearray()
        self.timeout = 0.02
        self.erased, self.programs, self.resets = [], 0, 0
        self.fail_after = fail_after        # programs before the "cable" is pulled
        self.lose = {}                      # {op: [n, ...]}: the reply to that op's nth request (from 1) never comes
        self.seen = {}                      # ... the op's requests so far
        self.jedec = bytes([0xEF, 0x40, 0x18])
        self.spi_report = None              # the external memory's size HELLO reports, when not len(spi)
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
            raise OSError("cable pulled")
        self.inb += b
        while len(self.inb) >= 6:
            n = (self.inb[2] << 8) | self.inb[3]
            if len(self.inb) < 6 + n:
                return
            op, body = self.inb[1], bytes(self.inb[6:6 + n])
            del self.inb[:6 + n]
            self.handle(op, body)

    def mem(self, p, base_len, addr):
        """(buffer, offset) for a SUMS / READ request's memory byte"""
        if len(p) > base_len and p[base_len] == MEM_SPI:
            return self.spi, addr
        return self.flash, addr - FLASH_BASE

    def w(self, addr):
        o = addr - FLASH_BASE
        return int.from_bytes(self.flash[o:o + 4], "little")

    def app_base(self, rec=None):
        """The configured application base (0 for none): the record's u32, at byte 8 (STM32F4) or 4 (GD32F30x,
        AT32F43x)"""
        rec = self.record if rec is None else rec
        at = 8 if self.t.key == "stm32f4" else 4
        return int.from_bytes(rec[at:at + 4], "big") if rec else 0

    def commit(self):
        """(index, addr, size) of the commit sector, the one holding the application base"""
        return sector_of(self.t.sectors(self.flash_kb), self.app_base())

    def base_ok(self, base):
        """CONFIG's application base rule: the STM32F4 stub takes only sector 3; the GD32F30x and AT32F43x stubs any
        sector start from their MIN_APP_BASE (0x08001000) inside the map"""
        if self.t.key == "stm32f4":
            return base == APP_BASE
        s = sector_of(self.t.sectors(self.flash_kb), base)
        return s is not None and base >= 0x08001000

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
            on = bool(rec) and self.version >= self.t.config_version
            body = (self.t.hello + bytes([self.version]) + (4104).to_bytes(2, "big")
                    + (self.flash_kb if self.t.key == "stm32f4" else min(self.flash_kb, 1024)).to_bytes(2, "big")
                    + bytes([0x55, 1 | (HELLO_CONFIGURED if on else 0)])
                    + self.app_base().to_bytes(4, "big")
                    + ((self.spi_report or len(self.spi)) if self.spi and rec else 0).to_bytes(4, "big") + self.jedec)
            if self.version >= self.t.config_version:
                body += bytes([rec[0] if on else 0, len(rec)]) + rec
            self.frame(OK, body)
        elif op == OP_CONFIG and self.version >= self.t.config_version:
            self.configs += 1
            # The GD32F30x and AT32F43x stubs also take layout 2: layout 1 and an SPI NAND (8 more bytes)
            nand = self.t.key != "stm32f4" and len(p) == self.t.rec_len + 8 and p[1:2] == b"\x02"
            ok = ((len(p) == self.t.rec_len and p[1] == REC_LAYOUT) or nand) and p[0] != 0 \
                and self.base_ok(self.app_base(p)) and (self.t.key == "stm32f4" or p[2:4] == b"\0\0")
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
            mem, o0 = self.mem(p, 6, a)
            for i in range(k):
                o = o0 + i * BLOCK
                blk = bytes(mem[o:o + BLOCK])
                blank = blk == b"\xff" * BLOCK
                data = b"" if blank else blk
                self.frame(OK, (zlib.crc32(blk) & 0xFFFFFFFF).to_bytes(4, "big") + bytes([2 if blank else 0])
                           + len(data).to_bytes(2, "big") + data)
        elif op == OP_PEEK:
            a, n = int.from_bytes(p[:4], "big"), int.from_bytes(p[4:6], "big")
            self.frame(OK, bytes(self.flash[a - FLASH_BASE:a - FLASH_BASE + n]))
        elif op == OP_ERASE:
            s = p[0]
            c, base = self.commit()[0], self.app_base()
            sec = self.t.sectors(self.flash_kb)
            if (int.from_bytes(p[1:5], "big") != self.t.magic or s < c or s >= len(sec)
                    or (s != c and self.w(base) != 0xFFFFFFFF)):
                return self.frame(REFUSED)
            _, a, size = sec[s]
            self.flash[a - FLASH_BASE:a - FLASH_BASE + size] = b"\xff" * size
            self.erased.append(s)
            self.frame(OK)
        elif op == OP_PROGRAM:
            a, data = int.from_bytes(p[:4], "big"), p[4:]
            _, ca, cn = self.commit()
            base = self.app_base()
            if a < base or (a + len(data) > ca + cn and self.w(base) != 0xFFFFFFFF):
                return self.frame(REFUSED)
            o = a - FLASH_BASE
            if self.flash[o:o + len(data)] != b"\xff" * len(data):
                return self.frame(REFUSED)
            self.flash[o:o + len(data)] = data
            self.programs += 1
            self.frame(OK)
        elif op == OP_XERASE:
            a = int.from_bytes(p[:4], "big")
            if int.from_bytes(p[4:8], "big") != self.t.magic:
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
            if write and int.from_bytes(p[1:5], "big") != self.t.magic:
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
            self.frame(BADOP)


def self_test():
    fails = []

    def check(c, what):
        if not c:
            fails.append(what)
            print("FAIL: " + what)

    quiet = lambda *a: None
    # The image header: RadioFoundry enters only a stub whose header says it feeds the IWDG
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
    fake.erased = []
    nw, nk = r.write_image("dm1701", segs, backup_dir=tmp)
    check(nw == 0 and nk == 7 and fake.erased == [], "dm1701: the same image again writes nothing")

    # ERASE: the sector in one byte up to 255, in two past it (a GD32F30x part of 3 MB: 768 sectors)
    sent = []
    g = F4Radio(FakeF4(stock(5)), log=quiet)
    g.target = "gd32f30x"
    g.request = lambda op, payload=b"", **kw: sent.append((op, bytes(payload)))
    g.guard = lambda *a: None
    g.flash_kb = 3072
    check(len(g.sectors()) == 768 and g.sectors()[-1][1] == 0x082FF000, "gd32f30x: 768 sectors on a 3 MB part")
    g.erase(255)
    g.erase(600)
    magic = (0x47445342).to_bytes(4, "big")
    check(sent == [(OP_ERASE, bytes([255]) + magic), (OP_ERASE, bytes([0x02, 0x58]) + magic)],
          "erase: one byte for 255, two for 600 (%r)" % sent)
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
        check(isinstance(e.__cause__, OSError) and "DFU" in str(e) and "--attach --board dm1701" in str(e)
              and "rfoundry flash" in str(e), "interrupted: the error says DFU and how to finish (%s)" % e)
    check(fake.w(APP_BASE) == 0xFFFFFFFF, "interrupted: the application is not committed (DFU on the next start)")
    check(bytes(fake.flash[:0xC000]) == boot, "interrupted: bootloader untouched")
    fake.fail_after = None
    nw, _ = r.write_image("dm1701", segs, backup_dir=tmp)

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
        check("DFU" in str(e) and fake.w(APP_BASE) == 0xFFFFFFFF, "two lost replies in one sector: uncommitted, said")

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
        saved = os.path.join(tmp, "shared_sector6_0x08040000.bin")
        check(os.path.exists(saved) and open(saved, "rb").read() == bytes(f[0x40000:0x60000]), "shared: sector 6 saved first")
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

    # The GD32F30x and AT32F43x stubs (stub/gd32f30x, stub/at32f43x): their numbers match the headers, the embedded
    # image is that target's, and an install on a board of that target commits the sector at the board's application
    # base. The board: any registry board whose platform builds that stub (none: these checks are skipped)
    for gkey, gpfx, gsector, other in (("gd32f30x", "GD32", GD32_SECTOR, "at32f43x"),
                                       ("at32f43x", "AT32", AT32_SECTOR, "gd32f30x")):
        gt = TARGETS[gkey]
        if hdr_src is not None:
            try:
                gd_src = open(os.path.join(root, gt.stub_dir, gt.key[:2] + "32stub_header.h")).read() + open(
                    os.path.join(root, gt.stub_dir, gt.key[:2] + "32stub.h")).read()
            except OSError:
                gd_src = ""
            gdefs = dict((m.group(1), int(m.group(2), 0)) for m in
                         re.finditer(r"#define\s+(" + gpfx + r"\w+)\s+\(?(0x[0-9A-Fa-f]+|\d+)u", gd_src))
            names = (("STUB_HDR_OFFSET", HDR_OFFSET), ("STUB_HDR_MAGIC", gt.hdr_magic), ("STUB_HDR_LAYOUT", HDR_LAYOUT),
                     ("STUB_HDR_SIZE", HDR_SIZE), ("STUB_VERSION", gt.version),
                     ("STUB_FLAG_FEEDS_" + gt.watchdog, HDR_FLAG_FEEDS), ("STUB_RUN_ADDR", gt.run),
                     ("STUB_MAGIC", gt.magic), ("_SECTOR_SIZE", gsector), ("_REC_LEN", gt.rec_len),
                     ("_REC_LAYOUT", REC_LAYOUT))
            for name, mine in ((gpfx + n, v) for n, v in names):
                check(gdefs.get(name) == mine, "f4stub.py's %s matches the %s stub's headers (%r, %r)" % (
                    name, gt.label, mine, gdefs.get(name)))
            check('"%s"' % gt.hello.decode() in gd_src, "the %s stub's HELLO name is %s" % (gt.label, gt.hello))
        gimg = stub_image(gt.key)
        gh = stub_header(gimg)
        check(gh is not None and gh["target"] == gt.key and gh["feeds"] and not gh["feeds_iwdg"],
              "the embedded %s stub has its header and feeds the %s (%r)" % (gt.label, gt.watchdog, gh))
        check(image_target(stub_image()) == "stm32f4" and image_target(gimg) == gt.key, "images name their target")
        check(stub_stack_top(gimg) == gt.run + gt.ram if hdr_src is not None else stub_stack_top(gimg) is not None,
              "the %s entry code loads the stack top (0x%X)" % (gt.label, stub_stack_top(gimg) or 0))
        check_stub_fits(gimg, gt.run, 8192, gt.key)
        for img, load, tgt, what in ((gimg, RUN_ADDR, "stm32f4", "the %s image offered to an STM32F4 radio" % gt.label),
                                     (stub_image(), RUN_ADDR, gt.key, "the STM32F4 image offered to a %s radio" % gt.label),
                                     (stub_image(other), gt.run, gt.key, "the %s image offered to a %s radio" % (
                                         TARGETS[other].label, gt.label)),
                                     (gimg, gt.run + 0x1000, gt.key, "the %s image at another span" % gt.label)):
            try:
                check_stub_fits(img, load, 8192, tgt)
                check(False, "%s: refused" % what)
            except F4Error:
                pass
        check(gt.label in describe_stub(gimg) and gt.watchdog in describe_stub(gimg), describe_stub(gimg))
        gboards = sorted(k for k, b in BOARDS.items() if b["target"] == gt.key)
        if gboards:
            gb = gboards[0]
            B = BOARDS[gb]
            base = B["boot_end"]
            end = B["owned"][-1][1]
            gboot = bytes((i * 11 + 5) & 0xFF for i in range(base - FLASH_BASE))
            above = bytes((i * 13 + 1) & 0xFF for i in range(0x100000 - (end - FLASH_BASE)))

            def gstock():
                g = bytearray((i * 3 + 7) & 0xFF for i in range(0x100000))
                g[:len(gboot)] = gboot
                g[end - FLASH_BASE:] = above
                return g

            gf = FakeF4(gstock(), target=gt.key)
            r = F4Radio(gf, log=quiet)
            r.hello()
            check(r.target == gt.key and r.version == gt.version and r.board is None,
                  "%s: the %s stub answers, unconfigured" % (gb, gt.label))
            r.configure(gb)
            check(r.board == gb and r.app_base == base and r.record == record(B), "%s: configured, echo checked" % gb)
            image = app(300000, 3)
            nw, nk = r.write_image(gb, [(base, image)], backup_dir=tmp)
            first = sector_of(gt.sectors(1024), base)[0]
            nsec = (end - base) // gsector
            check(gf.erased[0] == first and sorted(gf.erased) == list(range(first, first + nsec)),
                  "%s: the commit sector %d erased first, only owned sectors (%d erased)" % (gb, first, len(gf.erased)))
            check(nw == nsec and nk == 0, "%s: %d sectors written (%d, %d)" % (gb, nsec, nw, nk))
            o = base - FLASH_BASE
            check(bytes(gf.flash[:o]) == gboot, "%s: bootloader untouched" % gb)
            check(bytes(gf.flash[end - FLASH_BASE:]) == above, "%s: the flash after the application untouched" % gb)
            check(bytes(gf.flash[o:o + len(image)]) == image and gf.flash[o + len(image):end - FLASH_BASE] ==
                  b"\xff" * (end - FLASH_BASE - o - len(image)), "%s: the image in place, the rest erased" % gb)
            nw, nk = r.write_image(gb, [(base, image)], backup_dir=tmp)
            check(nw == 0, "%s: the same image again writes nothing (%d)" % (gb, nw))
            if B.get("spi_nand"):
                # an SPI NAND: the record's size is the largest part fitted, the chip's own size comes from its ID
                for jedec, want in ((b"\x98\xc2\x00", 128 << 20), (b"\xc8\xd2\x00", 256 << 20),
                                    (b"\xef\xaa\x00", B["spi_nand"]["mb"] << 20)):
                    gf = FakeF4(gstock(), spi=b"\xff" * BLOCK, target=gt.key)
                    gf.jedec, gf.spi_report = jedec, B["spi_nand"]["mb"] << 20
                    r = F4Radio(gf, log=quiet)
                    r.hello()
                    r.configure(gb)
                    check(r.spi_size == min(want, B["spi_nand"]["mb"] << 20), "%s: NAND %s reads as %d MB (%d)"
                          % (gb, jedec.hex(), want >> 20, r.spi_size >> 20))
            # an interrupted install leaves the application uncommitted
            gf = FakeF4(gstock(), target=gt.key, fail_after=3)
            r = F4Radio(gf, log=quiet)
            r.hello()
            r.configure(gb)
            try:
                r.write_image(gb, [(base, app(200000, 9))], backup_dir=tmp)
                check(False, "%s: a pulled cable fails the install" % gb)
            except (OSError, F4Error, stubtool.DumpError):
                pass
            check(gf.w(base) == 0xFFFFFFFF, "%s: interrupted: the application is not committed" % gb)
            gf.fail_after = None            # the cable back in
            check(r.install_started and not r.committed(gb), "%s: interrupted: committed() says so" % gb)
            ns = lambda **kw: argparse.Namespace(**dict(dict(
                board=gb, retries=0, rfoundry_enter=False, write_app=None, peek=None, verify_progmem=None,
                progmem=None, q128=None, verify_q128=None, write_q128=None, secreg=None, write_secreg=None,
                boot="reset", force=False, backup_dir=tmp), **kw))
            try:
                run(ns(), gf, None, log=quiet)
                check(False, "%s: --boot reset refused while the application is not committed" % gb)
            except F4Error as e:
                check(gf.resets == 0 and "not committed" in str(e),
                      "%s: --boot reset refused while the application is not committed" % gb)
            run(ns(force=True), gf, None, log=quiet)
            check(gf.resets == 1, "%s: --force resets anyway" % gb)
            r.write_image(gb, [(base, app(200000, 9))], backup_dir=tmp)
            check(r.committed(gb), "%s: a second run commits the application" % gb)
            run(ns(), gf, None, log=quiet)
            check(gf.resets == 2, "%s: --boot reset once committed" % gb)
            # the bootloader's sectors: the protect list refuses them before the stub sees the request
            gf = FakeF4(gstock(), target=gt.key)
            r = F4Radio(gf, log=quiet)
            r.hello()
            r.configure(gb)
            try:
                r.erase(0)
                check(False, "%s: erasing the bootloader refused" % gb)
            except F4Error as e:
                check(gf.erased == [] and ("protected" in str(e) or not B["protect"]),
                      "%s: erasing the bootloader refused by the protect list (%s)" % (gb, e))
            # a board of the other target is refused by this stub, and the other way round
            try:
                r.configure("dm1701")
                check(False, "a %s stub refuses an STM32F4 board" % gt.label)
            except F4Error:
                pass
            f = FakeF4(stock(5))
            r = F4Radio(f, log=quiet)
            r.hello()
            try:
                r.configure(gb)
                check(False, "an STM32F4 stub refuses the %s" % gb)
            except F4Error:
                pass
            r = F4Radio(FakeF4(gstock(), target=gt.key), log=quiet, target="stm32f4")
            try:
                r.hello()
                check(False, "a %s stub answering where the STM32F4 one was sent is refused" % gt.label)
            except F4Error:
                pass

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
        built = open(sys.argv[2], "rb").read()
        key = image_target(built)
        if key is None:
            print("%s is not a stub build of a known target" % sys.argv[2])
            sys.exit(1)
        same = bool(embedded(key)[1]) and built == stub_image(key)
        print("the embedded %s stub %s %s" % (TARGETS[key].label, "matches" if same else "differs from", sys.argv[2]))
        sys.exit(0 if same else 1)
    print(__doc__)
    sys.exit(2)
