#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""f4stub: the host side of the Cortex-M flash stubs that share the protocol engine (stub/common): the STM32F4 stub
(stub/stm32f4, docs/spec/stub-stm32f4.md), the GD32F30x stub (stub/gd32f30x, docs/spec/stub-gd32f30x.md), the
AT32F43x stub (stub/at32f43x, docs/spec/stub-at32f43x.md) and the K22F stub (stub/k22f, docs/spec/stub-k22f.md).

A stub (built with `make -C stub/<target>`) is loaded by a running RadioFoundry built with CONFIG_STUB_ENTRY=y
through the debug link's STUB command, over the radio's USB serial port. It then answers on the same port (or, if it
had to enumerate again, on a port with the same serial number). stubtool.py hands the radios in BOARDS to it:

    stubtool.py PORT --write-app build/dm1701/rfoundry_dm1701.bin   install a build, then restart into it
    stubtool.py PORT --write-app build/dm1701/rfoundry_dm1701_codec.bin   a build merged with the codec
    stubtool.py PORT --rfoundry-enter --progmem flash.bin                      back up the whole internal flash (1 MB)
    stubtool.py PORT --rfoundry-enter --verify-progmem flash.bin               compare by CRC
    stubtool.py PORT --rfoundry-enter --q128 spi.bin                           back up the external SPI flash (16 MB)
    stubtool.py PORT --rfoundry-enter --write-q128 spi.bin                     put it back (changed 4 KB sectors only)
    stubtool.py PORT --rfoundry-enter --secreg secreg.bin                      back up the SPI flash's security registers
    stubtool.py PORT --attach --board md380 --write-secreg secreg.bin --confirm-secreg   put them back (changed registers only)
    stubtool.py PORT --boot reset                                         restart into the firmware
    f4stub.py --self-test                                                 against a simulated radio, no hardware
    f4stub.py --embed build/stub-stm32f4/f4stub.bin                       put a new stub build into this file
    f4stub.py --embed build/stub-gd32f30x/gd32stub.bin                    (each target's image has its own place)
    f4stub.py --embed build/stub-at32f43x/at32stub.bin
    f4stub.py --embed build/stub-k22f/k22stub.bin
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
F4STUB_SHA256 = "a974cee963aa1ebbaa464c631e411b792228653513d10fb52fa983585e884204"
F4STUB_B64 = (
    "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"
    "p6IT7w=="
)
# --- F4STUB end
# --- GDSTUB begin (f4stub.py --embed rewrites everything up to the end marker)
GDSTUB_SHA256 = "90483cff9ba625b22393bc1dbb67f60e78612e5949c88c6a17f1ace3525a3a91"
GDSTUB_B64 = (
    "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"
)
# --- GDSTUB end
# --- ATSTUB begin (f4stub.py --embed rewrites everything up to the end marker)
ATSTUB_SHA256 = "e938159703c1a05e13cdc8747fad4dbea3c95a4c9eb7f20957ebc4d8e195b607"
ATSTUB_B64 = (
    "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"
    "L/y/6Pzqp55bWrUCoU/oP5XVCP03m3gVIQ=="
)
# --- ATSTUB end
# --- K22STUB begin (f4stub.py --embed rewrites everything up to the end marker)
K22STUB_SHA256 = "773d2f1702ec5d2dc2cd279cc4bd64b1e44c5e0ec40de76884e4ba95e57830d0"
K22STUB_B64 = (
    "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"
)
# --- K22STUB end
MAGIC = 0x46345342                     # 'F4SB': the STM32F4 stub's ERASE and RESET (stub/stm32f4/f4stub.h)
OP_HELLO, OP_PEEK, OP_SUMS, OP_READ, OP_RESET, OP_ERASE, OP_PROGRAM = 0x01, 0x02, 0x07, 0x09, 0x0D, 0x10, 0x11
OP_XERASE, OP_XPROGRAM, OP_CONFIG = 0x12, 0x13, 0x14
OP_SREAD, OP_SWRITE = 0x15, 0x16       # the SPI flash's security registers (stub version 5)
OP_DRAW = 0x17                         # the BL2's screen (boot/boot_gfx.h); BADOP from a stub without it
# Draw commands (boot/boot_gfx.h BOOT_GFX_CMD_*, BOOT_SCREEN_*)
GFX_START, GFX_SCREEN, GFX_TEXT, GFX_BAR, GFX_LIGHT = 0x01, 0x03, 0x05, 0x06, 0x07
SCREEN_FACTORY = 4


def gfx_text(line, text):
    """A TEXT command: line 0 or 1, ASCII"""
    b = text.encode("ascii")
    return [GFX_TEXT, line, len(b)] + list(b)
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
UID_ADDRS = {"stm32f4": UID_ADDR, "gd32f30x": 0x1FFFF7E8, "at32f43x": 0x1FFFF7E8,
             "k22f": 0x40048058}   # each target's (its stub may PEEK it)
APP_BASE = 0x0800C000                  # sector 3: the bootloader starts the application here; 0-2 are never written
SUM_MAX = 800                          # SUMS records per request (the stub allows 820)
READ_PACK = 16                         # blocks per READ request
ERASE_TIMEOUT = 6.0                    # 128 KB: 2 s worst case in the data sheet, the stub gives up at 4 s
RUN_ADDR = 0x20000000                  # the stub's link address, which RadioFoundry reports as STUB INFO's load_addr
DESC_LEN = 0x80                        # the codec descriptor at the end of the codec flash (platform/cortexm/codec_desc.h)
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


K22_SECTOR, K22_SECTORS = 0x1000, 128  # stub/k22f/k22stub.h: 4 KB logical sectors, up to 512 KB


def k22_sectors(flash_kb=512):
    """[(index, addr, size)] the K22F stub's engine sees: 4 KB sectors from address 0; the stub erases the two 2 KB
    physical sectors each holds (docs/spec/stub-k22f.md 2)."""
    return [(i, i * K22_SECTOR, K22_SECTOR) for i in range(min(flash_kb * 1024 // K22_SECTOR, K22_SECTORS))]


class Target:
    """A stub target: its image (embedded in this file as <var>_B64), the header that names it, its HELLO name and op
    magic, the protocol versions, the flash map its engine sees, the board record CONFIG takes, and where RadioFoundry
    runs the image (run, the link address; ram, what the stub may use from there, its stack top included), and its
    program unit (unit: PROGRAM's alignment and length in bytes, which is also what the install's commit writes), and
    where its program flash starts (base)."""

    def __init__(self, key, label, hello, magic, hdr_magic, hdr_min_version, version, config_version, rec_len, run, ram,
                 sectors, var, watchdog, unit=4, base=FLASH_BASE):
        self.key, self.label, self.hello, self.magic = key, label, hello, magic
        self.hdr_magic, self.hdr_min_version, self.version, self.config_version = (hdr_magic, hdr_min_version, version,
                                                                                    config_version)
        self.rec_len, self.run, self.ram, self.sectors, self.var, self.watchdog = (rec_len, run, ram, sectors, var,
                                                                                    watchdog)
        self.unit, self.base = unit, base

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
    "k22f": Target("k22f", "K22F", b"K2STUB", 0x4B325342, 0x4853324B, 1, 1, 1, 24, 0x1FFF0000, 64 * 1024,
                   k22_sectors, "K22STUB", "WDOG", unit=8, base=0),
}


def board_target(b):
    """The target of a registry board: the one its platform builds (platform.toml stubs), None if none."""
    return next((k for k, t in TARGETS.items() if t.stub_dir in b.platform_stubs), None)


def protected(b):
    """A registry board's protected regions, with the write floor of an SPI NOR on GPIO pins ([flash.stub] spi_gpio floor,
    which the stub checks too) as one more"""
    n = b.stub.get("spi_gpio")
    return b.protect + ([floor_region(n["floor"])] if n and n["floor"] else [])


def floor_region(floor):
    return {"mem": "data", "start": 0, "end": floor, "what": "the radio's own data"}


# Flash the firmware owns on each radio: the application region of its linker script (the board registry,
# tools/boards.py), from the image's start ("boot_end"): a BL2 in front of the application is the firmware's too. Everything else in a sector that is rewritten is read back from the radio and written again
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
BOARDS = {b.id: {"name": b.name, "names": tuple(b.debuglink_names), "owned": [(b.stub["boot_end"], b.app_region[1])],
                 "codec": b.codec_slot if b.stub.get("codec_image_end") else (b.app_region[1], b.flash_end) if b.app_region[1] < b.flash_end else None, "id": b.stub["id"], "target": board_target(b),
                 "hse": b.stub.get("hse"), "boot_end": b.stub["boot_end"], "ram_end": b.stub.get("ram_end") or 0x20020000, "spi": b.stub.get("spi"),
                 "spi_nand": b.stub.get("spi_nand"), "spi_gpio": b.stub.get("spi_gpio"),
                 "app_end": b.stub.get("app_end"), "codec_image_end": b.stub.get("codec_image_end"),
                 "protect": protected(b), "bl2": b.bl2}
          for b in rfoundryboards.BOARDS.values() if b.stub and b.stub["tool"] == "f4stub"}


class Part:
    """One image of an install, with its own commit (F4Radio.parts): written with the stub's base at `base` (so the
    stub's interlock holds for it alone), its first word programmed last. owned: the flash it may write, [(lo, hi)];
    segments: its bytes. screen: the BL2's screen may be drawn while it is written, because the part lies behind the
    BL2: a part that holds the screen's code never calls into it half written"""

    def __init__(self, name, base, owned, segments, screen):
        self.name, self.base, self.owned, self.segments, self.screen = name, base, owned, segments, screen


def blocks_to_program(addr, data):
    """The 4 KB program requests that put data at addr: (address, bytes), all-0xFF pieces skipped (erased already)"""
    for off in range(0, len(data), BLOCK):
        piece = data[off:off + BLOCK]
        if piece != b"\xff" * len(piece):
            yield addr + off, piece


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


def k22_pin_byte(name):
    """'PTE5' -> 0x85 (port * 32 + pin, platform/k22f/k22f_pin.h), None -> 0xFF"""
    if name is None:
        return 0xFF
    if len(name) < 4 or name[:2] != "PT" or not "A" <= name[2] <= "E" or not 0 <= int(name[3:]) <= 31:
        raise ValueError("pin %r" % name)
    return (ord(name[2]) - ord("A")) * 32 + int(name[3:])


def k22_record(b):
    """The K22F stub's 24-byte board record (stub/k22f/k22stub.h): the writable flash, and the SPI NOR on GPIO pins with
    its chip select's idle state and its write floor. The writable end is rounded down to the stub's 4 KB sectors, so the
    board's kept sector stays out of reach"""
    n = b.get("spi_gpio")
    rec = bytes([b["id"], 1, 1 if n else 0, 1 if n and n["cs_released"] else 0]) + b["boot_end"].to_bytes(4, "big")
    rec += (b["app_end"] // K22_SECTOR * K22_SECTOR).to_bytes(4, "big") + (n["floor"] if n else 0).to_bytes(4, "big")
    return rec + bytes([k22_pin_byte(n and n[k]) for k in ("sck", "mosi", "miso", "cs")]) + bytes(4)


def record(b):
    """The board record the stub's CONFIG takes, from a profile's fields (BOARDS): the GD32F30x and AT32F43x stubs'
    8 bytes (stub/gd32f30x/gd32stub.h, stub/at32f43x/at32stub.h: board id, layout, 0, the bootloader's end), 16 with an SPI NAND, or the STM32F4 stub's 24 (stub/stm32f4/f4stub.h)"""
    if b.get("target") == "k22f":
        return k22_record(b)
    if b.get("target", "stm32f4") != "stm32f4":
        nand = b.get("spi_nand")
        rec = bytes([b["id"], 2 if nand else 1, 0, 0]) + b["boot_end"].to_bytes(4, "big")
        if nand:
            # Layout 2: the SPI NAND the stub reads as the external memory (stub/common/stubnand.h)
            page = nand.get("page") or 2048
            if page not in (2048, 4096):
                raise ValueError("the stubs read SPI NAND pages of 2 KB or 4 KB, not %d bytes" % page)
            rec += bytes([pin_byte(nand["cs"]), pin_byte(nand["clk"]), pin_byte(nand["io0"]), pin_byte(nand["io1"]),
                          (1 if nand["dual"] else 0) | (2 if page == 4096 else 0), 0]) + nand["mb"].to_bytes(2, "big")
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
            "id": 0xFE, "target": "stm32f4", "hse": 8000000, "boot_end": APP_BASE, "ram_end": 0x20020000,
            "spi": {"bus": 2, "mode": 3, "hz": 4500000, "sck": "PB13", "miso": "PB14", "mosi": "PB15", "af": 5,
                    "cs": "PB12", "idle": ["PD14"]}}


def config_record(board_id):
    """The board record of one of BOARDS"""
    return record(BOARDS[board_id])


def behind_stage(board_id):
    """The application's first byte behind the board's BL2, None for a board without one"""
    fs = BOARDS[board_id].get("bl2") if board_id in BOARDS else None
    return BOARDS[board_id]["boot_end"] + fs[0] if fs else None


def starts_with_stage(board_id, head):
    """Whether head, the bytes at the image's start (8 or more), begins the board's BL2: its signature and a reset vector
    inside it"""
    end = behind_stage(board_id)
    return (end is not None and len(head) >= 8 and head.startswith(BOARDS[board_id]["bl2"][1])
            and BOARDS[board_id]["boot_end"] <= int.from_bytes(head[4:8], "little") & ~1 < end)


def board_by_id(num, target=None):
    """The board whose stub id is num (among target's boards when given: ids are unique per tool, the check is cheap)"""
    return next((bid for bid, b in BOARDS.items() if b["id"] == num and target in (None, b["target"])), None)


class F4Error(stubtool.DumpError):
    pass


class F4Refusal(F4Error, stubtool.Refusal):
    """A request turned down for what it is, before any write (stubtool.Refusal)."""


class CodecGuardError(F4Refusal):
    """guard_codec's refusal: raised before any erase, so the radio's flash is as it was."""


class UncommittedError(F4Error, stubtool.UncommittedError):
    """write_image stopped after it erased the commit sector (a lost link, a failed step, a verify): the application is not
    committed, so the radio has nothing to start until an install finishes. The message says how to finish."""


def finish_note():
    """How to finish an uncommitted install: through the stub while it runs (the same command finds it, stubtool
    pick_route), else through the radio's update mode (each radio's Installing section has its keys); the same words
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
        return low_latency(self.serial.serial_for_url(path, self.baud, timeout=0.1, write_timeout=stubtool.WRITE_LIMIT))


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


def load_segments(path, board_id, data=None):
    """[(addr, bytes)] for a build: the application .bin at the board's application base, and for an image merged with
    the codec (rfoundry_<board>_codec.bin, which runs to the end of flash) the codec sectors as a second segment.
    data: the file's bytes as they are written (stamped), when read already"""
    if data is None:
        data = open(path, "rb").read()
    base = BOARDS[board_id]["boot_end"]
    codec = BOARDS[board_id]["codec"]
    if codec is None or base + len(data) <= codec[0]:
        return [(base, data)]
    end = BOARDS[board_id].get("codec_image_end") or codec[1]   # a K22F image ends at the codec's descriptor
    if base + len(data) != end:
        raise F4Error("%s runs to 0x%08X: a build merged with the codec runs to 0x%08X, a plain build ends before "
                      "0x%08X" % (path, base + len(data), end, codec[0]))
    cut = codec[0] - base
    return [(base, data[:cut].rstrip(b"\xff")), (codec[0], data[cut:] + b"\xff" * (codec[1] - end))]


def check_bl2(board_id, segments, replace=False):
    """On a board whose build starts with RadioFoundry's BL2 (make's rfoundry_<board>_install.bin), refuse an image
    whose bytes at the application base are not one: the application alone there overwrites the stage, and the radio
    stays dark until its factory update mode. replace: write it anyway (the self-tests)"""
    fs = BOARDS[board_id].get("bl2")
    if fs is None or replace:
        return
    base = BOARDS[board_id]["boot_end"]
    head = next((d[base - a:] for a, d in segments if a <= base < a + len(d)), None)
    if head is None:
        return
    if len(head) >= fs[0] and starts_with_stage(board_id, head):
        return
    raise F4Refusal("the %s starts its firmware through RadioFoundry's BL2 at 0x%08X, and this image does not "
                  "start with one: write the install image (rfoundry_%s_install.bin), not the application alone. "
                  "Nothing was written" % (BOARDS[board_id]["name"], base, board_id))


class F4Radio(stubtool.Radio):
    """A radio running one of the stubs in TARGETS. port: a pyserial-like object; reopen: a callable that opens the port
    again (after the stub enumerated afresh) and returns it, or None. target: the TARGETS key the stub to load is (set by
    run() before the hand-over, so a wrong image is refused before it is sent), then the one HELLO names."""

    def __init__(self, port, log=print, retries=3, reopen=None, target=None):
        super().__init__(port, log=log, retries=retries)
        self.reopen = reopen
        self.target = target
        self.flash_kb = 0
        self.rdp = 0
        self.adopted = False
        self.version = 0           # from HELLO
        self.board = None          # the BOARDS key the stub is configured for (version 4), or None
        self.planned = {}          # {part key: (new, changed, kept, saved)}: an install's first plans, kept across its runs
        self.record = b""          # the board record HELLO echoes
        self.screen = True         # draw on the BL2's screen until the radio says it has none
        self.part = None           # the Part being written: the stub's base is its base (base)
        self.done = self.total = 0  # bytes programmed of the install's total (program, write_image)
        self.progress = None       # write_image's progress(done, total)
        self.screen_on = False     # the screen started (GFX_START sent)
        self.packed = 0            # READ blocks that came LZ4-compressed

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
            raise F4Refusal("the %s stub answers on this port, but this radio needs the %s stub: wrong port? Nothing was "
                            "written, and the radio on this port can stay on" % (t.label, self.t.label))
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
        rec = record(dict(BOARDS[board_id], boot_end=self.base(board_id)))
        if self.board == board_id and self.record == rec:
            return
        moved = self.board == board_id         # the same radio, the base moved to another part (parts)
        self.request(OP_CONFIG, rec, retries=0)
        self.hello()
        if self.board != board_id or self.record != rec or self.app_base != self.base(board_id):
            self.board = None
            raise F4Error("the stub did not take the %s's board record (HELLO echoes %s): nothing written"
                          % (BOARDS[board_id]["name"], self.record.hex() or "none"))
        if not moved:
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
            except F4Refusal:               # another chip's stub answers: no port to wait for
                raise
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

    def base(self, board_id):
        """The stub's base for board_id: the start of the part being written (parts()), else the board's own"""
        b = BOARDS[board_id]["boot_end"]
        return self.part.base if self.part is not None and self.board == board_id else b

    def commit_addr(self, board_id=None):
        """The application base, whose first word is the commit: the board's (board_id, else the one the stub is
        configured for), or the STM32F4 one when neither is known"""
        b = board_id or self.board
        return self.base(b) if b in BOARDS else APP_BASE

    def committed(self, board_id=None):
        """Whether the firmware is complete: the image's first word (the commit, programmed last) is there, and behind a
        BL2 the application's first word too, which its own part commits (parts). An
        install cut short leaves one of them erased: the bootloader doesn't start the image, or the BL2 runs its
        loader"""
        b = board_id or self.board
        if b not in BOARDS:
            return int.from_bytes(self.peek(APP_BASE, 4), "little") != 0xFFFFFFFF
        head = self.peek(BOARDS[b]["boot_end"], 8)
        if starts_with_stage(b, head):
            return int.from_bytes(self.peek(behind_stage(b), 4), "little") != 0xFFFFFFFF
        return int.from_bytes(head[:4], "little") != 0xFFFFFFFF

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

    def blocks(self, a, count, mem=MEM_INTERNAL, wire=False, lz4=False):
        """Generator of the `count` 4 KB blocks from a, streamed (READ), each checked against the stub's CRC-32
        (FrameError when one doesn't match or a frame is damaged: the rest of the stream must then be drained).
        wire: (block, the bytes its frame took on the cable) instead."""
        self.flush_input()
        payload = a.to_bytes(4, "big") + bytes([count, 1 if lz4 else 0]) + self.mem_byte(mem)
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
            self.packed += r[4] == 1
            yield (blk, len(r) + 6) if wire else blk
            a += BLOCK

    def link_blocks(self, count):
        """check_link's read: blocks of the bootloader (never erased, so full blocks on a rerun too), streamed and
        checked by CRC. Yields the bytes each took on the cable."""
        for _, wire in self.blocks(self.t.base, min(count, (self.commit_addr() - self.t.base) // BLOCK), wire=True):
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
    # the bootloader would start nothing, the radio dark
    UNCOMMITTED = "the commit word reads erased"

    def app_committed(self):
        return self.committed()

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
                for blk in self.blocks(a, count, mem, lz4=True):   # LZ4 where the stub offers it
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
        sec = {i: (a, n) for i, a, n in self.sectors()}
        if sector in sec:
            self.guard("progmem", sec[sector][0] - self.t.base, sum(sec[sector]) - self.t.base, "erase")
        # One byte up to sector 255, two (big endian) past it: a stub that reports a map that large takes them
        num = bytes([sector]) if sector < 256 else sector.to_bytes(2, "big")
        self.request(OP_ERASE, num + self.t.magic.to_bytes(4, "big"), retries=0, timeout=ERASE_TIMEOUT)

    def program(self, addr, data):
        """Program data (whole program units) at addr in pieces of up to 4 KB, skipping
        all-0xFF pieces (erased)."""
        u = self.t.unit
        if addr % u or len(data) % u:
            raise F4Error("program 0x%08X+%d: whole %d-byte units only" % (addr, len(data), u))
        self.guard("progmem", addr - self.t.base, addr + len(data) - self.t.base)
        for a, piece in blocks_to_program(addr, data):
            self.request(OP_PROGRAM, a.to_bytes(4, "big") + piece, retries=0, timeout=2.0)
            self.advance(len(piece))

    def advance(self, n):
        """n more bytes programmed: the caller's progress, and the bar on the BL2's screen where the part being
        written may draw (Part.screen), each only when the whole percent moves"""
        if not self.total:
            return
        was = self.done * 100 // self.total
        self.done = min(self.total, self.done + n)
        now = self.done * 100 // self.total
        if now != was:
            if self.progress:
                self.progress(self.done, self.total)
            if self.part is not None and self.part.screen:
                self.show_progress(self.done, self.total)

    def reset_chip(self):
        """System reset: the bootloader runs, then the application, unless the application's first word is blank."""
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

    def commit_sector(self, base):
        """The sector at a part's base: erased first, its first word programmed last (the commit)"""
        s = sector_of(self.sectors(), base)
        if s is None:
            raise F4Error("0x%08X is not a sector start of the %s stub's map" % (base, self.t.label))
        return s[0]

    def plan(self, board_id, part, backup_dir=None, kept_files=()):
        """{sector index: new content} for every sector that holds firmware-owned flash, and which of those differ
        from the radio. Owned bytes come from the segments (0xFF where they have none); the rest is read back. A
        segment that covers the codec sectors whole (load_segments) makes them owned too."""
        base, owned, segments = part.base, list(part.owned), part.segments
        codec = BOARDS[board_id]["codec"]
        if codec and any(a == codec[0] and len(d) == codec[1] - codec[0] for a, d in segments):
            owned.append(codec)
        for addr, data in segments:
            if not any(lo <= addr and addr + len(data) <= hi for lo, hi in owned):
                raise F4Refusal("image data at 0x%08X..0x%08X is outside the flash the firmware owns on the %s (%s): a "
                              "wrong board?" % (addr, addr + len(data) - 1, BOARDS[board_id]["name"],
                              ", ".join("0x%08X..0x%08X" % (lo, hi - 1) for lo, hi in owned)))
        if not segments or segments[0][0] != base or len(segments[0][1]) < 8:
            raise F4Refusal("the image must start at 0x%08X with the vector table" % base)
        sp = int.from_bytes(segments[0][1][:4], "little")
        if not self.t.run <= sp < BOARDS[board_id]["ram_end"]:
            raise F4Refusal("the image's first word 0x%08X is not a RAM stack pointer: the bootloader would not start it" % sp)
        new, changed, kept = {}, [], {}
        for idx, saddr, size in self.sectors():
            parts = [(max(lo, saddr), min(hi, saddr + size)) for lo, hi in owned if lo < saddr + size and hi > saddr]
            if not parts:
                continue
            whole = sum(hi - lo for lo, hi in parts) == size     # by one range, or by the image and the codec together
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
            self.guard_codec(codec, [i for i in changed if i in new], {i: (a, s) for i, a, s in self.sectors()}, owned)
        return new, changed, kept

    def uid(self):
        """The chip's unique ID as hex: a sector copy and an install's marker carry it, so a copy from another radio
        is never taken for this one"""
        if getattr(self, "_uid", None) is None:
            self._uid = self.peek(UID_ADDRS[self.t.key], 12).hex()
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
        for path in ([named] if named else []) + [p for p in kept_files if ours(p)]:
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

    def guard_codec(self, codec, changed, sec, owned):
        """Refuse a plain image that would erase a sector holding the radio's codec, before any erase. The codec's
        descriptor at the end of the codec flash says where every window is (docs/spec/codec-placement.md); a codec
        placed by an earlier release can lie in what is now the application's flash. Moving it takes a build merged
        with the codec, which rfoundry and the web flasher make from a copy read back from the radio first. A window's bytes
        outside owned (the flash the firmware owns) are read back and written again, so they don't count."""
        at = (BOARDS[self.board].get("codec_image_end") or codec[1]) - DESC_LEN
        w = struct.unpack_from("<%dI" % (DESC_LEN // 4), self.read_flash(at // BLOCK * BLOCK, BLOCK), at % BLOCK)
        if w[0] != DESC_MAGIC or w[1] != 1 or not 0 < w[6] <= 5:
            return
        wins = [(w[3], w[4])] + [(w[7 + 3 * i], w[8 + 3 * i]) for i in range(w[6])]
        hit = sorted({i for i in changed for a, n in wins for lo, hi in owned
                      if max(a, sec[i][0], lo) < min(a + n, sum(sec[i]), hi)})
        if hit:
            raise CodecGuardError("sector(s) %s hold the radio's codec (its descriptor at 0x%08X says so), which this build "
                          "would erase: nothing was written. Install with rfoundry flash or the web flasher, which read "
                          "the codec back and move it, or write a build merged with the codec (_codec.bin)"
                          % (", ".join(map(str, hit)), at))

    def draw(self, cmds):
        """Draw commands on the BL2's screen; False when nothing was drawn. The stub finds the screen at its base, so
        while a part behind the BL2 is written the board's own record goes in for the draw and the part's back after.
        A refusal (no BL2 there), an older stub or a command refused end the tries"""
        if not self.screen:
            return False
        moved = self.board is not None and self.base(self.board) != BOARDS[self.board]["boot_end"]
        try:
            if moved:
                self.request(OP_CONFIG, config_record(self.board), retries=0)
            try:
                self.request(OP_DRAW, bytes(cmds), retries=0)
            finally:
                if moved:
                    self.request(OP_CONFIG, self.record, retries=0)
            return True
        except stubtool.StatusError as e:
            if e.status == BADARG:
                self.log("the BL2 refused a draw command: no screen from here on")
            self.screen = False
        except stubtool.DumpError as e:
            self.resync("draw", e)
        return False

    def show_progress(self, done, total):
        """The factory screen, "Updating" and the bar at done of total"""
        start = [] if self.screen_on else [GFX_START, GFX_SCREEN, SCREEN_FACTORY] + gfx_text(0, "Updating")
        self.screen_on = self.draw(start + [GFX_BAR, min(100, done * 100 // max(total, 1))]) or self.screen_on

    def parts(self, board_id, segments, replace=False):
        """The images an install writes, in order, each with its own commit (Part). Behind RadioFoundry's BL2 there
        are two: the BL2, which the radio's own bootloader starts and only its update mode stands in for, then the
        application, which the BL2 starts and stands in for with its loader while it is missing. The BL2 goes first,
        only when the image's differs, so a stop between the two leaves the old application under the new BL2, the
        pairing the stage ABI allows (a BL2 runs every older application; fota_format.h FOTA_STAGE_ABI), and a stop
        anywhere but in the BL2's own sectors leaves the radio a loader to finish with. Otherwise one part, the whole image, with no drawing (its screen code is being rewritten): a board without a
        BL2, a radio that holds none (a first install, or a rerun after a stop in the BL2's sectors), --replace-stage,
        or a stub before CONFIG (which takes no other base)"""
        b = BOARDS[board_id]
        base, fs = b["boot_end"], b.get("bl2")
        whole = [Part("firmware", base, list(b["owned"]), segments, screen=False)]
        if (fs is None or replace or self.version < self.t.config_version
                or not starts_with_stage(board_id, self.peek(base, 8))):
            return whole
        app = base + fs[0]
        head = next((d[base - a:base - a + fs[0]] for a, d in segments if a <= base < a + len(d)), b"")
        if len(head) != fs[0] or sector_of(self.sectors(), app) is None:
            return whole
        out = [Part("BL2", base, [(base, app)], [(base, head)], screen=False)] if self.differs(base, head) else []
        return out + [Part("application", app, [(app, b["owned"][0][1])] + list(b["owned"][1:]),
                           [(max(a, app), d[max(0, app - a):]) for a, d in segments if a + len(d) > app], screen=True)]

    def plan_part(self, board_id, part, backup_dir, kept_files):
        """A part's plan, (new, changed, kept, saved): plan() and the copies of the bytes that are not the firmware's.
        Made once per install and kept across its runs (keep_installing): a later run would read sectors this one left
        erased or half written, so it keeps the first plan's content and asks again only which sectors differ"""
        sec = {i: (a, s) for i, a, s in self.sectors()}
        key = (board_id, part.base, tuple((a, hashlib.sha256(d).digest()) for a, d in part.segments))
        if key in self.planned:
            new, _, kept, saved = self.planned[key]
            return new, [i for i in new if self.differs(sec[i][0], new[i])], kept, saved
        new, changed, kept = self.plan(board_id, part, backup_dir, kept_files)
        for idx in changed:			# refused before the first erase, not halfway through
            self.guard("progmem", sec[idx][0] - self.t.base, sum(sec[idx]) - self.t.base, "erase")
        saved = {}
        for idx in changed:
            if idx in kept:			# bytes that are not ours: a copy first
                if backup_dir is None:
                    raise F4Refusal("sector %d holds bytes that are not the firmware's (the codec): give a backup "
                                  "directory outside any git tree" % idx)
                saved[idx] = self.save_backup(board_id, idx, sec[idx][0], kept[idx], backup_dir)
        self.planned[key] = (new, changed, kept, saved)
        return self.planned[key]

    def write_image(self, board_id, segments, backup_dir=None, progress=None, kept_files=(), replace_stage=False):
        """Install a build: its parts (parts()) one after the other, every one planned first, so a refusal comes
        before anything is erased. An image that would overwrite the BL2 with the application alone is refused first
        (check_bl2). progress(done, total) goes by the bytes programmed, and so does the bar on the BL2's screen.
        Returns (written, unchanged) sectors"""
        check_kept_files(kept_files)
        self.read_state()                       # first, before any step that can fail: an earlier install that stopped
        self.check_board()
        self.need_board(board_id)
        check_bl2(board_id, segments, replace_stage)
        parts = self.parts(board_id, segments, replace_stage)
        plans = [self.plan_part(board_id, p, backup_dir, kept_files) for p in parts]
        if not any(saved for _, _, _, saved in plans) and backup_dir and not self.may_be_incomplete():
            self.clear_marker(board_id, backup_dir)     # a complete radio: a marker left behind names nothing now
        sec = {i: a for i, a, _ in self.sectors()}
        self.done, self.progress = 0, progress
        self.total = sum(len(d) for new, changed, _, _ in plans for i in changed for _, d in blocks_to_program(sec[i], new[i]))
        written = unchanged = 0
        for part, plan in zip(parts, plans):
            w, u = self.write_part(board_id, part, plan, backup_dir)
            written, unchanged = written + w, unchanged + u
        self.planned = {}                       # the next install plans afresh
        return written, unchanged

    def write_part(self, board_id, part, plan, backup_dir):
        """Write one part. Order (the stub's interlock enforces it, with the stub's base at the part's): erase the
        commit sector (the one at the base) first, so the part's starter doesn't take it until the end, and program
        it except its first program unit; erase and program every other changed sector; verify everything by CRC;
        program the first unit, which holds the first word (the commit); verify it. Returns (written, unchanged)."""
        new, changed, _, saved = plan
        self.part = part
        self.configure(board_id)                # the stub's base at the part's, its echo checked
        base, first, u = part.base, self.commit_sector(part.base), self.t.unit
        sec = {i: (a, s) for i, a, s in self.sectors()}
        if not changed:
            # every sector holds the part already: the same build again, or a rerun after a stop that came once the
            # commit word was in. The commit checked as at the end of an install
            if self.differs(base, new[first][:BLOCK]):
                raise F4Error("the commit word did not verify")
            self.log("the radio already holds this build's %s" % part.name)
            if saved:
                self.clear_marker(board_id, backup_dir)
            return 0, len(new)
        order = [first] + [i for i in changed if i != first]
        steps = len(order)
        n = 0
        committing = False
        if not self.link_checked:
            self.check_link()           # nothing erased yet: a link that damages frames stops here
            self.link_checked = True
        if saved:                       # right before the first erase: a link check that failed leaves no marker
            self.write_marker(board_id, backup_dir, saved)
        if part.screen:
            self.show_progress(self.done, self.total)   # the factory screen from the start, the BL2 whole
        self.log("writing the %s: %d sector(s)" % (part.name, steps))
        self.flash_touched = self.run_wrote = True
        try:
            self.erase(first)		# a failure in it leaves the commit sector partly erased: no longer committed either
            self.sector_again("sector %d" % first, lambda: self.program(base + u, new[first][u:]),
                              lambda: (self.erase(first), self.program(base + u, new[first][u:])))
            for n, idx in enumerate(order[1:], 1):
                a, _ = sec[idx]
                self.sector_again("sector %d" % idx, lambda: (self.erase(idx), self.program(a, new[idx])))
            n = steps
            expect = {i: new[i] for i in order}
            expect[first] = b"\xff" * u + new[first][u:]
            bad = [i for i in order if self.differs(sec[i][0], expect[i])]
            if bad:
                raise F4Error("verify before the commit: sector(s) %s differ" % bad)
            committing = True
            try:
                self.program(base, new[first][:u])
            except stubtool.StatusError:
                raise                           # refused: not a lost reply
            except stubtool.DumpError as e:
                # Its reply lost: the word may be in. Written or still erased, the CRC below says which
                self.resync("the commit word", e)
                if self.differs(base, new[first][:BLOCK]):
                    self.program(base, new[first][:u])
            if self.differs(base, new[first][:BLOCK]):
                raise F4Error("the commit word did not verify")
            self.flash_touched = False          # the commit word written and verified: complete again
            if saved:
                self.clear_marker(board_id, backup_dir)
        except (stubtool.DumpError, OSError) as e:
            # From the first erase on, any failure leaves the radio with no application. Said plainly: a bare "cable pulled" or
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
        self.flush_input()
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

    def verify_file(self, data, start=None, mem=MEM_INTERNAL):
        """Block addresses where the flash differs from data (a whole number of 4 KB blocks from start, by default
        the program flash's first address)."""
        start = self.t.base if start is None else start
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

    def dump(self, path, start=None, end=None, progress=None, mem=MEM_INTERNAL):
        if start is None:
            start = self.t.base if mem == MEM_INTERNAL else 0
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


def check_kept_files(paths):
    """Every --kept file is there and readable, before anything is sent or read: a missing one is the user's typo,
    never a sign that the radio may have no firmware"""
    for path in paths or ():
        if not os.path.isfile(path) or not os.access(path, os.R_OK):
            raise F4Refusal("--kept %s: no such file. Nothing was written" % path)


def leave_stub(radio, a, board, log=print):
    """After a refusal that wrote nothing: reset the radio out of the stub, so it starts its firmware as before, and
    say how to leave the stub by hand if the reset did not get through."""
    cmd = "stubtool.py %s --boot reset" % (getattr(a, "port", None) or "PORT")
    try:
        radio.restart_firmware()            # refused unless the radio's commit word reads in (fails closed)
        log("nothing was written; the radio was reset out of the stub and starts its firmware as before")
    except (stubtool.DumpError, OSError) as e:
        log("nothing was written, but the reset out of the stub failed (%s)" % e)
    log("if the radio still runs the stub, leave it with: %s" % cmd)


def run(a, port, reopen, log=print):
    """stubtool.py's branch for the radios in BOARDS: a is its parsed arguments, port the open serial port."""
    board = a.board
    radio = F4Radio(port, log=log, retries=a.retries, reopen=reopen,
                    target=BOARDS[board]["target"] if board in BOARDS else None)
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
        radio.target = BOARDS[board]["target"] if board else radio.target or "stm32f4"   # no board named: as before
        image = open(a.rfoundry_stub, "rb").read() if a.rfoundry_stub else stub_image(radio.target)
        log(describe_stub(image))
        radio.rfoundry_enter(image, radio.t.run, board=board, version=version)
        if board is None and radio.board is not None:
            board = radio.board            # the radio a stub left running was configured for (check_left_board)
    else:
        radio.attach()                     # whether the flash is complete is read from the radio (write_image)
        if board is None and a.write_app:
            # run again as it was: the image names the radio, and the loader left running must serve it
            board = stubtool.image_board(open(a.write_app, "rb").read(), BOARDS)
        if board is not None:
            radio.check_left_board(board)
        board = board or radio.board       # no name: the radio a stub was configured for by an earlier run
    radio.check_board(board)
    radio.configure(board)
    if a.write_app:
        if board is None:
            raise F4Error("which radio? pass --board (%s)" % ", ".join(sorted(BOARDS)))
        try:
            data = stubtool.with_bl2(open(a.write_app, "rb").read(), BOARDS[board].get("bl2"),
                                     stubtool.sibling_install(a.write_app), name=BOARDS[board]["name"], board_id=board,
                                     log=log)
        except stubtool.Refusal:
            leave_stub(radio, a, board, log)   # nothing written: back into the firmware as it was
            raise
        segs = load_segments(a.write_app, board, stubtool.stamp_app(data, getattr(a, "model", None), radio, log))
        t0 = time.monotonic()
        try:
            nw, nk = stubtool.keep_installing(radio, lambda: radio.write_image(
                board, segs, backup_dir=a.backup_dir or os.path.expanduser("~"), kept_files=getattr(a, "kept", None) or (),
                progress=lambda d, t: d * 100 // t % 10 or log("written %d%%" % (d * 100 // t))), log=log)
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
        radio.dump(a.progmem, radio.t.base + lo // BLOCK * BLOCK, radio.t.base + (hi + BLOCK - 1) // BLOCK * BLOCK)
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
        if not a.write_app and a.force:
            radio.reset_chip()             # --force: reset whatever the flash holds
        elif not a.write_app:
            radio.restart_firmware()
        elif not stubtool.restart_after_install(radio, log=log):
            return 0                       # installed and verified; the radio is restarted by hand
        log("reset sent: the bootloader starts the application, if one is committed")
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
        self.fail_once = False              # ... and plugged back in at once (the stub still runs)
        self.read_flips = 0                 # this many READ blocks arrive with a byte changed (their CRC then fails)
        self.badsum = 0                     # this many requests arrive damaged (the stub answers BADSUM)
        self.probes = 0                     # link check frames seen (an op no stub takes)
        self.reads = []                     # (address, blocks) of each READ
        self.on_probe = None                # (attribute, count): damage set once the link check starts
        self.lose = {}                      # {op: [n, ...]}: the reply to that op's nth request (from 1) never comes
        self.seen = {}                      # ... the op's requests so far
        self.jedec = bytes([0xEF, 0x40, 0x18])
        self.spi_report = None              # the external memory's size HELLO reports, when not len(spi)
        self.uid = bytes(range(0x31, 0x3D))   # the chip's unique ID (PEEK at its target's UID_ADDRS)
        # The security registers (version 5): 3 x 256 bytes, status register 2 (QE set, as many chips ship) and the
        # registers each SWRITE erased
        self.sregs = [bytearray((i * 17 + r * 5) & 0xFF for i in range(SREG_LEN)) for r in range(SREG_COUNT)]
        self.sr2 = 0x02
        self.sreg_writes = []
        self.crc_flips = 0
        self.gfx_at = APP_BASE - self.t.base  # where DRAW looks for a BL2 (the board's application base)
        self.draws = []                     # the command bytes of every DRAW drawn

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
        return self.flash, addr - self.t.base

    def w(self, addr):
        o = addr - self.t.base
        return int.from_bytes(self.flash[o:o + 4], "little")

    def app_base(self, rec=None):
        """The configured application base (0 for none): the record's u32, at byte 8 (STM32F4) or 4 (GD32F30x,
        AT32F43x)"""
        rec = self.record if rec is None else rec
        at = 8 if self.t.key == "stm32f4" else 4
        return int.from_bytes(rec[at:at + 4], "big") if rec else 0

    def limits(self):
        """(the end of the writable flash, the external flash's write floor): in the K22F stub's record, else none"""
        if self.t.key == "k22f" and self.record:
            return int.from_bytes(self.record[8:12], "big"), int.from_bytes(self.record[12:16], "big")
        return self.t.base + self.flash_kb * 1024, 0

    def commit(self):
        """(index, addr, size) of the commit sector, the one holding the application base"""
        return sector_of(self.t.sectors(self.flash_kb), self.app_base())

    def base_ok(self, base):
        """CONFIG's application base rule: the STM32F4 stub takes only sector 3; the other stubs any sector start from
        their MIN_APP_BASE (the second 4 KB sector) inside the map"""
        if self.t.key == "stm32f4":
            return base == APP_BASE
        s = sector_of(self.t.sectors(self.flash_kb), base)
        return s is not None and base >= self.t.base + 0x1000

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
            # The GD32F30x stub also takes layout 2: layout 1 and an SPI NAND (8 more bytes)
            nand = self.t.key not in ("stm32f4", "k22f") and len(p) == self.t.rec_len + 8 and p[1:2] == b"\x02"
            ok = ((len(p) == self.t.rec_len and p[1] == REC_LAYOUT) or nand) and p[0] != 0 \
                and self.base_ok(self.app_base(p)) and (self.t.key in ("stm32f4", "k22f") or p[2:4] == b"\0\0")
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
                data, method = (b"", 2) if blank else (blk, 0)
                if not blank and p[5] == 1 and self.t.key not in ("stm32f4", "k22f"):   # the NAND stubs' LZ4 (STUBENG_LZ4)
                    z = stubtool.lz4_encode(blk)
                    if len(z) < BLOCK:
                        data, method = z, 1
                if data and self.read_flips:
                    self.read_flips -= 1
                    data = data[:100] + bytes([data[100] ^ 0x10]) + data[101:]
                self.frame(OK, (zlib.crc32(blk) & 0xFFFFFFFF).to_bytes(4, "big") + bytes([method])
                           + len(data).to_bytes(2, "big") + data)
        elif op == OP_PEEK:
            a, n = int.from_bytes(p[:4], "big"), int.from_bytes(p[4:6], "big")
            if a == UID_ADDRS[self.t.key]:
                return self.frame(OK, self.uid[:n])
            self.frame(OK, bytes(self.flash[a - self.t.base:a - self.t.base + n]))
        elif op == OP_ERASE:
            s = p[0]
            c, base = self.commit()[0], self.app_base()
            sec = self.t.sectors(self.flash_kb)
            if (int.from_bytes(p[1:5], "big") != self.t.magic or s < c or s >= len(sec)
                    or sec[s][1] >= self.limits()[0] or (s != c and self.w(base) != 0xFFFFFFFF)):
                return self.frame(REFUSED)
            _, a, size = sec[s]
            self.flash[a - self.t.base:a - self.t.base + size] = b"\xff" * size
            self.erased.append(s)
            self.frame(OK)
        elif op == OP_PROGRAM:
            a, data = int.from_bytes(p[:4], "big"), p[4:]
            if a % self.t.unit or not data or len(data) % self.t.unit:
                return self.frame(BADARG)	# the engine's prog_unit
            _, ca, cn = self.commit()
            base = self.app_base()
            if a < base or a + len(data) > self.limits()[0] or (a + len(data) > ca + cn and self.w(base) != 0xFFFFFFFF):
                return self.frame(REFUSED)
            o = a - self.t.base
            if self.flash[o:o + len(data)] != b"\xff" * len(data):
                return self.frame(REFUSED)
            self.flash[o:o + len(data)] = data
            self.programs += 1
            self.frame(OK)
        elif op == OP_XERASE:
            a = int.from_bytes(p[:4], "big")
            if int.from_bytes(p[4:8], "big") != self.t.magic or a < self.limits()[1]:
                return self.frame(REFUSED)
            self.spi[a:a + BLOCK] = b"\xff" * BLOCK
            self.spi_erases = getattr(self, "spi_erases", 0) + 1
            self.frame(OK)
        elif op == OP_XPROGRAM:
            a, data = int.from_bytes(p[:4], "big"), p[4:]
            if a < self.limits()[1] or self.spi[a:a + len(data)] != b"\xff" * len(data):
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
        elif op == OP_DRAW:
            at = self.gfx_at + 0x40           # boot_gfx.h BOOT_GFX_OFFSET: the stage's magic, or none
            if not self.record or bytes(self.flash[at:at + 4]) != b"BGF1":
                return self.frame(REFUSED)
            self.draws.append(bytes(p))
            self.frame(OK)
        else:
            self.probes += op == 0x0E
            self.frame(BADOP)


def k22_test_board():
    """A K22F test profile (self_test_k22f, tests/host/k22stub_wire_check.py, site/tests/fixtures.py), id 0xFE: a 512 KB
    part with the codec area at 0x55D00-0x7B800, the last 2 KB kept and an SPI NOR on GPIO pins with a 1 MB floor"""
    return {"name": "K22 test board", "names": ("K22 test board",), "owned": [(0x4000, 0x55D00)],
            "codec": (0x55D00, 0x7B800), "codec_image_end": 0x7B780, "app_end": 0x7F800, "id": 0xFE, "target": "k22f",
            "boot_end": 0x4000, "ram_end": 0x20010000,
            "spi_gpio": {"sck": "PTE5", "mosi": "PTE4", "miso": "PTE6", "cs": "PTA19", "cs_released": True,
                         "floor": 0x100000}, "protect": [floor_region(0x100000)]}


K22_TEST_BOARD = "k22test"


def self_test_k22f(check, quiet, tmp):
    """The K22F target: an image and a codec that share a sector, a kept sector above them, 8-byte program units and an
    SPI flash with a write floor"""
    tb, base = K22_TEST_BOARD, 0x4000
    loader = bytes((i * 7 + 1) & 0xFF for i in range(base))
    last = bytes((i * 3 + 5) & 0xFF for i in range(0x1000))

    def app(n, seed):
        d = bytearray((i * seed + (i >> 9)) & 0xFF for i in range(n))
        d[:4] = (0x2000FEF0).to_bytes(4, "little")
        return bytes(d)

    def fresh(seed=5, **kw):
        f = bytearray((i * seed + 3) & 0xFF for i in range(0x80000))
        f[:base], f[-0x1000:] = loader, last
        fake = FakeF4(f, flash_kb=512, target="k22f", **kw)
        r = F4Radio(fake, log=quiet)
        r.hello()
        return f, fake, r

    def refused(what, job, err=F4Error):
        try:
            job()
            check(False, "k22f: refused: " + what)
        except err as e:
            return e

    BOARDS[tb] = k22_test_board()
    try:
        rec = config_record(tb)
        check(rec.hex() == "fe010101" "00004000" "0007f000" "00100000" "85848613" "00000000", "k22f: record %s" % rec.hex())
        check(board_for("K22 test board") == tb, "k22f: found by the debug link's name")

        # A plain build: sectors 4 (the commit sector, first) to 85, whose upper part is the codec's and is kept
        f, fake, r = fresh()
        check(r.target == "k22f" and r.flash_kb == 512, "k22f: named by its HELLO")
        refused("no write before the board record", lambda: r.write_image(tb, [(base, app(5000, 3))], backup_dir=tmp))
        check(fake.erased == [], "k22f: nothing erased without a record")
        r.configure(tb)
        img = app(300000, 3)
        r.write_image(tb, [(base, img)], backup_dir=tmp)
        fl = fake.flash
        check(fake.erased[0] == 4 and sorted(fake.erased) == list(range(4, 86)), "k22f: sector 4 first, then 5-85 %s" % fake.erased)
        check(bytes(fl[:base]) == loader and bytes(fl[0x55D00:]) == bytes(f[0x55D00:]), "k22f: loader, codec and last sector kept")
        check(bytes(fl[base:0x55D00]) == img.ljust(0x55D00 - base, b"\xff"), "k22f: application in place, old tail erased")
        saved = os.path.join(tmp, r.backup_stem(tb, 85, 0x55000) + ".bin")
        check(any(n.startswith(os.path.basename(saved)[:-4]) for n in os.listdir(tmp)), "k22f: the shared sector saved first")
        fake.erased = []
        nw, _ = r.write_image(tb, [(base, img)], backup_dir=tmp)
        check(nw == 0 and fake.erased == [], "k22f: the same image again writes nothing")
        img2 = img[:100000] + app(1000, 9) + img[101000:]
        r.write_image(tb, [(base, img2)], backup_dir=tmp)
        check(sorted(fake.erased) == [4, 28] and bytes(fake.flash[base:base + len(img2)]) == img2,
              "k22f: only the changed sector and the commit sector %s" % fake.erased)

        # A build merged with the codec ends with the codec's descriptor, below the end of the codec's area
        merged = bytearray(b"\xff" * (0x7B780 - base))
        merged[:len(img)] = img
        merged[0x55D00 - base:0x55D00 - base + 0x11F58] = app(0x11F58, 13)
        desc = struct.pack("<10I", DESC_MAGIC, 1, 1, 0x55D00, 0x11F58, 0, 1, 0x68000, 0x1000, 0).ljust(0x80, b"\0")
        merged[0x7B700 - base:] = desc
        mp = os.path.join(tmp, "k22_codec.bin")
        open(mp, "wb").write(merged)
        segs = load_segments(mp, tb)
        check([(a, len(d)) for a, d in segs] == [(base, len(img)), (0x55D00, 0x7B800 - 0x55D00)], "k22f: merged image split in two")
        fake.erased = []
        r.write_image(tb, segs, backup_dir=tmp)
        check(max(fake.erased) == 123 and bytes(fake.flash[base:0x7B780]) == bytes(merged), "k22f: merged image in place")
        check(bytes(fake.flash[0x7B780:]) == b"\xff" * 0x80 + bytes(f[0x7B800:]), "k22f: above the codec's area untouched")
        full = app(0x55D00 - base, 11)
        r.write_image(tb, [(base, full)], backup_dir=tmp)
        check(bytes(fake.flash[base:0x7B780]) == full + bytes(merged[0x55D00 - base:]),
              "k22f: a plain image beside the codec keeps the codec's part of the shared sector")
        open(mp, "wb").write(merged[:-0x800])
        refused("an image ending inside the codec's area", lambda: load_segments(mp, tb))
        fake.erased = []
        for bad, what in (([(base, bytes(64))], "no stack pointer"), ([(0x2000, app(64, 3))], "the loader"),
                          ([(base, app(0x52000, 3))], "into the codec's area")):
            refused(what, lambda: r.write_image(tb, bad, backup_dir=tmp))
        check(fake.erased == [], "k22f: refused before anything was erased")
        erase = lambda addr: r.request(OP_ERASE, bytes([addr // 0x1000]) + r.t.magic.to_bytes(4, "big"), retries=0)
        refused("the stub erases the kept sector", lambda: erase(0x7F000), stubtool.DumpError)

        # Cut short: the first unit still erased, so the loader finds no application; the next run finishes it
        f, fake, r = fresh(seed=7, fail_after=10)
        r.configure(tb)
        refused("an interrupted write", lambda: r.write_image(tb, [(base, img)], backup_dir=tmp), UncommittedError)
        check(fake.w(base) == 0xFFFFFFFF and bytes(fake.flash[:base]) == loader, "k22f: interrupted: not committed")
        fake.fail_after = None
        r.write_image(tb, [(base, img)], backup_dir=tmp)
        check(bytes(fake.flash[base:base + len(img)]) == img and bytes(fake.flash[0x55D00:]) == bytes(f[0x55D00:]),
              "k22f: the second run completes the install and keeps the codec's bytes")

        # The SPI flash: the first megabyte is the radio's own
        spi = bytes((i * 13 + (i >> 12)) & 0xFF for i in range(0x200000))
        f, fake, r = fresh(spi=bytearray(spi))
        r.configure(tb)
        path = os.path.join(tmp, "k22_spi.bin")
        r.dump(path, 0, mem=MEM_SPI)
        check(open(path, "rb").read() == spi, "k22f: SPI flash dump")
        new = bytearray(spi)
        new[0x3000:0x3010] = bytes(16)
        check(r.spi_write(bytes(new), 0)[0] == 0 and bytes(fake.spi) == spi, "k22f: SPI: the radio's own data left as it is")
        refused("an SPI erase below the floor", lambda: r.spi_erase(0x3000))
        upper = bytearray(spi[0x100000:])
        upper[0x11000:0x11020] = bytes(32)
        nw, nk = r.spi_write(bytes(upper), 0x100000)
        check((nw, nk) == (1, 255) and bytes(fake.spi[0x100000:]) == bytes(upper), "k22f: SPI: one sector above the floor")
        refused("the stub erases below the floor", lambda: r.request(
            OP_XERASE, (0xF000).to_bytes(4, "big") + r.t.magic.to_bytes(4, "big"), retries=0), stubtool.DumpError)

        # Entered from a running RadioFoundry: each target's image only on its own span
        image = stub_image("k22f")
        run = TARGETS["k22f"].run
        check(stub_stack_top(image) == run + 0x10000, "k22f: the embedded stub's stack top is SRAM_L's end")
        for img_, span, target, ok in ((image, run, "k22f", True), (stub_image(), run, "k22f", False),
                                       (image, 0x20000000, "k22f", False), (image, 0x20000000, "stm32f4", False)):
            rfoundry = stubtool.FakeRFoundry((span, 8192))
            r = F4Radio(rfoundry, log=quiet, target=target)
            r.attach = r.configure = lambda *a: None
            try:
                r.rfoundry_enter(img_, span, board=tb)
            except stubtool.DumpError:
                pass
            check(rfoundry.entered == ok and (ok or rfoundry.total is None),
                  "k22f: %s span 0x%X %s" % (target, span, "entered" if ok else "refused before BEGIN"))
    finally:
        BOARDS.pop(tb, None)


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

    def with_stage(bid, img):
        """img with a BL2's first bytes and a reset vector inside the stage, where the board has one"""
        fs = BOARDS[bid].get("bl2")
        if fs is None:
            return img
        b = bytearray(img)
        b[:len(fs[1])] = fs[1]
        b[4:8] = (BOARDS[bid]["boot_end"] + 0x101).to_bytes(4, "little")
        b[fs[0]:fs[0] + 4] = (0x20001000).to_bytes(4, "little")	# the application's stack pointer behind the stage
        return bytes(b)

    def app(n, seed):
        d = bytearray((i * seed + (i >> 9)) & 0xFF for i in range(n))
        d[:4] = (0x2001FFFC).to_bytes(4, "little")
        return bytes(d)

    import shutil
    import tempfile
    tmpdir = tempfile.TemporaryDirectory(prefix="rfoundry-f4stub-")
    tmp = tmpdir.name

    self_test_k22f(check, quiet, tmp)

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
    check(not r.planned, "dm1701: a committed install leaves no plan for the next one")
    fake.erased = []
    nw, nk = r.write_image("dm1701", segs, backup_dir=tmp)
    check(nw == 0 and nk == 7 and fake.erased == [], "dm1701: the same image again writes nothing")
    check(fake.draws == [], "draw: a board without a BL2 draws nothing")
    old = F4Radio(FakeF4(fake.flash, version=VERSION), log=quiet)
    old.hello()
    old.configure("dm1701")
    old.port.handle_op = (lambda h: lambda op, p: old.port.frame(BADOP) if op == OP_DRAW else h(op, p))(old.port.handle_op)
    old.show_progress(1, 2)
    check(not old.screen, "draw: a stub without DRAW (an older one) ends the tries")
    r.write_image("dm1701", segs, backup_dir=tmp)      # the plain build back, for the tests below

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
                      ([(APP_BASE, (0x20026408).to_bytes(4, "little") + app(5000, 3)[4:])], "stack past the SRAM"),
                      ([(0x08004000, app(64, 3))], "bootloader")):
        try:
            r.write_image("dm1701", bad, backup_dir=tmp)
            check(False, "refused: " + what)
        except F4Error:
            check(fake.erased == [], "refused before erasing: " + what)
    # A board with a BL2: the install image goes, the application alone over the stage is refused
    stage_boards = [b for b in BOARDS if BOARDS[b].get("bl2")]
    check(stage_boards, "some board has a BL2 (the check below runs)")
    for bid in stage_boards:
        size, sig = BOARDS[bid]["bl2"]
        base = BOARDS[bid]["boot_end"]
        stage = bytearray(sig + (base + 0x101).to_bytes(4, "little")) + b"\xff" * (size - 8)
        body = (0x20000800).to_bytes(4, "little") + (base + size + 0x201).to_bytes(4, "little") + b"\x00" * 56
        try:
            check_bl2(bid, [(base, bytes(stage) + body)])
            check(True, "%s: the install image is taken" % bid)
        except F4Error as e:
            check(False, "%s: the install image is taken (%s)" % (bid, e))
        try:
            check_bl2(bid, [(base, body)])
            check(False, "%s: the application alone over the BL2 is refused" % bid)
        except F4Error as e:
            check("_install.bin" in str(e), "%s: the refusal names the install image (%s)" % (bid, e))
        check_bl2(bid, [(base, body)], replace=True)
        quiet = lambda m: None
        inst = bytes(stage) + body
        check(stubtool.with_bl2(inst, (size, sig), log=quiet) == inst, "%s: an install image goes as it is" % bid)
        check(stubtool.with_bl2(body, (size, sig), install=inst, log=quiet) == inst,
              "%s: the application alone: the install image next to it that holds it is taken" % bid)
        for other in (None, inst + b"\x00"):
            try:
                stubtool.with_bl2(body, (size, sig), install=other, log=quiet)
                check(False, "%s: the application alone without its install image is refused" % bid)
            except stubtool.Refusal as e:
                check("_install.bin" in str(e), "%s: refused, naming the install image (%s)" % (bid, e))
    check(BOARDS["dm1701"].get("bl2") is None, "dm1701: no BL2, nothing to check")
    check_bl2("dm1701", [(APP_BASE, app(5000, 3))])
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

    # The port's device gone mid-install: pyserial's flush then raises termios.error, which is no OSError. The port is
    # opened again all the same and the install carries on
    gone_error = type("error", (Exception,), {"__module__": "termios"})

    class Unplugged(FakeF4):
        gone = False

        def reset_input_buffer(self):
            if self.gone:
                raise gone_error(6, "Device not configured")
            super().reset_input_buffer()

        def write(self, b):
            if self.gone:
                raise OSError("device disconnected")
            try:
                return super().write(b)
            except OSError:
                self.gone = True
                raise

    fake = Unplugged(stock(7), fail_after=10)
    fake.fail_once = True

    def plugged_in():
        fake.gone = False
        return fake
    r = F4Radio(fake, log=quiet, reopen=plugged_in)
    r.hello()
    r.configure("dm1701")
    try:
        stubtool.keep_installing(r, lambda: r.write_image("dm1701", segs, backup_dir=tmp), log=quiet)
        check(fake.w(APP_BASE) != 0xFFFFFFFF, "the port's device gone and back mid-install: carried on and committed")
    except Exception as e:
        check(False, "the port's device gone and back mid-install: %r" % e)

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
    # host side and the attach route (stubtool pick_route), and the loader's own reply names the radio
    import types

    def route_args(**k):
        return types.SimpleNamespace(**dict({"board": None, "rfoundry_enter": True, "attach": False}, **k))
    fake = FakeF4(stock(7))
    fake.record = config_record("dm1701")
    a = route_args()
    stubtool.pick_route(stubtool.Radio(fake, log=quiet), a, log=quiet)
    check(a.f4_stub and a.attach and not a.rfoundry_enter and a.board is None,
          "a rerun with no --board, RadioFoundry silent: the STM32 loader left running is attached to")
    a = route_args(rfoundry_enter=False, attach=True)
    stubtool.pick_route(stubtool.Radio(fake, log=quiet), a, log=quiet)
    check(a.f4_stub and a.attach, "--attach with no --board: the same")
    r = F4Radio(fake, log=quiet)
    r.rfoundry_enter(stub_image(), RUN_ADDR, board=None, version=(False, None))
    check(r.board == "dm1701" and not r.flash_touched, "a rerun with no --board: taken over, the radio from the loader's reply")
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
          and any("stubtool.py /dev/ttyACM0 --boot reset" in x for x in lines),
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
    # A loader left running for another radio, as pick_route hands it over (--attach): refused before CONFIG or an erase,
    # whether --board or the image names the radio
    named = os.path.join(tmp, "run_named.bin")
    open(named, "wb").write(app(200000, 9)[:-64] + b"\0RadioFoundry\0DM-1701\0".ljust(64, b"\0"))
    for what, kw in (("--board", {}), ("the image", {"board": None, "write_app": named})):
        fake = FakeF4(stock(24))
        fake.record = config_record("md380")
        try:
            run(run_args(**kw), fake, None, log=quiet)
            check(False, "run: a loader serving another radio than %s names: refused" % what)
        except F4Refusal as e:
            check("serves the" in str(e) and fake.configs == 0 and fake.erased == [] and fake.resets == 0
                  and fake.record == config_record("md380"), "run: a loader serving another radio than %s names: refused, "
                  "nothing sent (%s)" % (what, e))
    for other in ("gd32f30x", "at32f43x"):      # and one for another chip: at once, not as a port that went away
        fake = FakeF4(stock(24), target=other)
        t0 = time.monotonic()
        try:
            run(run_args(), fake, lambda: fake, log=quiet)
            check(False, "run: a loader for another chip: refused")
        except F4Refusal as e:
            check(TARGETS[other].label in str(e) and "Nothing was" in str(e) and "ower-cycle" not in str(e)
                  and time.monotonic() - t0 < 2 and fake.configs == 0 and fake.erased == [] and fake.resets == 0,
                  "run: a loader for another chip: refused at once, said (%s)" % e)
        except F4Error as e:
            check(False, "run: a loader for another chip: refused as such (%.1f s: %s)" % (time.monotonic() - t0, e))
    fake = FakeF4(stock(24))            # an unconfigured loader names no radio: the image does
    check(run(run_args(board=None, write_app=named), fake, None, log=quiet) == 0 and fake.record == config_record("dm1701"),
          "run: an unconfigured loader and no --board: the image names the radio")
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
        # A marker left behind on a complete radio (update mode finished that install): an install that saves no copy,
        # even one that changes sectors, removes it, so a later stop never takes the old copy by it
        r.write_marker("shared", tmp, {6: saved})
        one_byte = [(segs2[0][0], segs2[0][1][:0x100] + bytes([segs2[0][1][0x100] ^ 1]) + segs2[0][1][0x101:])] + segs2[1:]
        fake.fail_after, fake.fail_once = fake.programs + 3, False
        r.reconnect = lambda: (_ for _ in ()).throw(OSError("no port"))
        try:
            stubtool.keep_installing(r, lambda: r.write_image("shared", one_byte, backup_dir=tmp), log=quiet)
            check(False, "shared, a stale marker: the cut install raises")
        except stubtool.UncommittedError:
            pass
        fake.fail_after = None
        check(not os.path.exists(r.marker_path("shared", tmp)),
              "shared: an install that saves no copy removes a stale marker before it erases, so a stop never takes it")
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
        check(fake.cut == 1 and nw == 0 and not r.may_be_incomplete() and not r.planned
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
        def serial_for_url(path, baud, timeout, write_timeout):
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

    # The GD32F30x and AT32F43x stubs (stub/gd32f30x, stub/at32f43x): their numbers match the
    # headers, the embedded image is that target's, and an install on a board of that target commits the sector at the
    # board's application base. The board: any registry board whose platform builds that stub (none: these checks are
    # skipped)
    for gkey, gpfx, gsector, other, gfile in (("gd32f30x", "GD32", GD32_SECTOR, "at32f43x", "gd32stub"),
                                              ("at32f43x", "AT32", AT32_SECTOR, "gd32f30x", "at32stub")):
        gt = TARGETS[gkey]
        if hdr_src is not None:
            try:
                gd_src = open(os.path.join(root, gt.stub_dir, gfile + "_header.h")).read() + open(
                    os.path.join(root, gt.stub_dir, gfile + ".h")).read()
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
            gsize = max(0x100000, -(-(end - FLASH_BASE) // 0x100000) * 0x100000)	# 1 MB, or the board's flash
            gkb = gsize // 1024
            gboot = bytes((i * 11 + 5) & 0xFF for i in range(base - FLASH_BASE))
            above = bytes((i * 13 + 1) & 0xFF for i in range(gsize - (end - FLASH_BASE)))

            def gstock():
                g = bytearray((i * 3 + 7) & 0xFF for i in range(gsize))
                g[:len(gboot)] = gboot
                g[end - FLASH_BASE:] = above
                return g

            gf = FakeF4(gstock(), flash_kb=gkb, target=gt.key)
            r = F4Radio(gf, log=quiet)
            r.hello()
            check(r.target == gt.key and r.version == gt.version and r.board is None,
                  "%s: the %s stub answers, unconfigured" % (gb, gt.label))
            r.configure(gb)
            check(r.board == gb and r.app_base == base and r.record == record(B), "%s: configured, echo checked" % gb)
            if B.get("bl2"):
                try:
                    r.write_image(gb, [(base, app(300000, 3))], backup_dir=tmp)
                    check(False, "%s: the application alone over the BL2 is refused" % gb)
                except F4Error:
                    check(gf.erased == [], "%s: the application alone refused before any erase" % gb)
            image = with_stage(gb, app(300000, 3))
            nw, nk = r.write_image(gb, [(base, image)], backup_dir=tmp)
            first = sector_of(gt.sectors(gkb), base)[0]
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
            fs = B.get("bl2")
            if fs:
                # The same stage on the radio: the application alone is written, its first word the commit, so an
                # install cut short leaves the stage whole (it starts its loader) and the next run finishes it
                size = fs[0]

                def over_stage(seed):
                    return image[:size] + with_stage(gb, app(250000, seed))[size:]
                appsec = sector_of(gt.sectors(gkb), base + size)[0]
                image2 = over_stage(5)
                gf.erased, gf.draws, gf.gfx_at = [], [], o
                gf.flash[o + 0x40:o + 0x44] = b"BGF1"     # the fake draws while the stage's magic is in flash
                image = bytes(gf.flash[o:o + size]) + image[size:]
                image2 = over_stage(5)
                r.screen, r.screen_on = True, False
                steps = []
                r.write_image(gb, [(base, image2)], backup_dir=tmp, progress=lambda d, t: steps.append((d, t)))
                check(gf.erased and gf.erased[0] == appsec and min(gf.erased) == appsec,
                      "%s: the stage kept, the application's sector %d erased first (%s)" % (gb, appsec, gf.erased[:3]))
                check(bytes(gf.flash[o:o + len(image2)]) == image2, "%s: the new application behind the stage" % gb)
                bars = [d[-1] for d in gf.draws]
                check(gf.draws and gf.draws[0][:3] == bytes([GFX_START, GFX_SCREEN, SCREEN_FACTORY]) and
                      all(d[-2] == GFX_BAR for d in gf.draws) and bars == sorted(set(bars)) and bars[-1] == 100,
                      "%s: the updating screen, then the bar by the percent, 0 to 100 (%s)" % (gb, bars))
                check(steps and steps[-1][0] == steps[-1][1] and [d for d, _ in steps] == sorted(d for d, _ in steps)
                      and len({d * 100 // t for d, t in steps}) == len(steps),
                      "%s: progress by the bytes programmed, not by the sector (%d steps)" % (gb, len(steps)))
                # A new BL2 alone: only the BL2's own sectors
                stage2 = bytearray(image[:size])
                stage2[0x100:0x104] = b"NEW2"
                image4 = bytes(stage2) + image2[size:]
                gf.erased, gf.draws = [], []
                r.write_image(gb, [(base, image4)], backup_dir=tmp)
                stage_secs = {i for i, a, _ in gt.sectors(gkb) if base <= a < base + size}
                check(gf.erased and set(gf.erased) <= stage_secs and gf.erased[0] == sector_of(gt.sectors(gkb), base)[0],
                      "%s: a new BL2 alone rewrites the BL2's sectors (%s)" % (gb, gf.erased))
                check(bytes(gf.flash[o:o + len(image4)]) == image4 and r.committed(gb), "%s: the new BL2 in, committed" % gb)
                image5 = image[:size] + over_stage(6)[size:]
                gf.erased = []
                r.write_image(gb, [(base, image5)], backup_dir=tmp)
                last_stage = max(n for n, i in enumerate(gf.erased) if i in stage_secs)
                check(last_stage < len(gf.erased) - 1 and all(i in stage_secs for i in gf.erased[:last_stage + 1]) and
                      all(i not in stage_secs for i in gf.erased[last_stage + 1:]),
                      "%s: both changed: the BL2's sectors first, the application's after (%s)" % (gb, gf.erased))
                check(bytes(gf.flash[o:o + len(image5)]) == image5 and r.committed(gb), "%s: both in, committed" % gb)
                # A stop between the two: the new BL2 committed over the old application, still committed (the pairing
                # the stage ABI allows), and the rerun writes the application alone
                image7 = bytes(stage2) + over_stage(7)[size:]
                real7 = gf.handle_op

                def cut_after_bl2(op, p):
                    real7(op, p)
                    if op == OP_PROGRAM and int.from_bytes(p[:4], "big") == base:
                        gf.fail_after, gf.fail_once = gf.programs, False
                gf.handle_op = cut_after_bl2
                try:
                    r.write_image(gb, [(base, image7)], backup_dir=tmp)
                    check(False, "%s: a stop after the BL2's commit fails the install" % gb)
                except (OSError, F4Error, stubtool.DumpError):
                    pass
                gf.handle_op, gf.fail_after = real7, None
                check(bytes(gf.flash[o:o + size]) == bytes(stage2) and bytes(gf.flash[o + size:o + len(image5)]) ==
                      image5[size:] and r.committed(gb),
                      "%s: a stop between the parts: the new BL2 over the old application, both committed" % gb)
                gf.erased = []
                r.write_image(gb, [(base, image7)], backup_dir=tmp)
                check(gf.erased and not set(gf.erased) & stage_secs and bytes(gf.flash[o:o + len(image7)]) == image7
                      and r.committed(gb), "%s: the rerun writes the application alone (%s)" % (gb, gf.erased[:3]))
                # Cut short in the BL2's sectors: no BL2 on the radio, so the rerun writes the image whole
                image6 = bytes(stage2) + image5[size:]
                gf.fail_after = gf.programs + 1
                try:
                    r.write_image(gb, [(base, image6)], backup_dir=tmp)
                    check(False, "%s: a pulled cable fails the install" % gb)
                except (OSError, F4Error, stubtool.DumpError):
                    pass
                gf.fail_after = None
                check(not r.committed(gb), "%s: cut short in the BL2: not committed" % gb)
                r.write_image(gb, [(base, image6)], backup_dir=tmp)
                check(bytes(gf.flash[o:o + len(image6)]) == image6 and r.committed(gb),
                      "%s: the rerun after a stop in the BL2 commits it" % gb)
                gf.draws = []
                r.write_image(gb, [(base, image)], backup_dir=tmp)  # the first stage back, for the tests below
                image3 = over_stage(7)
                gf.fail_after = gf.programs + 3
                try:
                    r.write_image(gb, [(base, image3)], backup_dir=tmp)
                    check(False, "%s: a pulled cable fails the install" % gb)
                except (OSError, F4Error, stubtool.DumpError):
                    pass
                gf.fail_after = None
                check(bytes(gf.flash[o:o + size]) == image[:size] and gf.w(base + size) == 0xFFFFFFFF,
                      "%s: cut short: the stage whole, the application not committed" % gb)
                fresh = F4Radio(gf, log=quiet)     # the next run: it knows nothing of the kept stage
                fresh.hello()
                check(not fresh.committed(gb), "%s: cut short: a new run doesn't take the stage for the firmware" % gb)
                r.write_image(gb, [(base, image3)], backup_dir=tmp)
                check(r.committed(gb) and bytes(gf.flash[o:o + len(image3)]) == image3,
                      "%s: the next run commits the application" % gb)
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
            gf = FakeF4(gstock(), flash_kb=gkb, target=gt.key, fail_after=3)
            r = F4Radio(gf, log=quiet)
            r.hello()
            r.configure(gb)
            try:
                r.write_image(gb, [(base, with_stage(gb, app(200000, 9)))], backup_dir=tmp)
                check(False, "%s: a pulled cable fails the install" % gb)
            except (OSError, F4Error, stubtool.DumpError):
                pass
            check(gf.w(base) == 0xFFFFFFFF, "%s: interrupted: the application is not committed" % gb)
            gf.fail_after = None            # the cable back in
            check(r.may_be_incomplete() and not r.committed(gb), "%s: interrupted: committed() says so" % gb)
            ns = lambda **kw: argparse.Namespace(**dict(dict(
                board=gb, retries=0, rfoundry_enter=False, write_app=None, peek=None, verify_progmem=None,
                progmem=None, q128=None, verify_q128=None, write_q128=None, secreg=None, write_secreg=None,
                boot="reset", force=False, backup_dir=tmp), **kw))
            try:
                run(ns(), gf, None, log=quiet)
                check(False, "%s: --boot reset refused while the application is not committed" % gb)
            except stubtool.Refusal as e:
                check(gf.resets == 0 and "no complete firmware" in str(e),
                      "%s: --boot reset refused while the application is not committed" % gb)
            run(ns(force=True), gf, None, log=quiet)
            check(gf.resets == 1, "%s: --force resets anyway" % gb)
            r.write_image(gb, [(base, with_stage(gb, app(200000, 9)))], backup_dir=tmp)
            check(r.committed(gb), "%s: a second run commits the application" % gb)
            run(ns(), gf, None, log=quiet)
            check(gf.resets == 2, "%s: --boot reset once committed" % gb)
            # the bootloader's sectors: the protect list refuses them before the stub sees the request
            gf = FakeF4(gstock(), flash_kb=gkb, target=gt.key)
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
            r = F4Radio(FakeF4(gstock(), flash_kb=gkb, target=gt.key), log=quiet, target="stm32f4")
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
