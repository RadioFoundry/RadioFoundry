#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The board registry: one place for every fact about a radio that isn't the build itself (issue #106).

Sources, each fact in one of them:
  boards/<id>/board.toml        identity, status, build options, CI extras, flashing family, stub profile, codec route,
                                site data
  platform/<p>/platform.toml    toolchain, CPU, CI group, platform stubs, flash base and sector geometries, codec symbols
  boards/<id>/board.mk          PLATFORM, APP_BASE, LDSCRIPT, BOOT_*, BOARD_DIRS, read through make (print-vars), so
                                the board's and the platform's config.mk and their conditionals count; the build reads
                                no TOML
  boards/<id>/*.ld              the application region (MEMORY FLASH of memory.ld) and the codec symbols (__codec_*)
  boards/<id>/*.c               the board_t .name values (the names the debug link reports) and hal_flash_map_t
                                (where the codeplug lives in data flash)
  boards/<id>/pins.h            the pins a stub needs: the power latch and key it holds (HR_C7000), the SPI flash's
                                pins and the chip selects it keeps high (STM32F4)

Derived rather than typed: the flashing link from the family, the CPU from the platform, the protected range (flash
base to the application), the erasable sectors (the platform geometry from the application up), the stub's NAND flag
(the board's drivers), its pins (pins.h), and on the STM32F4 the crystal (HSE_VALUE) and the bootloader's end (APP_BASE)
for the stub's board record.

    tools/boards.py list [--platform P[,Q]] [--toolchain T[,U]] [--release stable|testing] [--comma]   board ids (an
                                                  unknown platform or toolchain is an error, so a typo never selects
                                                  no board)
    tools/boards.py platform P [key.path]        one platform value
    tools/boards.py get <id> [key.path]          one value (a list: one item per line), for shell scripts
    tools/boards.py json [--for rfoundry|site|build] [--out FILE | --check FILE]   the merged, derived view; --for
                                                  build is the stable view for tools that build from a checkout
    tools/boards.py check                         registry consistency
    tools/boards.py docs [--check] [--floor REF]  the docs blocks generated from the registry (tools/registry_docs.py);
                                                  --floor: fail when a radio reads lower than the README at REF
    tools/boards.py self-test                     the loader's own tests, on fixtures

Needs Python 3.11 or later (tomllib). Scripts find one with tools/rfoundry_python.sh. The tools that flash radios read the
generated view (tools/rfoundry/rfoundry/registry.json), so they run on any Python 3 and inside the rfoundry executable.
"""
import argparse
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen_webctl_assets  # noqa: E402
import registry_docs  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

LEVELS = ("bring-up", "testing", "supported")
RELEASES = ("stable", "testing")
KINDS = ("handheld", "mobile")
# [hardware] clock rtc: a real-time clock that keeps time through power-off (a backup supply), one that keeps it only
# while the radio has power, none, or not known yet
CLOCKS = ("backed", "unbacked", "none", "unknown")
# The flashing routes, named by protocol (rfoundry cli.py, site/static/js/flasher): the cable they need, and the
# board.toml keys a board on the route must have
# web: the web flasher's backend for the family (site/static/js/flasher/backends.js); update_mode: the protocol of the
# radio's own update mode, which the page writes through when nothing else answers or its boot ROM load fails (iap.js,
# bfloader.js), or None. A board on such a family walks the user into it with flash.bootloader steps
FAMILIES = {
    "usb-dfu": {"link": "usb", "needs": ("flash.dfu",), "web": "anyroad-dfu", "update_mode": None},	# a USB DFU
    # bootloader with a per-model XOR key
    "serial-loader": {"link": "serial-cable", "needs": ("flash.bootloader.id", "flash.bootloader.keys"),
                      "web": "c7000-stub", "update_mode": "baofeng"},	# a serial bootloader started by a key
    # combination, speaking its own file format (tools/serial_loader.py)
    "serial-iap": {"link": "serial-cable", "needs": (), "web": "c7000-stub", "update_mode": "iap"},	# a vendor IAP
    # loader on the cable, through the RAM stub
    "anytone-update": {"link": "usb", "needs": (), "web": "anytone-update", "update_mode": "anytone"},	# the vendor
    # update mode on the radio's own USB serial port, which writes the image itself
    # (tools/rfoundry/rfoundry/anytone.py)
    "boot-rom": {"link": "serial-cable", "needs": (), "web": "c7000-stub", "update_mode": None},	# no vendor loader:
    # the SoC's boot ROM serial window on the cable at every power-on, through the RAM stub
    # a vendor protocol on two USB bulk endpoints: the stock firmware's command session (read only here) and the
    # bootloader's YMODEM-like update (rfoundry/usbymodem.py). No web backend yet
    "usb-ymodem": {"link": "usb", "needs": ("flash.ymodem",), "web": None, "update_mode": "ymodem"},
}
# [flash.stub] stock_console: the debug console a stock firmware answers on the cable, by protocol (the web flasher
# loads the stub through it before RadioFoundry is installed: site/static/js/flasher/usmart.js)
STOCK_CONSOLES = ("usmart",)
CODEC_TOOLS = ("codec_extract", "hrc7000_codec")
# [flash.original_version] read: how the installers read the original firmware's version (rfoundry/origversion.py,
# site/static/js/flasher/origversion.js)
ORIGINAL_VERSION_READS = ("dfu-info",)
RFOUNDRY_JSON = "tools/rfoundry/rfoundry/registry.json"	# the flashing tools' view, generated and committed
# hal_flash_map_t fields (hal/hal_flash.h). The site reads the open-firmware image's data flash address, the end of the
# room for it and the DMR ID database, and the TFTP staging area (the codeplug editor); the check reads every area, to
# keep a stub write test out of them. Satellite map expressions are checked conservatively for the feature-on layout.
# The open-firmware flash image follows the EEPROM image at a fixed offset
# (docs/spec/cps-fast.md)
FLASH_MAP_FIELDS = ("settings_addr", "settings_size", "journal_addr", "openfw_eeprom", "openfw_flash", "openfw_end",
                    "calibration_addr", "calibration_size", "native_addr", "native_size", "staging_addr", "staging_size",
                    "satellite_addr", "satellite_size")
OPENFW_FLASH_OFFSET = 0x20000
# The DMR ID database's room (core/codeplug/dmr_iddb.c, docs/spec/iddb-compact.md 2): area 1, 256 KB at this offset in
# the open-firmware flash image, then area 2 from its offset up to openfw_end. A board's room is at least half its data
# memory, or 16 MB when that's more (IDDB_ROOM_CAP), unless board.toml iddb_small says why not
IDDB_AREA1_OFF, IDDB_AREA1_SIZE, IDDB_AREA2_OFF = 0x30000, 0x40000, 0xB8000
IDDB_ROOM_CAP = 16 << 20
APP_SLOT = "app+slot"		# [flash] sectors: one sector for the application, one for the codec slot (no geometry)
NAND_DRIVER = "drivers/flash/spi_nand"	# in BOARD_DIRS: the board's data memory is SPI NAND (the stub's nand flag)
# The memories a [[flash.protect]] entry names, and what an offset in each means: progmem, the MCU's program flash from
# the platform's flash_base; data, the SPI NOR data flash from 0; nand, the SPI NAND's main area from 0 (2 KB pages
# without their spare bytes, block after block, as the stub tools read it); secreg, the SPI NOR flash's security
# registers, 256 bytes each from register 1 at 0 (stub/f4stub.py's backup file)
PROTECT_MEMS = {"progmem": "program flash", "data": "data flash", "nand": "NAND", "secreg": "security registers"}
SECREG_LEN, SECREG_COUNT = 256, 3
PROGMEM_SECTOR = 0x1000		# the erase sector of a program flash without a platform geometry (an SPI NOR chip)
DATA_SECTOR = 0x1000		# an SPI NOR data flash's smallest erase (sector erase 0x20)
STUB_WRITE_TEST = 0x4000	# [flash.stub] write_test: the data flash bytes stubtool --write-test erases and programs
NO_PIN = 255			# the universal stub's "no pin"
# board.mk values the registry reads, through make (conditionals and config.mk included)
MAKE_VARS = ("PLATFORM", "APP_BASE", "LDSCRIPT", "BOOT_STAGE", "BOOT_SIZE", "BOOT_SIGNATURE", "BOARD_DIRS",
             "BUILD_OPTIONS", "BOARD_UNSUPPORTED", "BOARD_NOT_WRITTEN", "BOARD_DEFAULT_OFF", "HSE_VALUE", "MCU_DEFS",
             "BOARD_T_NAME", "CORE_BASE_DIRS")
# The frame buffer core/ui/gfx.h builds when a board's MCU_DEFS don't size it (RGB565, 160x128, at most 160 rows)
GFX_DEFAULTS = {"GFX_FB_BYTES": 160 * 128 * 2, "GFX_MAX_ROWS": 160, "GFX_INDEXED": 0, "GFX_FB_SAFE_AREA": 0}
# The [flash.stub] id every stub keeps for its tools' test profiles (stub/f4stub.py test_board()), so a test record
# never names a real board
STUB_TEST_ID = 0xFE
# The pins.h names the STM32F4 stub's board record reads: the SPI flash's clock, data and chip select (stub-stm32f4.md 5.2)
F4_SPI_PINS = ("PIN_FLASH_SCK", "PIN_FLASH_MISO", "PIN_FLASH_MOSI", "PIN_FLASH_CS")


class RegistryError(Exception):
    pass


def _tomllib():
    try:
        import tomllib
    except ImportError:
        raise RegistryError("tools/boards.py needs Python 3.11 or later (tomllib); this is %d.%d. Run it with "
                            "$(tools/rfoundry_python.sh) or set RFOUNDRY_PYTHON" % sys.version_info[:2])
    return tomllib


# ---------------------------------------------------------------------------------------------------------------
# schema: every key a board.toml or platform.toml may have. A table is {key: (spec, required)}; ("list", spec) is a
# list of spec; ("map", spec) a table with free keys; a tuple of values an enumeration (strings)

def _opt(spec):
    return (spec, False)


def _req(spec):
    return (spec, True)


STR_LIST = ("list", str)
# The HIL pass limits a board can override ([hil.limits]): name -> the check that reads it
HIL_LIMITS = {
    "dmr_tx_ramp_ms": "a DMR TX burst's key-up and key-down ramps, each (tools/bench/dmr_bench.py check_tx)",
    "beep_lead_pops": "pops ahead of a beep's first tone allowed in each beep, the amplifier's own turn-on "
                      "(tests/hil/test_speaker.py test_speaker_beeps)",
    "beep_dropouts": "tone dropouts allowed in one run of tests/hil/test_speaker.py test_speaker_beeps",
    "fm_squelch_tail_ms": "the noise heard after an FM carrier ends, until the squelch closes (tests/hil/test_speaker.py "
                          "test_fm_rx_speaker)",
    "dmr_bad_lc_joins": "calls joined late that open when every embedded LC fails its checksum: 1, or 0 on a DMR chip "
                        "that gives no voice for them (tests/hil/test_dmr_rx.py test_dmr_rx_bad_embedded_lc)",
}
HIL_LIMIT = {"value": _req(float), "reason": _req(str)}
RANGE = ("list", int)

BOARD_SCHEMA = {
    "id": _req(str),
    "name": _req(str),
    "maker": _req(str),
    "model": _req(str),
    "also": _req(STR_LIST),
    "kind": _req(KINDS),
    "order": _req(int),		# where the radio appears in the site's lists; the lowest is the home page's radio
    "aprs_tocall": _req(str),	# the APRS tocall's sixth character, APRDF? (docs/spec/aprs.md 4.2): 1-9, A-Z, unique
    "part_of": _opt(str),
    # other bodies the same board ships in that look too different to share its picture: each is its own card on the
    # site, drawn in site/static/img/radios/src/<id>-<look id>.svg (the site build refuses a missing one), and links to
    # the board's page. name is one of also;
    # also lists the radios in that body (each one of the board's also too); model: the text an installer stamps in the
    # image for a radio in that body (docs/spec/image-stamp.md), the board's own model being the default look's
    "looks": _opt(("list", {"id": _req(str), "name": _req(str), "also": _opt(STR_LIST), "model": _opt(str)})),
    # the radio finds its own model when the image stamp is blank (board_t.model_found): an installer that nothing
    # settles a model for writes the stamp blank instead of the default look's model
    "detects_model": _opt(bool),
    # this board is the image of one hardware variant of another board's radio: one radio to the reader, so only that
    # board is listed (the site, the README, the manual's index)
    "variant_of": _opt(str),
    "debuglink_aliases": _opt(STR_LIST),
    "docs": _opt({"hardware": _opt(str), "codec": _opt(str), "install": _opt(str), "bringup": _opt(str)}),
    # unconfirmed: a hardware switch (tests/hil/features.toml hardware) that is neither built nor in
    # BOARD_UNSUPPORTED or BOARD_NOT_WRITTEN because no source says yet whether the radio has the part: switch ->
    # what is missing (docs/build-config.md, "Unsupported, not written, unconfirmed")
    "hardware": _req({"cpu": _opt(str), "bands": _req(str), "power": _req(str), "display": _req(str),
                      "gallery": _req(str), "unconfirmed": _opt(("map", str)),
                      # volume knobs: 2 for a knob per side (side B's, hal_power_t.volume_b); the site shows the screens
                      # that need it (site/data/screens.json "knobs") only on those
                      "knobs": _opt(int),
                      # the real-time clock (CLOCKS) and the source of that fact; no driver uses it yet
                      "clock": _req({"rtc": _req(CLOCKS), "note": _req(str)}),
                      # hardware variants sold under this model that the radio itself names (variant_pattern: a regular
                      # expression whose first group is the code, in the version text the stock firmware reports;
                      # variant_check: how a user reads that text on the radio). runs: the image a variant takes. The
                      # board's own image (board = this id) is shared by every variant that names it, options pick a
                      # build option's values; another board's id is a variant that needs its own image. No runs: not
                      # supported yet. level: as [status] level, for that variant (below supported, the web flasher
                      # shows notice as a warning once the variant is picked or read). The web flasher reads the code
                      # before it writes and refuses another image
                      "variants": _opt(("list", {"code": _req(str), "name": _req(str), "level": _opt(LEVELS),
                                                 "notice": _opt(str),
                                                 # how a user tells this variant from the others (the label, the
                                                 # version screen, the build years): the site's "How do I identify
                                                 # my hardware version?" dialog lists it beside variant_check
                                                 "identify": _opt(str),
                                                 # asked before every install on this variant, on top of notice: the
                                                 # installers show title and points and write only once the user
                                                 # accepts ack (the web flasher's dialog, rfoundry's prompt). For a
                                                 # variant whose radios may lose a basic function under RadioFoundry
                                                 "confirm": _opt({"title": _req(str), "points": _req(("list", str)),
                                                                  "ack": _req(str)}),
                                                 # the USB ids ("VVVV:PPPP", hex) the radio's original firmware
                                                 # enumerates with on this variant: the web flasher reads the variant
                                                 # from the port alone, nothing sent (site detect.js "usb-id")
                                                 "usb_ids": _opt(("list", str)),
                                                 # why no installer may write RadioFoundry on this variant yet, though
                                                 # its image exists; its original firmware can still go back
                                                 "blocked": _opt(str),
                                                 "runs": _opt({"board": _req(str), "options": _opt(("map", str))})})),
                      "variant_pattern": _opt(str), "variant_check": _opt(str)}),
    # summary: what works, then at most one short clause of what is open; plain text, no links (the README, the
    # user manual's radio table and the site show it)
    "status": _req({"level": _req(LEVELS), "summary": _req(str), "release": _req(RELEASES)}),
    "build_options": _opt(("list", {"name": _req(str), "title": _req(str), "help": _req(str),
                                    "values": _req(("list", {"id": _req(str), "title": _req(str), "text": _req(str),
                                                             "board_name": _req(str),
                                                             # the original firmware versions (flash.stock_versions) this
                                                             # value's hardware runs, a regular expression matched in full:
                                                             # the version a user picks settles the option (exactly one value
                                                             # matches each listed version)
                                                             "stock_pattern": _opt(str)}))})),
    # ram_static: the most static RAM the default build may use, in bytes (docs/dev/ram.md; ci.sh's firmware step)
    "ci": _opt({"extra": _opt(("list", {"name": _req(str), "make": _req(STR_LIST)})), "ram_static": _opt(int)}),
    "flash": _req({
        "family": _req(tuple(FAMILIES)),
        "keep_codec": _req(bool),
        "sectors": _opt(str),
        "restore_end": _opt(int),
        "stock_download": _opt(str),
        # a warning the web flasher shows on every step once the radio is picked: a choice the radio can't check itself
        "notice": _opt(str),
        # false: the web pages describe no LED for this radio (its second SoC's steps too), while what it shows isn't
        # settled; the steps say what the screen shows instead
        "led_hints": _opt(bool),
        "stock_versions": _req(STR_LIST),
        "backup": _req({"stock": _req(("none", "full")), "rfoundry": _req(("none", "full")), "spi_size": _req(int)}),
        # the largest SPI NAND the radios are fitted with, in blocks, when they carry more than one size and the
        # spi_nand_t declares the smallest: the NAND is sized by it, so [[flash.protect]] can cover every part
        "nand_blocks": _opt(int),
        # hold: the keys held to enter it, by their key names (the board's KEY_* in lower case, as the drawing's
        # key-<name> ids), for the web flasher's picture; steps stays the instructions
        "bootloader": _req({"keys": _opt(str), "steps": _req(STR_LIST), "id": _opt(str), "sign": _opt(str),
                            "hold": _opt(STR_LIST),
                            # false: the loader prints no banner when it starts in update mode; the web flasher asks
                            # it with a read-only request until it answers, instead of listening for one
                            "banner": _opt(bool)}),
        # the anytone-update family: the model names the radio's update mode answers (byte 02), per [hardware]
        # variants code, as the vendor's .spi files for that variant carry them (tools/rfoundry/rfoundry/anytone.py)
        # sets: per model name the radio answers, the other model names its own firmware sets' .spi files carry;
        # hello: the word that opens the update mode (default UPDATE); channels: false when the radio's codeplug
        # tables are not the layout of docs/spec/codeplug-stock-anytone.md (no channel read before an install)
        # stamp: per model name the update mode answers, the look model it settles (docs/spec/image-stamp.md)
        "anytone": _opt({"models": _req(("map", STR_LIST)), "sets": _opt(("map", STR_LIST)),
                         "hello": _opt(("UPDATE", "PROGRAM")), "channels": _opt(bool), "stamp": _opt(("map", str))}),
        # layout: the bootloader's alt 0 interface string, only once read from a radio in its bootloader. The
        # flashers then accept no other device; without it they refuse a layout of only the bootloader's sectors
        # (rfoundry dfu.py normal_mode)
        "dfu": _opt({"vid": _req(int), "pid": _req(int), "string1": _req(str), "product": _req(str),
                     "key_sha256": _req(str), "key_prefix": _req(str), "layout": _opt(str)}),
        # a hardware option the radio can't detect, settled by the version its original firmware reports before the
        # install (rfoundry/origversion.py; docs/dev/board-registry.md "Original firmware version"): how the version is
        # read, the option's name (hal_hwopt_t) and its choice for each major version
        # interface: the DFU interface string that marks the original firmware running (not the bootloader)
        "original_version": _opt({"read": _req(ORIGINAL_VERSION_READS), "interface": _req(str), "hwopt": _req(str),
                                  "major": _req(("map", str))}),
        # a backup before the install through the original firmware's or the bootloader's DFU device
        # (site/static/js/flasher/origbackup.js; docs/dev/board-registry.md "Backup before the install"): the info blocks
        # (A2 ss, two hex digits), the most of the internal flash mirror to ask for, the SPI bytes the original firmware
        # reads (spi) and the quick read's (quick), the bootloader's interface string and the SPI bytes it reads
        "original_backup": _opt({"info": _req(STR_LIST), "mirror": _req(int), "spi": _req(int), "quick": _req(int),
                                 "loader_interface": _req(str), "loader_spi": _req(int)}),
        # the vendor USB protocol (family usb-ymodem): the USB ids; read_base, where the stock firmware's program flash reads start; load_base, where the
        # bootloader writes the image (the board's APP_BASE); image, the smallest and largest image the bootloader
        # takes; sp, the initial stack pointers it takes [lo, hi); models, each model string the stock firmware reports
        # with its frame format (length_bytes 1 or 2, chunk bytes per read) and skip_items, the info items that model's
        # firmware doesn't know (it answers 0x00 for them, so they aren't asked); loaders, the bootloader names rfoundry
        # writes through; refuse_loaders and refuse_firmware, names and version prefixes it refuses, with the reason;
        # firmware, the version prefixes of the stock firmware it accepts (docs/dev/board-registry.md "[flash.ymodem]")
        "ymodem": _opt({"vid": _req(int), "pid": _req(int), "read_base": _req(int), "load_base": _req(int),
                        "image": _req(RANGE), "sp": _req(RANGE),
                        "models": _req(("list", {"name": _req(str), "length_bytes": _req(int), "chunk": _req(int),
                                                  "skip_items": _opt(RANGE)})),
                        "loaders": _req(STR_LIST), "refuse_loaders": _req(("map", str)), "firmware": _req(STR_LIST),
                        "refuse_firmware": _opt(("map", str))}),
        # flash no tool may erase or write (PROTECT_MEMS): the factory calibration and other factory data that can't
        # be made again. start and end (exclusive) are offsets in the memory, on its erase boundaries; what says
        # what it is and where the spec says so (docs/dev/board-registry.md, "Protected regions")
        "protect": _opt(("list", {"mem": _req(tuple(PROTECT_MEMS)), "start": _req(int), "end": _req(int),
                                  "what": _req(str)})),
        # a board profile of its platform's stub (platform.toml board_stub): id and tested always, the keys the
        # platform lists in board_stub.keys, nothing another platform's stub takes
        "stub": _opt({"id": _req(int), "tested": _req(bool),
                      "hold_power": _opt(bool), "progmem": _opt(int),	# the HR_C7000 universal stub
                      # HR_C7000 without a vendor loader: the boot ROM starts the image its flag sector at flash 0
                      # names, so stubtool --write-app keeps that sector naming this entry
                      "rom_entry": _opt(int),
                      "stock_console": _opt(STOCK_CONSOLES), "read_rate": _opt(int),
                      # the UART the universal stub answers on before CONFIG, and, for a part_of board's second
                      # SoC, how the main SoC's stub reaches it (PASS, op 0F): the main SoC's UART to pass the cable
                      # to, and the pin mux bits that give it its pins (address, bits to set). Its LED pins are
                      # pins.h PIN_LED_RED and PIN_LED_GREEN
                      "uart": _opt(int),
                      "bridge": _opt({"uart": _req(int), "mux": _req(("list", int))}),
                      # the data memory is SPI NAND though the build has no NAND driver (a second SoC that keeps
                      # nothing on its own NAND); otherwise it follows BOARD_DIRS
                      "nand": _opt(bool),
                      # data flash offset and optional length (defaults to STUB_WRITE_TEST) of the blank area
                      # stubtool --write-test erases and programs; it must not overlap stored or protected data
                      "write_test": _opt(int),
                      "write_test_size": _opt(int),
                      # where the factory calibration is, for a backup: in a data flash, the 4 KB page of the stock
                      # codeplug area [0, area) whose last byte is page_id; on a radio whose data memory is a NAND,
                      # the 4 KB sectors of the program flash (progmem) and the NAND (nand) that each hold a copy
                      # starting with magic
                      # or, data: the data flash sector (4 KB) at a fixed address that holds it
                      "calibration": _opt({"area": _opt(int), "page_id": _opt(int), "data": _opt(int),
                                           "progmem": _opt(int), "nand": _opt(int), "magic": _opt(str)}),
                      # the STM32F4 stub: the SPI flash's bus (SPIn), mode and fastest clock; the pins come from pins.h
                      # (F4_SPI_PINS), and idle_cs names other chip selects on that bus to hold high
                      "spi": _opt({"bus": _req(int), "mode": _req(int), "hz": _req(int)}),
                      "idle_cs": _opt(STR_LIST),
                      # the GD32F30x stub: a bit-banged SPI NAND it reads as the external memory (its
                      # size in MB, whether it reads in dual SPI); the pins come from pins.h (PIN_NAND_CS, _CLK,
                      # _MOSI, _MISO), the page size from the board's spi_nand_t
                      "spi_nand": _opt({"mb": _req(int), "dual": _opt(bool)})}),
    }),
    # stock_version: the stock firmware version whose file carries the codec, as the web flasher asks for the file.
    # from: boards whose codec this board runs too, preferred to its own stock files (a second SoC that takes the first
    # SoC's codec, so the user supplies one SoC's file): the same codec tool, slot and code window, and each one's
    # table window inside this board's, so the slot is the same bytes on both.
    # No [codec]: the radio needs no codec in flash (its DMR modem codes the voice itself)
    "codec": _opt({"tool": _req(CODEC_TOOLS), "stock": _opt(STR_LIST), "profile": _opt(str), "sources": _opt(STR_LIST),
                   "installed": _opt(STR_LIST), "stock_version": _opt(str), "from": _opt(STR_LIST)}),
    "frame": _req({"shape": _req(str), "body": _req(str), "accent": _req(str), "lens": _req(RANGE)}),
    # tests/hil: what the health checks expect (test_health.py), and the features built here but not working yet
    # (tools/bringup.py, which checks the feature ids; what the hardware lacks is config.mk's BOARD_UNSUPPORTED, code
    # not written for the radio its BOARD_NOT_WRITTEN). limits: a HIL pass limit this radio is held to instead of the
    # test's default, by name (HIL_LIMITS), with the reason the check prints beside its result
    "hil": _opt({"display": _opt(str), "features": _opt(STR_LIST), "no_features": _opt(STR_LIST),
                 "flash_jedec": _opt(STR_LIST), "calibration": _opt(bool), "battery_mv": _opt(RANGE),
                 "supply_mv": _opt(RANGE),
                 "codec": _opt(STR_LIST),
                 "limits": _opt({name: _opt(HIL_LIMIT) for name in HIL_LIMITS})}),
    # n/a: a feature without a switch the hardware rules out (one with a switch: BOARD_UNSUPPORTED)
    "features": _opt(("map", {"state": _req(("unsupported", "n/a")), "reason": _req(str)})),
    # the open-firmware CPS radio types the board's hal_cps_t reports (docs/spec/cps-protocol.md 2.2, test_cps.py)
    "cps": _opt({"radio_types": _req(("list", int))}),
    # why the DMR ID database's room (iddb_room) is under half the data memory and 16 MB: tools/boards.py check
    # refuses that without a reason (docs/dev/board-registry.md)
    "iddb_small": _opt(str),
    # the stock firmware's codeplug in a data flash backup (tools/backup_codeplug.py, docs/spec/codeplug-port.md 5):
    # dmrconf's driver for it, the span of data flash it sits in, and how its pages map to the addresses the driver
    # takes (block-id: each 4 KB page names its logical block in its last byte)
    "stock_codeplug": _opt({"dmrconf": _req(str), "span": _req(RANGE), "pages": _req(("block-id", "linear"))}),
}

PLATFORM_SCHEMA = {
    "id": _req(str),
    "isa": _req(str),
    "cpu": _req(str),
    # id and name: the toolchain's CI job; every platform with the same id pins the same toolchain
    "toolchain": _req({"id": _req(str), "name": _req(str), "cc": _req(str), "build": _req(str), "version": _req(str),
                       "sha256": _opt(str), "image": _opt(str)}),
    "stubs": _req(STR_LIST),
    # the stub that takes board profiles ([flash.stub]): its tool, the profile keys every board must give, the keys
    # it takes besides id and tested, the SoC's SPI alternate function per bus (STM32F4) and the end of the SRAM an
    # image's stack pointer may sit in; absent: no board profiles
    "board_stub": _opt({"tool": _req(str), "keys": _req(STR_LIST), "optional": _req(STR_LIST),
                        "spi_af": _opt(("list", int)), "ram_end": _opt(int)}),
    "codec_symbols": _req(STR_LIST),
    "flash_base": _req(int),
    "default_sectors": _req(str),
    "sectors": _req(("map", ("list", RANGE))),
}


def validate(value, spec, where):
    """Raise RegistryError on a missing key, an unknown key or a value of the wrong type."""
    if isinstance(spec, dict):
        if not isinstance(value, dict):
            raise RegistryError("%s: a table expected" % where)
        for k in value:
            if k not in spec:
                raise RegistryError("%s: unknown key %r (known: %s)" % (where, k, ", ".join(sorted(spec))))
        for k, (sub, required) in spec.items():
            if k in value:
                validate(value[k], sub, "%s.%s" % (where, k))
            elif required:
                raise RegistryError("%s: missing key %r" % (where, k))
    elif isinstance(spec, tuple) and spec and spec[0] in ("list", "map"):
        if spec[0] == "list":
            if not isinstance(value, list):
                raise RegistryError("%s: a list expected" % where)
            for i, v in enumerate(value):
                validate(v, spec[1], "%s[%d]" % (where, i))
        else:
            if not isinstance(value, dict):
                raise RegistryError("%s: a table expected" % where)
            for k, v in value.items():
                validate(v, spec[1], "%s.%s" % (where, k))
    elif isinstance(spec, tuple):
        if value not in spec:
            raise RegistryError("%s: %r is not one of %s" % (where, value, ", ".join(spec)))
    elif spec is int:
        if not isinstance(value, int) or isinstance(value, bool):
            raise RegistryError("%s: an integer expected" % where)
    elif spec is float:
        if not isinstance(value, (int, float)) or isinstance(value, bool):
            raise RegistryError("%s: a number expected" % where)
    elif not isinstance(value, spec):
        raise RegistryError("%s: %s expected" % (where, spec.__name__))


# ---------------------------------------------------------------------------------------------------------------
# the build's own files, read, never changed

def make_vars(root, board, names, args=()):
    """{name: value} of make variables as the build sees them for BOARD (board.mk, config.mk and their conditionals):
    the Makefile's print-vars target. args: more make arguments (BAND=vhf, VARIANT=amateur)."""
    import subprocess
    # Without the calling make's variables: run from a build's registry rule, MAKEFLAGS would carry its BUILD and
    # CONFIG_ overrides into this make, which then read another build's values and touched its build directory
    # Command-line feature assignments are also exported individually. Keeping them would apply the current
    # board's optional features to every other board, even when its base feature is unsupported.
    env = {k: v for k, v in os.environ.items()
           if k not in ("MAKEFLAGS", "MFLAGS", "MAKELEVEL", "MAKEOVERRIDES") and not k.startswith("CONFIG_")}
    try:
        r = subprocess.run(["make", "-s", "--no-print-directory", "-C", root, "BOARD=" + board, *args,
                            "print-vars", "VARS=" + " ".join(names)], capture_output=True, text=True, timeout=60,
                           env=env)
    except (OSError, subprocess.TimeoutExpired) as e:
        raise RegistryError("make print-vars for %s: %s" % (board, e))
    if r.returncode != 0:
        raise RegistryError("make print-vars for %s failed: %s" % (board, (r.stderr or r.stdout).strip()[-300:]))
    out = {}
    for line in r.stdout.splitlines():
        k, sep, v = line.partition("=")
        if sep and k in names:
            out[k] = " ".join(v.split())
    return out


def ld_expr(text, names=None):
    """The value of a linker script constant expression: numbers (hex, decimal, K and M suffixes), + - * / ( ), and the
    symbols in names (the --defsym values and the script's own constants)."""
    names = names or {}
    s = re.sub(r"\b[A-Za-z_]\w*\b", lambda m: "(%d)" % names[m.group(0)] if m.group(0) in names else m.group(0), text)
    s = re.sub(r"\b(\d+)([KM])\b", lambda m: "(%s*%d)" % (m.group(1), 1024 if m.group(2) == "K" else 1048576), s)
    if not re.fullmatch(r"[0-9a-fA-FxX+\-*/() \t]+", s):
        raise RegistryError("can't evaluate linker expression %r" % text)
    return int(eval(s.replace("/", "//"), {"__builtins__": {}}, {}))


def parse_ld(text, defs=None):
    """{"symbols": {__codec_*: value}, "memory": {region: (origin, length)}} of a linker script (a board's memory.ld).
    defs: the symbols the Makefile defines (--defsym __app_base, __app_start). The script's own constant assignments
    before MEMORY count too; anything after it (INCLUDE common.ld, SECTIONS) is layout, not read."""
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    block = re.search(r"MEMORY\s*\{(.*?)\}", text, re.S)
    names = dict(defs or {})
    for m in re.finditer(r"(?m)^\s*(\w+)\s*=\s*([^;]+);", text[:block.start()] if block else text):
        try:
            names[m.group(1)] = ld_expr(m.group(2), names)
        except RegistryError:
            pass				# not a constant (ORIGIN(), LOADADDR()): layout, not a fact the tools read
    syms = {m.group(1): ld_expr(m.group(2), names)
            for m in re.finditer(r"(?m)^\s*(__codec_\w+)\s*=\s*([^;]+);", text)}
    mem = {}
    if block:
        for m in re.finditer(r"(?m)^\s*(\w+)\s*(?:\([^)]*\))?\s*:\s*ORIGIN\s*=\s*([^,]+),\s*LENGTH\s*=\s*(.+?)\s*$",
                             block.group(1)):
            mem[m.group(1)] = (ld_expr(m.group(2), names), ld_expr(m.group(3), names))
    return {"symbols": syms, "memory": mem}


def _strip_c_comments(text):
    return re.sub(r"//[^\n]*|/\*.*?\*/", "", text, flags=re.S)


def _braced(text, start):
    """The text from start (just after an opening brace) to its closing brace."""
    depth, i = 1, start
    while depth and i < len(text):
        depth += {"{": 1, "}": -1}.get(text[i], 0)
        i += 1
    return text[start:i]


def _c_sources(board_dir):
    """(name, text) of the *.c in a board directory, or in each of a list of them (the board's own and the board family
    directories its BOARD_DIRS lists, shared_board_dirs)."""
    for d in [board_dir] if isinstance(board_dir, str) else board_dir:
        for f in sorted(os.listdir(d)):
            if f.endswith(".c"):
                with open(os.path.join(d, f), encoding="utf-8") as fh:
                    yield f, _strip_c_comments(fh.read())


def shared_board_dirs(root, bid, mk):
    """The directories under boards/ besides boards/<bid> that the board's BOARD_DIRS builds: code a family of radios
    shares (boards/uv380_family), which has no board.mk of its own, and a subdirectory such as boards/<radio>/common
    (code a radio's SoCs share)."""
    out = []
    for d in mk.get("BOARD_DIRS", "").split():
        parts = d.strip("/").split("/")
        if parts[0] == "boards" and parts[1:] != [bid] and len(parts) >= 2 and os.path.isdir(os.path.join(root, d)):
            out.append(os.path.join(root, d))
    return out


def key_names(root, bid, mk):
    """The board's key names, its KEY_* enum in lower case without KEY_ (the drawing's key-<name> ids,
    tools/gen_webctl_assets.py): from boards/<bid>/<bid>.h, else the first header with the enum in the board's
    directory or a family directory it builds. None without one."""
    wa = gen_webctl_assets
    own = os.path.join(root, "boards", bid, bid + ".h")
    heads = [own] if os.path.isfile(own) else []
    for d in [os.path.join(root, "boards", bid)] + shared_board_dirs(root, bid, mk):
        heads += [os.path.join(d, f) for f in sorted(os.listdir(d)) if f.endswith(".h")]
    for p in heads:
        with open(p, encoding="utf-8") as f:
            if wa.ENUM.search(re.sub(r"//[^\n]*|/\*.*?\*/", "", f.read(), flags=re.S)):
                return set(wa.key_bits(p))
    return None


def source_volts(board_dir):
    """The voltage a board measures, from its sources as hal/board.h board_volts() decides it: "battery" unless board_t
    .caps has CAP_NO_BATTERY, then "supply" when a hal_power_t sets .supply_mv, else "none"."""
    texts = [t for _, t in _c_sources(board_dir)]
    if not any(re.search(r"\.caps\s*=[^;}]*\bCAP_NO_BATTERY\b", t) for t in texts):
        return "battery"
    return "supply" if any(re.search(r"\.supply_mv\s*=", t) for t in texts) else "none"


def source_charging(board_dir):
    """Whether a board reports charging: a hal_power_t in its sources sets .charging (hal/hal_power.h)."""
    return any(re.search(r"\.charging\s*=", t) for _, t in _c_sources(board_dir))


def board_t_names(board_dir):
    """What board_t .name is set to in a board's sources: [(literal or None, macro or None)], one per board_t
    definition. The one parser of it (bringup.py uses it too): any whitespace, comments ignored; a macro is returned by
    name (such a board names its values in [[build_options]] board_name)."""
    out = []
    for _, text in _c_sources(board_dir):
        for m in re.finditer(r"\bboard_t\s+\w+\s*=\s*\{", text):
            body = _braced(text, m.end())
            n = re.search(r'\.name\s*=\s*(?:"([^"]*)"|([A-Za-z_]\w*))', body)
            if n:
                out.append((n.group(1), n.group(2)))
    return out


_C_NUM = r"(?:0[xX][0-9A-Fa-f]+|\d+)[uUlL]*"


def _c_defines(text):
    """{name: value} of the file's numeric #defines (a number, optionally with u / l suffixes)"""
    return {n: int(v.rstrip("uUlL"), 0) for n, v in re.findall(r"^\s*#define\s+(\w+)\s+(%s)\s*(?://.*)?$" % _C_NUM, text,
                                                                re.M)}


def _c_value(expr, defs):
    """A field's value: numbers and the file's numeric #defines joined by + and -, else None"""
    expr = re.sub(r"/\*.*?\*/", "", expr).strip()
    parts = re.split(r"\s*([+-])\s*", expr)
    total, sign = 0, 1
    for i, tok in enumerate(parts):
        if i % 2:
            sign = 1 if tok == "+" else -1
            continue
        if re.fullmatch(_C_NUM, tok):
            v = int(tok.rstrip("uUlL"), 0)
        elif tok in defs:
            v = defs[tok]
        else:
            return None
        total += sign * v
    return total


def flash_map(board_dir):
    """The board's hal_flash_map_t fields as {field: address}, ignoring maps for smaller chips. For satellite
    ternaries, reserve the feature-on satellite area and the smaller staging size."""
    sources = list(_c_sources(board_dir))
    small_maps = {name for _, text in sources
                  for name in re.findall(r"\.small_map\s*=\s*&\s*(\w+)", text)}
    out, where = {}, None
    for f, text in sources:
        for m in re.finditer(r"\bhal_flash_map_t\s+(\w+)\s*=\s*\{", text):
            if m.group(1) in small_maps:
                continue
            # Literals, or the file's numeric #defines with + and - (AREA_BASE + 0x011000u)
            body = _braced(text, m.end())
            defs = _c_defines(text)
            found = {}
            for k, v in re.findall(r"\.(\w+)\s*=\s*([^,\n}]+)", body):
                val = _c_value(v, defs) if k in FLASH_MAP_FIELDS else None
                if val is not None:
                    found[k] = val
            # A switch's two sizes (CONFIG_X ? a : b): the one the checks must allow for
            for k, _, a, b in re.findall(
                    r"\.(\w+)\s*=\s*([A-Za-z_]\w*)\s*\?\s*(0[xX][0-9A-Fa-f]+|\d+)[uUlL]*"
                    r"\s*:\s*(0[xX][0-9A-Fa-f]+|\d+)[uUlL]*", body):
                if k not in FLASH_MAP_FIELDS:
                    continue
                av, bv = int(a, 0), int(b, 0)
                found[k] = min(av, bv) if k == "staging_size" else max(av, bv) if k == "satellite_size" else av or bv
            if where is not None and found != out:
                d = board_dir if isinstance(board_dir, str) else board_dir[0]
                raise RegistryError("%s: hal_flash_map_t in %s and %s differ" % (os.path.relpath(d, ROOT), where, f))
            out, where = found, f
    return out


def write_floor(board_dir):
    """The data flash's write floor a board gives its driver (hrc_flash_cfg_t .write_floor: below it the firmware only
    reads, the radio's own data), 0 without one."""
    for _, text in _c_sources(board_dir):
        for m in re.finditer(r"\bhrc_flash_cfg_t\s+\w+\s*=\s*\{", text):
            v = re.search(r"\.write_floor\s*=\s*(0[xX][0-9A-Fa-f]+|\d+)[uUlL]*", _braced(text, m.end()))
            if v:
                return int(v.group(1), 0)
    return 0


def openfw_bases(mcu_defs):
    """(EEPROM image, flash image) data flash addresses the code builds in (core/codeplug: the no-map defaults and the
    DMR ID database's areas), from board.mk MCU_DEFS -DCODEPLUG_OPENFW_EEPROM_BASE / _FLASH_BASE, else 0 and 0x20000."""
    out = []
    for name, dflt in (("EEPROM", 0), ("FLASH", OPENFW_FLASH_OFFSET)):
        v = re.search(r"-DCODEPLUG_OPENFW_%s_BASE=(0[xX][0-9A-Fa-f]+|\d+)[uUlL]*" % name, mcu_defs or "")
        out.append(int(v.group(1), 0) if v else dflt)
    return tuple(out)


NAND_FIELDS = ("page_size", "pages_per_block", "blocks")


def iddb_room(fm):
    """The ID database's room in bytes, from a flash map's openfw_flash (or openfw_eeprom + OPENFW_FLASH_OFFSET) and
    openfw_end: area 1 and area 2 (none past openfw_end)"""
    fl = fm.get("openfw_flash", fm["openfw_eeprom"] + OPENFW_FLASH_OFFSET)
    end = fm["openfw_end"]
    return min(IDDB_AREA1_SIZE, max(0, end - fl - IDDB_AREA1_OFF)) + max(0, end - fl - IDDB_AREA2_OFF)


def iddb_room_problem(room, data, reason):
    """Why the board's ID database room isn't right, or None: under half the data memory (data bytes) and 16 MB
    without a reason, or a reason the room no longer needs"""
    want = min(data // 2, IDDB_ROOM_CAP)
    if room < want and not reason:
        return ("the DMR ID database's room is %.1f MB, under %.1f MB (half the %d MB data memory, at most 16 MB): "
                "give it more, or say why in iddb_small" % (room / 2**20, want / 2**20, data >> 20))
    if room >= want and reason:
        return "iddb_small: the DMR ID database's room is %.1f MB, enough; drop the reason" % (room / 2**20)
    return None


def _board_defines(board_dir):
    """The board directory's #defines of a number, or of another such name (pins.h's chip facts, a file's short
    alias of one), resolved to the number's text"""
    raw = {}
    for f in sorted(os.listdir(board_dir)):
        if f.endswith((".c", ".h")):
            with open(os.path.join(board_dir, f), encoding="utf-8") as fh:
                raw.update(re.findall(r"^[ \t]*#define[ \t]+(\w+)[ \t]+(\w+)[ \t]*$", _strip_c_comments(fh.read()),
                                      re.M))
    out = {}
    for k in raw:
        v, seen = raw[k], {k}
        while v in raw and v not in seen:
            seen.add(v)
            v = raw[v]
        out[k] = re.sub(r"[uU]$", "", v)
    return out


def nand_geometry(board_dir):
    """(block bytes, blocks, page bytes) of the board's spi_nand_t definition (drivers/flash/spi_nand): the main area
    only, as the stub tools address it. A field may name a number #defined in the board's directory. None without
    one; a second one with other numbers is an error."""
    out, where = None, None
    num = r"(0[xX][0-9A-Fa-f]+|\d+)[uU]?\b"
    defs = {}
    for d in [board_dir] if isinstance(board_dir, str) else board_dir:
        defs.update(_board_defines(d))
    for f, text in _c_sources(board_dir):
        for m in re.finditer(r"\bspi_nand_t\s+\w+\s*=\s*\{", text):
            found = {k: int(defs.get(v, v), 0) for k, v in re.findall(r"\.(\w+)\s*=\s*(\w+?)[uU]?\b(?=\s*[,}])",
                                                                      _braced(text, m.end()))
                     if k in NAND_FIELDS and re.fullmatch(num, defs.get(v, v))}
            if set(found) != set(NAND_FIELDS):
                continue
            geo = (found["page_size"] * found["pages_per_block"], found["blocks"], found["page_size"])
            if where is not None and geo != out:
                raise RegistryError("%s: spi_nand_t in %s and %s differ" % (os.path.relpath(board_dir, ROOT), where, f))
            out, where = geo, f
    return out


FLASH_PARTS_SRC = os.path.join("drivers", "flash", "flash_parts.h")


def flash_parts(root=ROOT):
    """(NOR families {(maker, memory type)}, NAND parts [[maker, device, blocks]]) from the one parts table the firmware
    uses (FLASH_PARTS_TABLE in drivers/flash/flash_parts.h): the host tools size the NAND a flash stub reads by the ID it
    reports, and check() holds each board.toml flash_jedec to the NOR families."""
    with open(os.path.join(root, FLASH_PARTS_SRC), encoding="utf-8") as f:
        text = _strip_c_comments(f.read())
    m = re.search(r"#\s*define\s+FLASH_PARTS_TABLE\s*\{(.*?)\}\s*\n", text.replace("\\\n", " "), re.S)
    if not m:
        raise RegistryError("%s: no FLASH_PARTS_TABLE" % FLASH_PARTS_SRC)
    num = lambda v: int(v.strip().rstrip("uU"), 0)
    nor = {(num(a), num(b)) for a, b in re.findall(r"\bFLASH_NOR\(([^,]+),([^)]+)\)", m.group(1))}
    nand = [[num(a), num(b), num(c)] for a, b, c in re.findall(r"\bFLASH_NAND\(([^,]+),([^,]+),([^)]+)\)", m.group(1))]
    if not nor or not nand:
        raise RegistryError("%s: FLASH_PARTS_TABLE reads empty" % FLASH_PARTS_SRC)
    return nor, nand


def nand_parts(root=ROOT):
    """[[maker, device, blocks]] of the SPI NAND parts the driver knows by ID (flash_parts)."""
    return flash_parts(root)[1]


UNSUPPORTED_RE = re.compile(r"^\s*BOARD_UNSUPPORTED\s*[:+]?=([^#]*)(?:#(.*))?$")


def unsupported_reasons(config_mk):
    """{switch: reason} from config.mk's BOARD_UNSUPPORTED lines, one switch a line with its reason in the comment
    (BOARD_UNSUPPORTED += AM_RX\t# no air band receiver). A line with several switches gives each the reason ""."""
    out = {}
    try:
        lines = open(config_mk, encoding="utf-8").read().splitlines()
    except OSError:
        return out
    for line in lines:
        m = UNSUPPORTED_RE.match(line)
        if m:
            sws = m.group(1).split()
            for s in sws:
                out[s] = (m.group(2) or "").strip() if len(sws) == 1 else ""
    return out


NOT_WRITTEN_RE = re.compile(r"^\s*BOARD_NOT_WRITTEN\s*[:+]?=([^#]*)(?:#(.*))?$")


DEFAULT_OFF_RE = re.compile(r"^\s*BOARD_DEFAULT_OFF\s*[:+]?=([^#]*)(?:#(.*))?$")


def not_written_reasons(config_mk):
    """{switch: reason} from config.mk's BOARD_NOT_WRITTEN lines, in BOARD_UNSUPPORTED's form: the switches the
    radio's hardware can do but whose driver or glue isn't written yet (docs/build-config.md)."""
    return _listed_reasons(config_mk, NOT_WRITTEN_RE)


def default_off_reasons(config_mk):
    """{switch: reason} from config.mk's BOARD_DEFAULT_OFF lines, in the same form: switches that work but carry a
    risk on this radio, left for a custom build to turn on. The reason is shown to users by the switch."""
    return _listed_reasons(config_mk, DEFAULT_OFF_RE)


def _listed_reasons(config_mk, line_re):
    out = {}
    try:
        lines = open(config_mk, encoding="utf-8").read().splitlines()
    except OSError:
        return out
    for line in lines:
        m = line_re.match(line)
        if m:
            sws = m.group(1).split()
            for s in sws:
                out[s] = (m.group(2) or "").strip() if len(sws) == 1 else ""
    return out


def not_written_problems(bid, b):
    """config.mk's BOARD_NOT_WRITTEN of a board: each switch with its reason, and none also in BOARD_UNSUPPORTED (the
    hardware either can or can't)."""
    out = []
    for s, why in b.not_written.items():
        if not why:
            out.append("boards/%s/config.mk: BOARD_NOT_WRITTEN %s has no reason: one switch a line, "
                       "BOARD_NOT_WRITTEN += %s  # <what isn't written>" % (bid, s, s))
        if s in b.unsupported:
            out.append("boards/%s: %s is in both BOARD_UNSUPPORTED and BOARD_NOT_WRITTEN: UNSUPPORTED only when the "
                       "hardware can't do it (docs/build-config.md)" % (bid, s))
    return out


def listed_off_problems(bid, listed, built):
    """A switch in BOARD_UNSUPPORTED or BOARD_NOT_WRITTEN (listed) that the default build still builds (built: switch ->
    "y"/"n"): the list alone doesn't turn it off, and the site then shows the feature as there."""
    return ["boards/%s: %s is in BOARD_UNSUPPORTED or BOARD_NOT_WRITTEN but built by default: add CONFIG_%s ?= n "
            "next to the config.mk line that lists it" % (bid, s, s) for s in listed if built.get(s) == "y"]


def default_off_problems(bid, b, built):
    """config.mk's BOARD_DEFAULT_OFF of a board (built: switch -> "y"/"n"): each switch has the reason users read, is
    off by default and can be chosen, so it is in neither list of what can't be."""
    out = []
    for s, why in b.default_off.items():
        if not why:
            out.append("boards/%s/config.mk: BOARD_DEFAULT_OFF %s has no reason: one switch a line, "
                       "BOARD_DEFAULT_OFF += %s  # <the reason users read>" % (bid, s, s))
        if s in b.unsupported or s in b.not_written:
            out.append("boards/%s: %s is in BOARD_DEFAULT_OFF and in BOARD_UNSUPPORTED or BOARD_NOT_WRITTEN: "
                       "a default-off switch can be chosen (docs/build-config.md)" % (bid, s))
        if built.get(s) != "n":
            out.append("boards/%s: %s is in BOARD_DEFAULT_OFF but built by default: add CONFIG_%s ?= n to its config.mk"
                       % (bid, s, s))
    return out


def pin_defines(path):
    """{NAME: value} of the pin #defines in a pins.h: an integer (the HR_C7000's port << 4 | pin), or "PB3" for the
    STM32 form `GPIOB, GPIO_PIN_3` and the GD32F30x / AT32F43x form `GPIOB, MCU_PIN(3)`."""
    if not os.path.isfile(path):
        return {}
    with open(path, encoding="utf-8") as f:
        text = _strip_c_comments(f.read())
    # A board's pins.h may take a family's pin map (#include "../uv380_family/pins.h"): its defines first, the file's
    # own after them
    out = {}
    for inc in re.findall(r'(?m)^\s*#\s*include\s+"([^"]+/pins\.h)"', text):
        out.update(pin_defines(os.path.normpath(os.path.join(os.path.dirname(path), inc))))
    out.update({m.group(1): int(m.group(2), 0)
                for m in re.finditer(r"(?m)^\s*#\s*define\s+(\w+)\s+\(?((?:0[xX][0-9a-fA-F]+|\d+))[uU]?\)?\s*$", text)})
    out.update({m.group(1): "P%s%d" % (m.group(2), int(m.group(3)))
                for m in re.finditer(r"(?m)^\s*#\s*define\s+(\w+)\s+GPIO([A-K])\s*,\s*GPIO_PIN_(\d+)\s*$", text)})
    # The GD32F30x / AT32F43x boards' form `GPIOB, MCU_PIN(8)`
    out.update({m.group(1): "P%s%d" % (m.group(2), int(m.group(3)))
                for m in re.finditer(r"(?m)^\s*#\s*define\s+(\w+)\s+GPIO([A-K])\s*,\s*MCU_PIN\((\d+)\)\s*$", text)})
    return out


def board_pins(bdir, shared):
    """The board's pins.h defines; a board without its own builds with the first shared board directory's (BOARD_DIRS
    order), as the compiler's include path finds it: a variant on another MCU with the same wiring"""
    for d in [bdir] + list(shared):
        if os.path.isfile(os.path.join(d, "pins.h")):
            return pin_defines(os.path.join(d, "pins.h"))
    return {}


# ---------------------------------------------------------------------------------------------------------------
# the loader

class Platform:
    def __init__(self, data):
        self.data = data
        self.id = data["id"]


class Board:
    """A board's TOML fields (data) and what is derived from its build files."""

    def __init__(self, data, platform, mk, layout, names, pins, unsupported=None, fmap=None):
        self.data = data
        self.id = data["id"]
        self.platform = platform
        self.mk = mk				# the make variables of MAKE_VARS and the build options
        self.symbols = layout["symbols"]	# __codec_* of every linker script in the board directory
        self.app_region = layout["flash"]	# (start, end) of MEMORY FLASH in the build's LDSCRIPT
        self.source_names = names		# board_t .name: [(literal, macro)]
        self.pins = pins			# pins.h integer defines
        self.flash_map = fmap or {}		# hal_flash_map_t: FLASH_MAP_FIELDS
        self.write_floor = 0			# hrc_flash_cfg_t .write_floor (write_floor()), set by the loader
        # config.mk BOARD_UNSUPPORTED: {switch: reason}, in the build's order (make's value decides the set)
        reasons = unsupported or {}
        self.unsupported = {s: reasons.get(s, "") for s in mk.get("BOARD_UNSUPPORTED", "").split()}
        # config.mk BOARD_NOT_WRITTEN, the same way (load() fills it)
        self.not_written = {}
        # config.mk BOARD_DEFAULT_OFF, the same way (load() fills it)
        self.default_off = {}
        boot = mk.get("BOOT_STAGE")
        self.bl2 = None
        if boot:
            if not mk.get("BOOT_SIZE") or not mk.get("BOOT_SIGNATURE"):
                raise RegistryError("%s: BOOT_STAGE without BOOT_SIZE and BOOT_SIGNATURE in board.mk" % self.id)
            self.bl2 = (int(mk["BOOT_SIZE"], 0), bytes.fromhex(mk["BOOT_SIGNATURE"]))
        # the image rfoundry writes starts at app_base: the BL2, when there is one, then the application
        self.app_base = self.app_region[0] - (self.bl2[0] if self.bl2 else 0)

    def get(self, path, default=None):
        v = self.data
        for k in path.split("."):
            if not isinstance(v, dict) or k not in v:
                return default
            v = v[k]
        return v

    @property
    def family(self):
        return FAMILIES[self.data["flash"]["family"]]

    @property
    def link(self):
        return self.family["link"]

    @property
    def cpu(self):
        return self.data["hardware"].get("cpu", self.platform.data["cpu"])

    @property
    def protected(self):
        """The flash below the image, never written: the factory loader's (platform flash_base to app_base)."""
        return [(self.platform.data["flash_base"], self.app_base)]

    @property
    def nand(self):
        return NAND_DRIVER in self.mk.get("BOARD_DIRS", "").split()

    def memories(self):
        """{mem: (size, erase boundaries)} of the PROTECT_MEMS the board has. The boundaries: a step in bytes, or the
        sorted offsets of a sector geometry (the platform's, for a program flash with one). The program flash's size is
        the stub profile's progmem where it gives one, else the end of the geometry; the data flash's is [flash] backup
        spi_size (a board without one has 0); the NAND's comes from its spi_nand_t."""
        base = self.platform.data["flash_base"]
        name = self.sector_name()
        geo = self.platform.data["sectors"].get(name) if name != APP_SLOT else None
        stub = self.data["flash"].get("stub") or {}
        if geo:
            size = stub.get("progmem", geo[-1][1] + geo[-1][2] - base)
            prog = (size, sorted({s[1] - base for s in geo} | {s[1] + s[2] - base for s in geo}))
        else:
            prog = (stub.get("progmem", self.flash_end() - base), PROGMEM_SECTOR)
        out = {"progmem": prog}
        spi = self.data["flash"]["backup"]["spi_size"]
        if spi and not self.nand:
            out["data"] = (spi, DATA_SECTOR)
            out["secreg"] = (SECREG_LEN * SECREG_COUNT, SECREG_LEN)
        geo = getattr(self, "nand_geo", None)
        if self.nand and geo:
            # the largest part fitted, where the radios carry more than one size ([flash] nand_blocks)
            out["nand"] = (geo[0] * max(geo[1], self.data["flash"].get("nand_blocks", 0)), geo[0])
        return out

    @property
    def protect(self):
        """[[flash.protect]], in memory and address order."""
        return sorted((dict(p) for p in self.data["flash"].get("protect", [])),
                      key=lambda p: (list(PROTECT_MEMS).index(p["mem"]), p["start"]))

    def debuglink_names(self):
        """The VERSION board= values that mean this board: board_t's name (or each build option value's), the
        older names in debuglink_aliases, and the id."""
        names = [lit for lit, _ in self.source_names if lit] + self.option_board_names()
        names += self.data.get("debuglink_aliases", []) + [self.id]
        return list(dict.fromkeys(names))

    def stub(self):
        """The board's profile for its platform's stub (platform.toml board_stub.tool), with what other files say.
        stubtool (the HR_C7000 universal stub): the power latch and key from pins.h when the stub must hold the radio
        on (a soft power key), else none; the status LEDs from pins.h (PIN_LED_RED, PIN_LED_GREEN), else none. f4stub
        (the STM32F4, GD32F30x and AT32F43x stubs): the bootloader's end from APP_BASE, and where the board names an SPI
        flash, its pins from pins.h and the crystal from HSE_VALUE. None without a profile."""
        s = self.data["flash"].get("stub")
        bs = self.platform.data.get("board_stub")
        if s is None or bs is None:
            return None
        out = {"tool": bs["tool"], "id": s["id"], "tested": s["tested"]}
        if bs["tool"] == "f4stub":
            out.update(boot_end=self.app_base, hse=None, spi=None, spi_nand=None, ram_end=bs.get("ram_end"))
            if "spi_nand" in s:
                n = s["spi_nand"]
                geo = getattr(self, "nand_geo", None)
                if geo and n["mb"] != geo[0] * geo[1] >> 20:
                    raise RegistryError("%s: [flash.stub] spi_nand mb = %d, but its spi_nand_t holds %d MB"
                                        % (self.id, n["mb"], geo[0] * geo[1] >> 20))
                out.update(spi_nand={"mb": n["mb"], "dual": bool(n.get("dual", False)),
                                     "page": geo[2] if geo else None,
                                     "cs": self.pins.get("PIN_NAND_CS"), "clk": self.pins.get("PIN_NAND_CLK"),
                                     "io0": self.pins.get("PIN_NAND_MOSI"), "io1": self.pins.get("PIN_NAND_MISO")})
        if "spi" in s:
            spi, af = s["spi"], bs.get("spi_af") or []
            pin = {k: self.pins.get(k) for k in F4_SPI_PINS}
            out.update(hse=int((self.mk.get("HSE_VALUE") or "0").rstrip("uUlL") or "0", 0), boot_end=self.app_base,
                       spi=dict(spi, af=af[spi["bus"] - 1] if 0 < spi["bus"] <= len(af) else None,
                                sck=pin["PIN_FLASH_SCK"], miso=pin["PIN_FLASH_MISO"], mosi=pin["PIN_FLASH_MOSI"],
                                cs=pin["PIN_FLASH_CS"], idle=[self.pins.get(n) for n in s.get("idle_cs", [])]))
        if "hold_power" in s:
            hold = s["hold_power"]
            out.update(latch=self.pins.get("PIN_POWER_LATCH", NO_PIN) if hold else NO_PIN,
                       key=self.pins.get("PIN_POWER_KEY", NO_PIN) if hold else NO_PIN, nand=s.get("nand", self.nand),
                       progmem=s["progmem"], stock_console=s.get("stock_console"), rom_entry=s.get("rom_entry"),
                       # the status LEDs the stub blinks: a pin the radio uses for something else must never be driven
                       led={"red": self.pins.get("PIN_LED_RED", NO_PIN), "green": self.pins.get("PIN_LED_GREEN", NO_PIN)})
            if "calibration" in s:
                out["calibration"] = s["calibration"]
            if "write_test" in s:		# start and end: the length defaults to 16 KB
                out["write_test"] = [s["write_test"], s["write_test"] + s.get("write_test_size", STUB_WRITE_TEST)]
        for k in ("uart", "bridge"):
            if k in s:
                out[k] = s[k]
        return out

    def map_areas(self):
        """[(start, end, name)] of the hal_flash_map_t areas the firmware stores in (empty ones left out). A field the
        C initializer leaves out is 0 there, as hal_flash_map_end reads it; openfw_flash, which the check lets a board
        leave out, is openfw_eeprom + OPENFW_FLASH_OFFSET."""
        m, out = self.flash_map, []
        if "openfw_eeprom" not in m:
            return out
        fl = m.get("openfw_flash", m["openfw_eeprom"] + OPENFW_FLASH_OFFSET)
        for name, lo, n in (("settings", m.get("settings_addr", 0), m.get("settings_size", 0)),
                            ("journal", m.get("journal_addr", 0), 2 * DATA_SECTOR),
                            ("open-firmware EEPROM image", m["openfw_eeprom"], 0x10000),
                            ("open-firmware flash image", fl, m.get("openfw_end", 0) - fl),
                            ("calibration", m.get("calibration_addr", 0), m.get("calibration_size", 0)),
                            ("native codeplug", m.get("native_addr", 0), m.get("native_size", 0)),
                            ("staging", m.get("staging_addr", 0), m.get("staging_size", 0)),
                            ("satellite data", m.get("satellite_addr", 0), m.get("satellite_size", 0))):
            if n > 0:
                out.append((lo, lo + n, name))
        return out

    def codeplug(self):
        """Where the codeplug lives, for the codeplug editor: the data flash address of the open-firmware image (the
        editor adds it on the wire), the end of the room for it and the DMR ID database, whether the radio takes a
        codeplug over TFTP (a staging area), and the names the radio reports on the debug link. None without a flash
        map."""
        m = self.flash_map
        if "openfw_eeprom" not in m or "openfw_end" not in m:
            return None
        return {"base": m["openfw_eeprom"], "end": m["openfw_end"], "tftp": "staging_addr" in m,
                "names": sorted(set(self.debuglink_names()))}

    @property
    def codec_slot(self):
        s = self.symbols
        if "__codec_slot" in s and "__codec_slot_end" in s:
            return (s["__codec_slot"], s["__codec_slot_end"])
        return None

    def window(self, lo, hi):
        s = self.symbols
        return (s[lo], s[hi]) if lo in s and hi in s else None

    def sector_name(self):
        return self.data["flash"].get("sectors", self.platform.data["default_sectors"])

    def sectors(self):
        """[(index, address, size)] the bootloader can erase, in its order: the platform geometry's sectors from the
        image up, or the application and the codec slot."""
        name = self.sector_name()
        if name == APP_SLOT:
            slot = self.codec_slot
            if slot is None:
                raise RegistryError("%s: [flash] sectors = %r needs __codec_slot and __codec_slot_end in a linker script"
                                    % (self.id, APP_SLOT))
            return [(0, self.app_base, slot[0] - self.app_base), (1, slot[0], slot[1] - slot[0])]
        geo = self.platform.data["sectors"].get(name)
        if geo is None:
            raise RegistryError("%s: [flash] sectors = %r is neither %r nor a geometry of platform/%s/platform.toml"
                                % (self.id, name, APP_SLOT, self.platform.id))
        return [tuple(s) for s in geo if s[1] >= self.app_base]

    def flash_end(self):
        s = self.sectors()
        return s[-1][1] + s[-1][2]

    def restore_end(self):
        """Where a restored original firmware may end: [flash] restore_end, else flash_end. The original firmware can be
        larger than flash_end, so a restore is checked against the part's own flash."""
        return self.data["flash"].get("restore_end", self.flash_end())

    def codec(self):
        """{"profile", "windows": [(addr, length)], "sources", "installed", "code"} for a codec in a linker slot, or
        None for a stock-file placement ([codec] stock, the SHA-256 of each stock file the codec merges from: rfoundry
        reads each file's windows from its stock-file tables, and the board's are their union)."""
        c = self.data.get("codec")
        if c is None or c.get("stock"):
            return None
        slot = self.codec_slot
        if slot is None or not c.get("profile"):
            raise RegistryError("%s: [codec] needs stock (a stock-file placement) or profile with a linker codec slot"
                                % self.id)
        return {"profile": c["profile"], "windows": [(slot[0], slot[1] - slot[0])], "sources": c.get("sources", []),
                "installed": c.get("installed", []), "code": slot[0]}

    def option_board_names(self):
        return [v["board_name"] for o in self.data.get("build_options", []) for v in o["values"]]

    def builds(self):
        """The images besides the default build: [(name, [make args])], one per non-default build option value."""
        out = []
        for o in self.data.get("build_options", []):
            for v in o["values"][1:]:
                out.append((v["id"], ["%s=%s" % (o["name"], v["id"])]))
        return out

    def ci_extra(self):
        return [(e["name"], list(e["make"])) for e in self.data.get("ci", {}).get("extra", [])]


def _read_toml(path):
    tl = _tomllib()
    with open(path, "rb") as f:
        try:
            return tl.load(f)
        except tl.TOMLDecodeError as e:
            raise RegistryError("%s: %s" % (os.path.relpath(path, ROOT), e))


def board_dirs(root=ROOT):
    """Every boards/<id>/ with a board.mk (a board the build knows)."""
    base = os.path.join(root, "boards")
    return sorted(d for d in os.listdir(base) if os.path.isfile(os.path.join(base, d, "board.mk")))


def load_platforms(root=ROOT):
    out = {}
    base = os.path.join(root, "platform")
    for p in sorted(os.listdir(base)):
        path = os.path.join(base, p, "platform.toml")
        if not os.path.isfile(path):
            continue
        data = _read_toml(path)
        validate(data, PLATFORM_SCHEMA, "platform/%s/platform.toml" % p)
        if data["id"] != p:
            raise RegistryError("platform/%s/platform.toml: id %r must be the directory name" % (p, data["id"]))
        out[p] = Platform(data)
    return out


def _layout(root, bid, mk):
    """The board's linker facts: the build's LDSCRIPT for the application region, every *.ld in its directory for the
    codec symbols (a configuration may switch scripts: they must agree)."""
    bdir = os.path.join(root, "boards", bid)
    ld = mk.get("LDSCRIPT")
    if not ld:
        raise RegistryError("boards/%s: no LDSCRIPT (the platform's default is boards/<id>/memory.ld)" % bid)
    if not mk.get("APP_BASE"):
        raise RegistryError("boards/%s/board.mk: no APP_BASE" % bid)
    # the Makefile's --defsym values: the image address, and the application's first byte after any BL2
    base = int(mk["APP_BASE"], 0)
    start = base + (int(mk["BOOT_SIZE"], 0) if mk.get("BOOT_STAGE") else 0)
    defs = {"__app_base": base, "__app_start": start}
    with open(os.path.join(root, ld), encoding="utf-8") as f:
        main = parse_ld(f.read(), defs)
    if "FLASH" not in main["memory"]:
        raise RegistryError("%s: no MEMORY FLASH region" % ld)
    org, length = main["memory"]["FLASH"]
    syms = {}
    for f in sorted(os.listdir(bdir)):
        if f.endswith(".ld"):
            with open(os.path.join(bdir, f), encoding="utf-8") as fh:
                for k, v in parse_ld(fh.read(), defs)["symbols"].items():
                    if syms.setdefault(k, v) != v:
                        raise RegistryError("boards/%s: %s differs between the linker scripts" % (bid, k))
    return {"flash": (org, org + length), "symbols": syms}


def load(root=ROOT, only=None):
    """{id: Board} for every board directory with a board.mk (or the ids in only). Fails on a missing or malformed
    board.toml."""
    platforms = load_platforms(root)
    out = {}
    dirs = board_dirs(root)
    for bid in only or ():
        if bid not in dirs:
            raise RegistryError("unknown board %r (known: %s)" % (bid, ", ".join(dirs)))
    for bid in (only or dirs):
        bdir = os.path.join(root, "boards", bid)
        path = os.path.join(bdir, "board.toml")
        if not os.path.isfile(path):
            raise RegistryError("boards/%s has a board.mk but no board.toml (docs/dev/adding-a-radio.md)" % bid)
        data = _read_toml(path)
        validate(data, BOARD_SCHEMA, "boards/%s/board.toml" % bid)
        if data["id"] != bid:
            raise RegistryError("boards/%s/board.toml: id %r must be the directory name" % (bid, data["id"]))
        mk = make_vars(root, bid, MAKE_VARS + tuple(o["name"] + "_VALUES" for o in data.get("build_options", [])))
        plat = platforms.get(mk.get("PLATFORM", ""))
        if plat is None:
            raise RegistryError("boards/%s: PLATFORM %r has no platform/<p>/platform.toml" % (bid, mk.get("PLATFORM")))
        srcs = [bdir] + shared_board_dirs(root, bid, mk)
        # .name = BOARD_T_NAME: the Makefile defines it from board.mk, so its value is the board's literal
        names = [(mk["BOARD_T_NAME"], None) if macro == "BOARD_T_NAME" and mk.get("BOARD_T_NAME") else (lit, macro)
                 for lit, macro in (board_t_names(bdir) or board_t_names(srcs))]
        out[bid] = Board(data, plat, mk, _layout(root, bid, mk), names,
                         board_pins(bdir, srcs[1:]),
                         # config/features.mk lists the switches a build rules out for every board (FONT_BIG on a
                         # narrow panel); the platform's config.mk adds its own (no USB on a platform without it);
                         # the board's reason wins for a switch both list
                         {**unsupported_reasons(os.path.join(root, "config", "features.mk")),
                          **unsupported_reasons(os.path.join(root, "platform", plat.id, "config.mk")),
                          **unsupported_reasons(os.path.join(bdir, "config.mk"))}, flash_map(bdir) or flash_map(srcs))
        out[bid].write_floor = write_floor(srcs)
        out[bid].volts = source_volts(srcs)
        out[bid].charging = source_charging(srcs)
        out[bid].nand_geo = nand_geometry(srcs) if out[bid].nand else None
        # features.mk adds what a board lacks the board.mk part for (FOTA without a staging area)
        nw = {**not_written_reasons(os.path.join(root, "config", "features.mk")),
              **not_written_reasons(os.path.join(root, "platform", plat.id, "config.mk")),
              **not_written_reasons(os.path.join(bdir, "config.mk"))}
        out[bid].not_written = {s: nw.get(s, "") for s in mk.get("BOARD_NOT_WRITTEN", "").split()}
        off = {**default_off_reasons(os.path.join(root, "platform", plat.id, "config.mk")),
               **default_off_reasons(os.path.join(bdir, "config.mk"))}
        out[bid].default_off = {s: off.get(s, "") for s in mk.get("BOARD_DEFAULT_OFF", "").split()}
    return out


# ---------------------------------------------------------------------------------------------------------------
# consistency

GALLERY_RE = re.compile(r"^\d+x\d+(i\d+(x\d+)?|m)?$")	# a display class tests/host/sim/ui_sim.c sim_geom_find() takes
UI_SIM = "tests/host/sim/ui_sim.c"


def gallery_classes(root=ROOT):
    """The display classes `make ui-gallery` renders (the names in ui_sim.c's sim_geoms table), or None without it."""
    path = os.path.join(root, UI_SIM)
    if not os.path.isfile(path):
        return None
    with open(path, encoding="utf-8") as f:
        m = re.search(r"sim_geoms\[\]\s*=\s*\{(.*?)\n\};", f.read(), re.S)
    return set(re.findall(r'\{\s*"([^"]+)"', m.group(1))) if m else set()


def gallery_geoms(root=ROOT):
    """{class: (width, height, bpp, inset left and right, inset top and bottom)} from ui_sim.c's sim_geoms table, or
    None without it."""
    path = os.path.join(root, UI_SIM)
    if not os.path.isfile(path):
        return None
    with open(path, encoding="utf-8") as f:
        m = re.search(r"sim_geoms\[\]\s*=\s*\{(.*?)\n\};", f.read(), re.S)
    rows = re.findall(r'\{\s*"([^"]+)",\s*(\d+),\s*(\d+),\s*(\d+),\s*(\d+),\s*(\d+),', m.group(1)) if m else []
    return {n: (int(w), int(h), int(bpp), int(i), int(itb)) for n, w, h, bpp, i, itb in rows}


def gfx_defs(mcu_defs):
    """The frame buffer a board builds: GFX_* from its MCU_DEFS (-DGFX_FB_BYTES=9600u), else gfx.h's defaults."""
    out = dict(GFX_DEFAULTS)
    for name, val in re.findall(r"-D(GFX_[A-Z_]+)=(\d+)[uU]?\b", mcu_defs or ""):
        if name in out:
            out[name] = int(val)
    return out


def gfx_problems(geom, gfx):
    """Why a board's frame buffer can't hold its panel's gallery class geom (width, height, bpp[, inset left and right,
    inset top and bottom]): rows, bytes, and the 16-color path for a 4 bpp class. With GFX_FB_SAFE_AREA the frame
    buffer holds the class's safe area only (hal_display_t fb_safe_area), a 16-color one."""
    w, h, bpp = geom[:3]
    inset, inset_tb = geom[3:5] if len(geom) >= 5 else (0, 0)
    out = []
    if gfx["GFX_MAX_ROWS"] < h:
        out.append("GFX_MAX_ROWS %d is under the panel's %d rows" % (gfx["GFX_MAX_ROWS"], h))
    if gfx["GFX_FB_SAFE_AREA"] and bpp == 4:
        sw, sh = w - 2 * inset, h - 2 * inset_tb
        need = (sw * bpp + 7) // 8 * sh
        if gfx["GFX_FB_BYTES"] < need:
            out.append("GFX_FB_BYTES %d is under the %d B the %dx%d safe area of a %dx%d %d bpp panel needs" %
                       (gfx["GFX_FB_BYTES"], need, sw, sh, w, h, bpp))
    elif gfx["GFX_FB_SAFE_AREA"]:
        out.append("GFX_FB_SAFE_AREA needs a 16-color panel (bpp 4), not %d bpp" % bpp)
    elif gfx["GFX_FB_BYTES"] < (w * bpp + 7) // 8 * h:
        out.append("GFX_FB_BYTES %d is under the %d B a %dx%d %d bpp panel needs" %
                   (gfx["GFX_FB_BYTES"], (w * bpp + 7) // 8 * h, w, h, bpp))
    if bpp == 4 and not gfx["GFX_INDEXED"]:
        out.append("a 16-color panel needs GFX_INDEXED=1")
    return out


def hardware_switches(root=ROOT):
    """{switch: what it needs}: the features of tests/hil/features.toml with a hardware field."""
    path = os.path.join(root, "tests", "hil", "features.toml")
    if not os.path.isfile(path):
        return {}
    feats = _read_toml(path).get("feature", {})
    return {e["switch"]: e["hardware"] for e in feats.values() if e.get("switch") and e.get("hardware")}


def codec_from_problems(bid, b, boards):
    """[codec] from: each board named exists, isn't this one, uses the same codec tool, has the same codec slot and
    code window start (the slot's code runs there, so its moved words are the same), and its modem SRAM table window
    lies inside this board's (the tables go to the donor's stock addresses). Then a slot built for it is a valid slot
    here, byte for byte."""
    out = []
    names = (b.data.get("codec") or {}).get("from", [])
    if len(set(names)) != len(names):
        out.append("codec.from lists each board once")
    for other in names:
        o = boards.get(other)
        if o is None or other == bid:
            out.append("codec.from %r is not another board" % other)
            continue
        otool = (o.data.get("codec") or {}).get("tool")
        if otool != b.data["codec"]["tool"]:
            out.append("codec.from %r: another codec tool (%s)" % (other, otool))
            continue
        run, orun = b.window("__codec_run_lo", "__codec_run_hi"), o.window("__codec_run_lo", "__codec_run_hi")
        tab, otab = b.window("__codec_tab_lo", "__codec_tab_hi"), o.window("__codec_tab_lo", "__codec_tab_hi")
        if b.codec_slot is None or b.codec_slot != o.codec_slot or run is None or orun is None or run[0] != orun[0]:
            out.append("codec.from %r: the codec slot and the code window's start must be the same on both" % other)
        if run and orun and run[1] - run[0] < orun[1] - orun[0]:
            out.append("codec.from %r: its code window (0x%X bytes) is bigger than this board's" % (other, orun[1] - orun[0]))
        if tab is None or otab is None or not (tab[0] <= otab[0] and otab[1] <= tab[1]):
            out.append("codec.from %r: its table window must lie inside this board's (__codec_tab_lo/hi)" % other)
    return out


def hardware_problems(bid, unsupported, unconfirmed, built, hw, no_room=()):
    """A board's hardware switches that read "off by default": each must be built (built: switch -> "y"/"n"), listed in
    BOARD_UNSUPPORTED or BOARD_NOT_WRITTEN (unsupported: both, with their reasons), in MAXIMAL_SKIP or BOARD_DEFAULT_OFF (no_room: written,
    but the radio has no room for it beside its other features; config.mk says why), or, while the fact is unknown, in
    board.toml [hardware] unconfirmed. That one in either list is also off by default is listed_off_problems' check."""
    out = []
    for s, what in sorted(hw.items()):
        on, gone = built.get(s) == "y", s in unsupported
        if s in unconfirmed:
            if on or gone:
                out.append("boards/%s/board.toml: hardware.unconfirmed %s, but the board %s: drop the entry"
                           % (bid, s, "builds it" if on else "lists it in BOARD_UNSUPPORTED or BOARD_NOT_WRITTEN"))
        elif not on and not gone and s not in no_room:
            out.append("boards/%s: %s needs %s and is off by default: build it (config.mk CONFIG_%s ?= y) if the "
                       "radio has it and the code is written; BOARD_NOT_WRITTEN += %s  # <what isn't written> if "
                       "the radio has it but the code isn't; MAXIMAL_SKIP if it is written but doesn't fit; else "
                       "BOARD_UNSUPPORTED += %s  # <the reason, from the hardware spec>. A fact no source has yet goes "
                       "in board.toml [hardware] unconfirmed" % (bid, s, what, s, s, s))
    for s in sorted(set(unconfirmed) - set(hw)):
        out.append("boards/%s/board.toml: hardware.unconfirmed %s is not a hardware switch (tests/hil/features.toml)"
                   % (bid, s))
    return out


def write_test_problems(start, nand, spi_size, areas, protect, floor=0, size=STUB_WRITE_TEST):
    """Why [flash.stub] write_test can't be the stub's data flash test region [start, start + size): a NAND
    (never written by the stub tool), a negative offset, below the board's write floor (the radio's own data), off the
    sector boundaries, past the chip (an address past it wraps to a low one), or over an area of the flash map or a
    protected region. areas: Board.map_areas(); protect: the data entries; floor: write_floor()."""
    if size <= 0 or size % DATA_SECTOR:
        return ["size is not a positive multiple of 0x%X" % DATA_SECTOR]
    end = start + size
    if nand:
        return ["the data memory is a NAND, which the stub tool never writes"]
    out = []
    if start < 0:
        out.append("a negative offset")
    elif start < floor:
        out.append("below the write floor 0x%X (the radio's own data)" % floor)
    if start % DATA_SECTOR:
        out.append("not on a 0x%X sector boundary" % DATA_SECTOR)
    if end > spi_size:
        out.append("ends past the data flash ([flash] backup spi_size 0x%X)" % spi_size)
    for lo, hi, what in areas + [(p["start"], p["end"], "the protected region " + p["what"]) for p in protect]:
        if lo < end and start < hi:
            out.append("overlaps %s (0x%X-0x%X)" % (what, lo, hi))
    return out


def protect_problems(entries, mems, owned=(), cite=True):
    """Why a board's [[flash.protect]] entries can't stand: a memory the board lacks, an empty or reversed range, one
    past the memory's end or off its erase boundaries, an overlap with another entry, or with flash the firmware owns
    (owned: [(mem, start, end, what)], the application and the codec slot), which every install would then be refused.
    mems: Board.memories(). cite: the board has a hardware page, so each what cites its section."""
    out = []
    for i, p in enumerate(entries):
        m, lo, hi = p["mem"], p["start"], p["end"]
        tag = "flash.protect[%d] (%s 0x%X-0x%X)" % (i, m, lo, hi)
        if m not in mems:
            out.append("%s: the board has no %s (it has %s)" % (tag, PROTECT_MEMS[m], ", ".join(sorted(mems))))
            continue
        size, step = mems[m]
        if not 0 <= lo < hi:
            out.append("%s: start must be below end (end is exclusive)" % tag)
            continue
        if hi > size:
            out.append("%s: past the end of the %s (0x%X bytes)" % (tag, PROTECT_MEMS[m], size))
        bounds = (lambda a: a % step == 0) if isinstance(step, int) else (lambda a: a in step or a == size)
        if not (bounds(lo) and bounds(hi)):
            out.append("%s: start and end must be on the %s's erase boundaries (%s)" % (
                tag, PROTECT_MEMS[m], "0x%X" % step if isinstance(step, int) else "its sectors"))
        if not p["what"].strip():
            out.append("%s: what names the data" % tag)
        elif cite and not re.search(r"\(.*\d.*\)", p["what"]):
            out.append("%s: what names the data and cites the spec section, e.g. \"factory calibration "
                       "(hardware-<radio>.md 6.1)\"" % tag)
        for q in entries[:i]:
            if q["mem"] == m and q["start"] < hi and lo < q["end"]:
                out.append("%s overlaps the entry for %s 0x%X-0x%X" % (tag, m, q["start"], q["end"]))
        for om, olo, ohi, what in owned:
            if om == m and olo < hi and lo < ohi:
                out.append("%s overlaps %s (0x%X-0x%X), which every install writes" % (tag, what, olo, ohi))
    return out


def variant_problems(bid, d, boards, bad):
    """Reports through bad() what is wrong with [hardware] variants: a pattern and a check text to read the code by, unique codes, at least one the board's
    own image runs, and every runs naming a board and that board's build option values."""
    hw = d["hardware"]
    vs = hw.get("variants", [])
    if not vs:
        if "variant_pattern" in hw or "variant_check" in hw:
            bad("hardware.variant_pattern and variant_check go with hardware.variants")
        return
    if "variant_pattern" not in hw or "variant_check" not in hw:
        bad("hardware.variants needs variant_pattern (how the code is read) and variant_check (how a user reads it)")
    else:
        try:
            if re.compile(hw["variant_pattern"]).groups < 1:
                bad("hardware.variant_pattern needs a group: the code")
        except re.error as e:
            bad("hardware.variant_pattern: %s" % e)
    codes = [v["code"] for v in vs]
    if len(set(codes)) != len(codes):
        bad("hardware.variants names a code twice")
    ids = [u for v in vs for u in v.get("usb_ids", [])]
    for u in ids:
        if not re.fullmatch(r"[0-9A-F]{4}:[0-9A-F]{4}", u):
            bad("hardware.variants usb_ids: %r is not VVVV:PPPP in upper-case hex" % u)
    if len(set(ids)) != len(ids):
        bad("hardware.variants: a USB id names two variants (or one twice)")
    if not any(v.get("runs", {}).get("board") == bid and v.get("level") == "supported" for v in vs) \
            and d["status"]["level"] == "supported":
        bad("hardware.variants: a supported board needs a supported variant that runs its image (runs.board = %r)" % bid)
    if not any(v.get("runs", {}).get("board") == bid for v in vs):
        bad("hardware.variants: none runs this board's image (runs.board = %r)" % bid)
    of = d.get("variant_of")
    if of and (of not in boards or not any(v.get("runs", {}).get("board") == bid
                                           for v in boards[of].data["hardware"].get("variants", []))):
        bad("variant_of: %r is no board with a variant that runs this board's image" % of)
    for v in vs:
        runs = v.get("runs")
        if "blocked" in v and not runs:
            bad("hardware.variants %s: blocked goes with runs (a variant no image runs can't be installed anyway)" % v["code"])
        if not runs:
            if "level" in v or "notice" in v or "confirm" in v:
                bad("hardware.variants %s: level, notice and confirm go with runs (a variant no image runs is not "
                    "supported)" % v["code"])
            continue
        if "level" not in v:
            bad("hardware.variants %s: runs needs a level" % v["code"])
        elif v["level"] != "supported" and not v.get("notice"):
            bad("hardware.variants %s: a level below supported needs a notice (what doesn't work yet)" % v["code"])
        if "confirm" in v and (v.get("blocked") or not v["confirm"]["points"]):
            bad("hardware.variants %s: confirm needs points, and a blocked variant is never installed" % v["code"])
        other = boards.get(runs["board"])
        if other is None:
            bad("hardware.variants %s: runs.board %r is no board" % (v["code"], runs["board"]))
            continue
        opts = {o["name"]: [x["id"] for x in o["values"]] for o in other.data.get("build_options", [])}
        for n, val in runs.get("options", {}).items():
            if val not in opts.get(n, []):
                bad("hardware.variants %s: %s=%s is not a build option value of %s" % (v["code"], n, val, runs["board"]))


def ymodem_problems(fl, b):
    """[flash.ymodem]: only on its family, and consistent with the board's map."""
    y = fl.get("ymodem")
    if y is None:
        return []
    out = []
    if fl["family"] != "usb-ymodem":
        out.append("[flash.ymodem] is for family usb-ymodem, not %s" % fl["family"])
    if not (0 <= y["vid"] <= 0xFFFF and 0 <= y["pid"] <= 0xFFFF):
        out.append("flash.ymodem vid and pid are 16-bit")
    if y["load_base"] != b.app_base:
        out.append("flash.ymodem load_base 0x%08X is not where the image starts (APP_BASE 0x%08X)"
                   % (y["load_base"], b.app_base))
    if not b.platform.data["flash_base"] <= y["read_base"] <= b.app_base:
        out.append("flash.ymodem read_base 0x%08X is outside the flash below the image" % y["read_base"])
    if len(y["image"]) != 2 or not 0 < y["image"][0] <= y["image"][1] <= b.flash_end() - y["load_base"]:
        out.append("flash.ymodem image is [smallest, largest] bytes, within the flash from load_base")
    if len(y["sp"]) != 2 or not y["sp"][0] < y["sp"][1]:
        out.append("flash.ymodem sp is [lowest, past the highest] initial stack pointer")
    if not y["models"] or len({m["name"] for m in y["models"]}) != len(y["models"]):
        out.append("flash.ymodem models lists each model string once, at least one")
    for m in y["models"]:
        if m["length_bytes"] not in (1, 2) or not 0 < m["chunk"] < 1 << (8 * m["length_bytes"]):
            out.append("flash.ymodem models %s: length_bytes 1 or 2, chunk fits it" % m["name"])
    if not y["loaders"] or not y["firmware"]:
        out.append("flash.ymodem loaders and firmware list at least one accepted name or prefix")
    both = set(y["loaders"]) & set(y["refuse_loaders"])
    if both:
        out.append("flash.ymodem: %s is both accepted and refused" % ", ".join(sorted(both)))
    if any(not why.strip() for why in list(y["refuse_loaders"].values()) + list(y.get("refuse_firmware", {}).values())):
        out.append("flash.ymodem: every refused name says why")
    clash = [p for p in y["firmware"] for r in y.get("refuse_firmware", {}) if p.startswith(r) or r.startswith(p)]
    if clash:
        out.append("flash.ymodem firmware %s overlaps a refused prefix" % ", ".join(sorted(set(clash))))
    return out


def check(root=ROOT):
    """Every problem found, as strings (empty: the registry is consistent)."""
    problems = []
    try:
        boards = load(root)
    except RegistryError as e:
        return [str(e)]
    hw = hardware_switches(root)
    stub_ids, orders, tocalls = {}, {}, {}
    classes = gallery_classes(root)
    geoms = gallery_geoms(root) or {}
    for bid, b in boards.items():
        d = b.data
        where = "boards/%s/board.toml" % bid

        def bad(msg):
            problems.append("%s: %s" % (where, msg))
        for s, why in b.unsupported.items():
            if not why:
                problems.append("boards/%s/config.mk: BOARD_UNSUPPORTED %s has no reason: one switch a line, "
                                "BOARD_UNSUPPORTED += %s  # <reason>" % (bid, s, s))
        problems += not_written_problems(bid, b)
        # not written yet counts as left off on purpose, as unsupported does
        listed = {**b.unsupported, **b.not_written}
        names = sorted(set(listed) | set(b.default_off) | set(hw))
        if names:
            try:
                mv = make_vars(root, bid, ["CONFIG_" + s for s in names] + ["MAXIMAL_SKIP"])
                # written but too big for the radio beside its other features (MAXIMAL_SKIP) is left off on purpose too
                no_room = mv.pop("MAXIMAL_SKIP", "").split()
                built = {k[len("CONFIG_"):]: v for k, v in mv.items()}
            except RegistryError as e:
                problems.append(str(e))
            else:
                problems += listed_off_problems(bid, listed, built)
                if b.default_off:
                    problems += default_off_problems(bid, b, built)
                if hw:
                    # off by default with a reason users read (BOARD_DEFAULT_OFF) is left off on purpose too
                    problems += hardware_problems(bid, listed, d["hardware"].get("unconfirmed", {}), built, hw,
                                                  tuple(no_room) + tuple(b.default_off))
        for k, p in d.get("docs", {}).items():
            if not os.path.isfile(os.path.join(root, p)):
                bad("docs.%s %s doesn't exist" % (k, p))
        variant_problems(bid, d, boards, bad)
        for lk in d.get("looks", []):
            for n in [lk["name"]] + lk.get("also", []):
                if n not in d["also"]:
                    bad("looks %s: %r is not in also" % (lk["id"], n))
        stamp_problems(d, bad)
        nor = flash_parts(root)[0]
        for j in d.get("hil", {}).get("flash_jedec", []):
            if not re.fullmatch(r"[0-9A-F]{6}", j):
                bad("hil.flash_jedec %r is not six hex digits (maker, type, capacity)" % j)
            elif (int(j[0:2], 16), int(j[2:4], 16)) not in nor:
                bad("hil.flash_jedec %s: its family isn't in drivers/flash/flash_parts.h: add it there" % j)
        if b.family["update_mode"] and not d["flash"]["bootloader"]["steps"]:
            bad("flash.bootloader.steps is empty: the web flasher walks the user into the %s update mode with them"
                % b.family["update_mode"])
        hold = d["flash"]["bootloader"].get("hold", [])
        if hold:
            names = key_names(root, bid, b.mk)
            if len(set(hold)) != len(hold):
                bad("flash.bootloader.hold names a key twice")
            if names is None:
                bad("flash.bootloader.hold: no key enum (an enum ending in KEY_COUNT) in the board's headers")
            elif set(hold) - names:
                bad("flash.bootloader.hold: %s is not a key of the board (its keys: %s)"
                    % (", ".join(sorted(set(hold) - names)), ", ".join(sorted(names))))
        if d.get("part_of") is not None and d["part_of"] not in boards:
            bad("part_of %r is not a board" % d["part_of"])
        if not b.source_names:
            bad("no board_t definition with .name in boards/%s/*.c" % bid)
        if d["order"] in orders:
            bad("order %d is also the %s's" % (d["order"], orders[d["order"]]))
        orders.setdefault(d["order"], bid)
        # "0" is the host tests' (no radio); the registry lists each character with its radio, so one never moves
        if not re.fullmatch(r"[1-9A-Z]", d["aprs_tocall"]):
            bad("aprs_tocall %r: one character, 1-9 or A-Z" % d["aprs_tocall"])
        elif d.get("part_of") is not None:
            # a second SoC is part of its radio: the radio's character, not one of its own
            if d["part_of"] in boards and d["aprs_tocall"] != boards[d["part_of"]].data.get("aprs_tocall"):
                bad("aprs_tocall %r: a part_of board has its radio's (%s)" % (d["aprs_tocall"], d["part_of"]))
        elif d["aprs_tocall"] in tocalls:
            bad("aprs_tocall %r is also the %s's" % (d["aprs_tocall"], tocalls[d["aprs_tocall"]]))
        else:
            tocalls[d["aprs_tocall"]] = bid
        fm = b.flash_map
        # a board that is part_of another (a second SoC) keeps no codeplug and draws no screen: the radio's main board
        # does both, so the codeplug and frame buffer checks are its
        part = d.get("part_of") is not None
        if not part and b.codeplug() is None:
            bad("no hal_flash_map_t with openfw_eeprom and openfw_end in boards/%s/*.c" % bid)
        elif not part and fm.get("openfw_flash", fm["openfw_eeprom"] + OPENFW_FLASH_OFFSET) - fm["openfw_eeprom"] \
                != OPENFW_FLASH_OFFSET:
            bad("hal_flash_map_t openfw_flash isn't openfw_eeprom + 0x%X (the codeplug editor assumes it)"
                % OPENFW_FLASH_OFFSET)
        elif not part:
            # the code builds these in where it has no map (core/codeplug), and the DMR ID database's areas always
            built = openfw_bases(b.mk.get("MCU_DEFS"))
            if built != (fm["openfw_eeprom"], fm.get("openfw_flash", fm["openfw_eeprom"] + OPENFW_FLASH_OFFSET)):
                bad("board.mk CODEPLUG_OPENFW_EEPROM_BASE / _FLASH_BASE (0x%X, 0x%X; 0 and 0x20000 when not set) aren't "
                    "the flash map's openfw_eeprom / openfw_flash" % built)
            mem = b.memories()
            why = iddb_room_problem(iddb_room(fm), (mem.get("nand") or mem.get("data") or (0,))[0],
                                    d.get("iddb_small"))
            if why:
                bad(why)
        for lit, macro in b.source_names:
            if macro and not d.get("build_options"):
                bad("board_t .name is the macro %s: name its values in [[build_options]] board_name" % macro)
        if not GALLERY_RE.match(d["hardware"]["gallery"]):
            bad("hardware.gallery %r is not a display class (WxH, WxHiN, WxHiNxM, WxHm)" % d["hardware"]["gallery"])
        elif classes is not None and d["hardware"]["gallery"] not in classes:
            # the site links docs/ux/screens/<class>/, which only the classes in sim_geoms get
            bad("hardware.gallery %r is not in %s sim_geoms (make ui-gallery renders only those)"
                % (d["hardware"]["gallery"], UI_SIM))
        if d["hardware"]["gallery"] in geoms and not part:
            # the gallery renders the panel the radio draws; the build's frame buffer (board.mk MCU_DEFS) must hold it
            for why in gfx_problems(geoms[d["hardware"]["gallery"]], gfx_defs(b.mk.get("MCU_DEFS"))):
                bad("board.mk MCU_DEFS: %s (hardware.gallery %s)" % (why, d["hardware"]["gallery"]))
        fl = d["flash"]
        try:
            secs = b.sectors()
            codec = b.codec()
        except RegistryError as e:
            problems.append(str(e))
            continue
        base = b.platform.data["flash_base"]
        owned = [("progmem", b.app_base - base, b.app_region[1] - base, "the application")]
        if b.codec_slot:
            owned.append(("progmem", b.codec_slot[0] - base, b.codec_slot[1] - base, "the codec slot"))
        for why in protect_problems(b.protect, b.memories(), owned, cite="hardware" in d.get("docs", {})):
            bad(why)
        for (_, a0, s0), (_, a1, _) in zip(secs, secs[1:]):
            if a0 + s0 > a1:
                bad("flash sectors overlap or are out of order at 0x%08X" % a1)
        if not secs or secs[0][1] != b.app_base:
            bad("no sector of %s starts where the image does (linker FLASH origin%s), 0x%08X"
                % (b.sector_name(), " minus the BL2" if b.bl2 else "", b.app_base))
        if b.app_base <= b.platform.data["flash_base"]:
            bad("the image starts at 0x%08X, at or below the platform's flash_base: nothing is protected" % b.app_base)
        if codec is not None:
            for a, n in codec["windows"]:
                if a < b.app_region[1] or a + n > b.flash_end():
                    bad("codec window 0x%08X+0x%X is outside the flash the linker script keeps free (0x%08X..0x%08X)"
                        % (a, n, b.app_region[1], b.flash_end()))
        dc = d.get("codec", {})
        cst = dc.get("stock")
        if cst is not None:
            if not cst or len(set(cst)) != len(cst):
                bad("codec.stock lists each stock file once, at least one")
            if any(not re.fullmatch(r"[0-9a-f]{64}(@[a-z0-9]+)?", h) for h in cst):
                bad("codec.stock entries are SHA-256 digests (64 lowercase hex digits; '@board' after a file placed differently on that board)")
            for k in ("profile", "sources"):
                if k in dc:
                    bad("codec.%s comes from the stock files' profiles when codec.stock is set" % k)
        if dc and not os.path.isfile(os.path.join(root, "tools", dc["tool"] + ".py")):
            bad("codec.tool tools/%s.py doesn't exist" % dc["tool"])
        if codec is not None and not codec["profile"].startswith(bid + "-"):
            bad("codec.profile %r must start with %r: the firmware reports <id>-<stock tag> (RFOUNDRY_BOARD_ID)"
                % (codec["profile"], bid + "-"))
        for problem in codec_from_problems(bid, b, boards):
            bad(problem)
        for sym in b.platform.data["codec_symbols"]:
            if sym not in b.symbols:
                bad("the linker scripts define no %s (platform/%s/platform.toml codec_symbols)" % (sym, b.platform.id))
        for need in b.family["needs"]:
            if b.get(need) is None:
                bad("family %s needs %s" % (fl["family"], need))
        if "dfu" in fl and "flash.dfu" not in b.family["needs"]:
            bad("[flash.dfu] is for a family that needs it (%s)"
                % ", ".join(f for f, v in FAMILIES.items() if "flash.dfu" in v["needs"]))
        if "dfu" in fl and (not re.fullmatch(r"[0-9a-f]{64}", fl["dfu"]["key_sha256"])
                            or not re.fullmatch(r"[0-9A-F]{8}", fl["dfu"]["key_prefix"])):
            bad("flash.dfu key_sha256 is 64 lower-case hex digits, key_prefix 8 upper-case")
        for why in ymodem_problems(fl, b):
            bad(why)
        ov = fl.get("original_version")
        if ov is not None:
            if "dfu" not in fl:
                bad("flash.original_version read %s talks to the DFU device: it needs [flash.dfu]" % ov["read"])
            if not ov["major"] or any(not re.fullmatch(r"[0-9]{2}", m) for m in ov["major"]):
                bad('flash.original_version major is a table of two-digit major versions ("06" = "<choice>")')
            # the option and its choices are the board's hal_hwopt_t labels, as the debug link lists them
            text = "".join(t for _, t in _c_sources(os.path.join(root, "boards", bid)))
            for label in [ov["hwopt"]] + sorted(set(ov["major"].values())):
                if '"%s"' % label not in text:
                    bad("flash.original_version: %r is no hardware option or choice in boards/%s/*.c" % (label, bid))
        ob = fl.get("original_backup")
        if ob is not None:
            if ov is None:
                bad("flash.original_backup tells the devices apart by [flash.original_version] interface: it needs it")
            if not ob["info"] or any(not re.fullmatch(r"[0-9A-F]{2}", c, re.I) for c in ob["info"]):
                bad("flash.original_backup info lists two-digit hex block codes")
            if not 0 < ob["mirror"] <= 0xFFFF:
                bad("flash.original_backup mirror is one control transfer: 1..0xFFFF")
            if ob["spi"] % 1024 or ob["quick"] % 1024 or ob["loader_spi"] % 1024 or not 0 < ob["quick"] <= ob["spi"]:
                bad("flash.original_backup spi, quick and loader_spi are whole 1 KB blocks, quick at most spi")
            if ob["spi"] > fl["backup"]["spi_size"]:
                bad("flash.original_backup spi is more than the board's SPI flash (backup.spi_size)")
        stub = fl.get("stub")
        bs = b.platform.data.get("board_stub")
        if stub is not None:
            if bs is None:
                bad("[flash.stub] is a board profile of its platform's stub: platform %s takes none (board_stub)"
                    % b.platform.id)
            else:
                for k in bs["keys"]:
                    if k not in stub:
                        bad("flash.stub needs %s on platform %s (platform.toml board_stub.keys)" % (k, b.platform.id))
                for k in set(stub) - {"id", "tested"} - set(bs["keys"]) - set(bs["optional"]):
                    bad("flash.stub %s is not a key of the %s stub (platform.toml board_stub)" % (k, bs["tool"]))
                wt = stub.get("write_test")
                if "write_test_size" in stub and wt is None:
                    bad("flash.stub write_test_size needs write_test")
                if wt is not None:
                    for why in write_test_problems(wt, b.nand, b.data["flash"]["backup"]["spi_size"], b.map_areas(),
                                                   [p for p in b.protect if p["mem"] == "data"], b.write_floor,
                                                   stub.get("write_test_size", STUB_WRITE_TEST)):
                        bad("flash.stub write_test 0x%X: %s" % (wt, why))
                cal = stub.get("calibration")
                if cal is not None and set(cal) not in ({"area", "page_id"}, {"data"}, {"progmem", "nand", "magic"}):
                    bad("flash.stub calibration is {area, page_id} or {data} (a data flash) or {progmem, nand, magic} (a NAND)")
                spi = b.data["flash"]["backup"]["spi_size"]
                if cal is not None and "data" in cal and (cal["data"] % 0x1000 or not 0 <= cal["data"] <= spi - 0x1000):
                    bad("flash.stub calibration data 0x%X is not a 4 KB sector of the data flash (0x%X bytes)" % (cal["data"], spi))
                if cal is not None and ("nand" in cal) != b.nand:
                    bad("flash.stub calibration names %s, but the data memory is %s" % ("the NAND" if "nand" in cal else "a data flash",
                        "a NAND" if b.nand else "a data flash"))
                # ids are per stub: each stub has its own table of boards
                if stub["id"] == STUB_TEST_ID:
                    bad("flash.stub id 0x%02X is reserved for the stub tools' test profiles" % STUB_TEST_ID)
                elif (bs["tool"], stub["id"]) in stub_ids:
                    bad("flash.stub id %d is also the %s's" % (stub["id"], stub_ids[(bs["tool"], stub["id"])]))
                else:
                    stub_ids[(bs["tool"], stub["id"])] = bid
            if "nand" in stub and (not stub["nand"] or b.nand):
                bad("flash.stub nand is only for a board with SPI NAND and no %s in BOARD_DIRS (else it follows "
                    "BOARD_DIRS)" % NAND_DRIVER)
            nb = fl.get("nand_blocks")
            if nb is not None and not (b.nand and getattr(b, "nand_geo", None)):
                bad("flash.nand_blocks is for a board with a spi_nand_t in its sources")
            elif nb is not None and nb < b.nand_geo[1]:
                bad("flash.nand_blocks (%d) is below the spi_nand_t's blocks (%d): it is the largest part fitted"
                    % (nb, b.nand_geo[1]))
            if stub.get("bridge") and d.get("part_of") is None:
                bad("flash.stub bridge is for a board that is part_of another (its second receiver)")
            if stub.get("hold_power") and not {"PIN_POWER_LATCH", "PIN_POWER_KEY"} <= set(b.pins):
                bad("flash.stub hold_power needs PIN_POWER_LATCH and PIN_POWER_KEY in boards/%s/pins.h" % bid)
            if "spi" in stub:
                prof = b.stub()
                for k in F4_SPI_PINS + tuple(stub.get("idle_cs", [])):
                    if not isinstance(b.pins.get(k), str):
                        bad("flash.stub spi needs %s in boards/%s/pins.h as GPIOx, GPIO_PIN_n" % (k, bid))
                if prof["spi"]["af"] is None:
                    bad("flash.stub spi bus %d has no alternate function in platform.toml board_stub.spi_af"
                        % stub["spi"]["bus"])
                if prof["hse"] <= 0:
                    bad("flash.stub spi: the board record needs the crystal in Hz, HSE_VALUE in board.mk (not measured)")
                if stub["spi"]["mode"] not in range(4):
                    bad("flash.stub spi mode is 0 to 3")
        if b.bl2 and len(b.bl2[1]) != 4:
            bad("board.mk BOOT_SIGNATURE is the BL2's first word: 4 bytes")
        # board.mk declares the options and their values (the build checks a value against them); board.toml adds
        # only the words: both must name the same values in the same order (the first is the default)
        if [o["name"] for o in d.get("build_options", [])] != (b.mk.get("BUILD_OPTIONS") or "").split():
            bad("board.mk BUILD_OPTIONS is %r; [[build_options]] names %s"
                % (b.mk.get("BUILD_OPTIONS"), [o["name"] for o in d.get("build_options", [])]))
        for o in d.get("build_options", []):
            ids, mk_ids = [v["id"] for v in o["values"]], (b.mk.get(o["name"] + "_VALUES") or "").split()
            if len(ids) < 2:
                bad("build option %s needs at least two values (the first is the default)" % o["name"])
            elif ids != mk_ids:
                bad("build option %s: board.toml has the values %s, board.mk %s_VALUES %s"
                    % (o["name"], ids, o["name"], mk_ids))
            pats = [(v["id"], v["stock_pattern"]) for v in o["values"] if "stock_pattern" in v]
            if pats:
                for vid, pat in pats:
                    try:
                        re.compile(pat)
                    except re.error as e:
                        bad("build option %s value %s: stock_pattern %r: %s" % (o["name"], vid, pat, e))
                        pats = []
                for ver in d["flash"]["stock_versions"] if pats else []:
                    hits = [vid for vid, pat in pats if re.fullmatch(pat, ver)]
                    if len(hits) != 1:
                        bad("build option %s: stock version %r matches %s of the values' stock_pattern, not exactly one"
                            % (o["name"], ver, hits or "none"))
        # the web flasher matches these in JavaScript: only syntax both languages read the same
        for where, pat in [("build option %s value %s" % (o["name"], v["id"]), v["stock_pattern"])
                            for o in d.get("build_options", []) for v in o["values"] if "stock_pattern" in v]:
            if re.search(r"\(\?(?![:!=])|\\[AZzGQE]|\(\?<", pat):
                bad("%s: stock_pattern %r uses syntax JavaScript reads differently: plain groups, (?:, (?! and (?= only"
                    % (where, pat))
    if not problems:
        # the build view's names are the Makefile's: every build in full, the first one also in the first variant
        bv = build_view(boards, root)
        for bid, e in bv["boards"].items():
            for i, bl in enumerate(e["builds"]):
                for var in ["full"] + bv["variants"][1:2] * (i == 0):
                    vs = "" if var == "full" else "-" + var
                    args = bl["make"][1:] + ([] if var == "full" else ["VARIANT=" + var])
                    try:
                        mk = make_vars(root, bid, ["BUILD", "TARGET"], args)
                    except RegistryError as err:
                        problems.append(str(err))
                        continue
                    want = (bl["build_dir"].replace("{variant}", vs),
                            bl["image"].replace("{variant}", vs).replace("_install.bin", ".bin"))
                    if (mk.get("BUILD"), mk.get("TARGET", "") + ".bin") != want:
                        problems.append("%s %s: make names the build %s, %s.bin; the build view says %s, %s"
                                        % (bid, " ".join(args), mk.get("BUILD"), mk.get("TARGET"), *want))
    # check 6: one pin per toolchain, and no copy of it elsewhere that differs
    problems += pin_problems(root, load_platforms(root))
    # check 5: the radio survey's Port cells (a fixture tree without the survey has none to check)
    if os.path.isfile(os.path.join(root, registry_docs.SURVEY)):
        try:
            problems += registry_docs.survey(root, boards)[1]
        except registry_docs.DocsError as e:
            problems.append(str(e))
    if not problems:
        path = os.path.join(root, RFOUNDRY_JSON)
        try:
            with open(path, encoding="utf-8") as f:
                current = f.read() == dumps(rfoundry_view(boards))
        except OSError:
            current = False
        if not current:
            problems.append("%s is out of date: run tools/boards.py json --for rfoundry --out %s"
                            % (RFOUNDRY_JSON, RFOUNDRY_JSON))
    return problems


STAMP_MODEL_MAX = 15	# the image stamp's model field less its NUL (docs/spec/image-stamp.md)


def stamp_view(d):
    """What an installer stamps (docs/spec/image-stamp.md): {"default": the board's model, "looks": {look id: model},
    "identity": {update mode answer: model}}, or None when no look gives a model (the installers stamp nothing)"""
    looks = {lk["id"]: lk["model"] for lk in d.get("looks", []) if "model" in lk}
    if not looks:
        return None
    # detects_model: the radio finds its own model when the stamp is blank, so nothing settled stamps none
    return {"default": None if d.get("detects_model") else d["model"], "looks": looks,
            "identity": dict(d["flash"].get("anytone", {}).get("stamp", {}))}


def stamp_problems(d, bad):
    """The looks' models and the identity map: text the stamp holds, the map's keys answers the radio gives, its
    values the board's models"""
    looks = [lk for lk in d.get("looks", []) if "model" in lk]
    ident = d["flash"].get("anytone", {}).get("stamp", {})
    if not looks:
        if ident:
            bad("flash.anytone.stamp: no look gives a model, so nothing is stamped")
        return
    models = [d["model"]] + [lk["model"] for lk in looks]
    for m in models:
        if not 0 < len(m) <= STAMP_MODEL_MAX or not all(0x20 <= ord(c) < 0x7F for c in m):
            bad("model %r: the image stamp holds 1 to %d printable ASCII characters" % (m, STAMP_MODEL_MAX))
    if len(set(models)) != len(models):
        bad("looks: two looks stamp the same model (the board's own model included)")
    answers = {n for ns in d["flash"].get("anytone", {}).get("models", {}).values() for n in ns}
    for k, v in ident.items():
        if k not in answers:
            bad("flash.anytone.stamp: %r is not a model name in flash.anytone.models" % k)
        if v not in models:
            bad("flash.anytone.stamp: %r is not the board's model or a look's" % v)


# ---------------------------------------------------------------------------------------------------------------
# derived views

def rfoundry_view(boards):
    """What the flashing tools read (tools/rfoundry/rfoundry/registry.json): plain JSON, every address a number.
    Its keys are the attribute names of rfoundry.boards.Board, which reads it as is."""
    out = {}
    for bid, b in sorted(boards.items()):
        d, fl = b.data, b.data["flash"]
        codec = b.codec()
        dc = d.get("codec")
        dfu = fl.get("dfu")
        e = {
            "id": bid, "name": d["name"], "model": d["model"], "part_of": d.get("part_of"),
            # the image carries the stamp record (core/app/image_stamp.c, docs/spec/image-stamp.md): not a second SoC
            # that runs none of the radio core
            "image_stamp": "core/app" in b.mk.get("CORE_BASE_DIRS", "core/app").split(),
            "platform": b.platform.id, "platform_stubs": list(b.platform.data["stubs"]), "family": fl["family"],
            "link": b.link, "release": d["status"]["release"], "debuglink_names": b.debuglink_names(),
            # rom_base: the MCU flash's first byte (the platform's flash_base), where the open-firmware CPS's area 5
            # offsets start (docs/spec/open-firmware-cps.md 3)
            "rom_base": b.platform.data["flash_base"],
            "app_base": b.app_base, "flash_end": b.flash_end(), "restore_end": b.restore_end(),
            "app_region": list(b.app_region),
            "sectors": [list(s) for s in b.sectors()], "protected": [list(p) for p in b.protected],
            # [[flash.protect]]: what no tool erases or writes, by memory, offsets from the memory's start (rfoundry/protect.py)
            "protect": b.protect,
            "keep_codec_supported": fl["keep_codec"],
            "bl2": [b.bl2[0], b.bl2[1].hex()] if b.bl2 else None,
            # codec_tool None: the radio needs no codec in flash (no [codec]), so the codec has no id and no windows
            "codec_tool": dc["tool"] if dc else None, "codec_stock": list((dc or {}).get("stock", [])),
            # the boards whose codec this one runs too ([codec] from), preferred to its own stock files
            "codec_from": list((dc or {}).get("from", [])),
            # a stock-file placement has no id or windows here: rfoundry reads them from its stock-file tables
            "codec": {"id": codec["profile"] if codec else None,
                      "windows": [list(w) for w in codec["windows"]] if codec else None if dc else [],
                      "installed": (dc or {}).get("installed", []), "sources": (dc or {}).get("sources")},
            "codec_code": codec["code"] if codec else None,
            "codec_slot": list(b.codec_slot) if b.codec_slot else None,
            "codec_run": list(b.window("__codec_run_lo", "__codec_run_hi") or ()) or None,
            "codec_tables": list(b.window("__codec_tab_lo", "__codec_tab_hi") or ()) or None,
            "loader_id": fl["bootloader"].get("id"), "loader_keys": fl["bootloader"].get("keys"),
            "loader_sign": fl["bootloader"].get("sign", ""),
            # what rfoundry tells the user: how to reach the bootloader, where the stock files come from
            "bootloader_steps": list(fl["bootloader"].get("steps", [])), "stock_download": fl.get("stock_download"),
            "key_sha256": dfu["key_sha256"] if dfu else None, "key_prefix": dfu["key_prefix"] if dfu else None,
            "dfu_ids": [dfu["vid"], dfu["pid"]] if dfu else None,
            "dfu_string1": dfu["string1"] if dfu else None, "dfu_product": dfu["product"] if dfu else None,
            "dfu_layout": dfu.get("layout") if dfu else None,
            # a hardware option the original firmware's version settles (rfoundry/origversion.py), or None
            "original_version": fl.get("original_version"),
            # the backup before the install (origbackup.js), or None
            "original_backup": fl.get("original_backup"),
            "stub": b.stub(),
            # the vendor USB protocol's table (rfoundry/usbymodem.py), or None; the SPI flash size bounds its reads
            "ymodem": fl.get("ymodem"), "spi_size": fl["backup"]["spi_size"],
            # [hardware] variants: code -> [name, the board whose image it runs or None, why it is blocked or None,
            # its level, the notice shown before an install, what the user accepts before an install or None]; the
            # anytone-update family's model names per variant code
            "variants": {v["code"]: [v["name"], v.get("runs", {}).get("board"), v.get("blocked"), v.get("level"),
                                     v.get("notice"), v.get("confirm")] for v in d["hardware"].get("variants", [])},
            "anytone_models": {k: list(v) for k, v in fl.get("anytone", {}).get("models", {}).items()},
            "anytone_sets": {k: list(v) for k, v in fl.get("anytone", {}).get("sets", {}).items()},
            "anytone_hello": fl.get("anytone", {}).get("hello", "UPDATE"),
            "anytone_channels": fl.get("anytone", {}).get("channels", True),
            # the image stamp's models (stamp_view), or None
            "stamp": stamp_view(d),
            "build_options": d.get("build_options", []),		# rfoundry asks with the same words as the site
            # the radio types another open firmware's CPS radio info reports for this radio (board.toml [cps])
            "cps_radio_types": list(d.get("cps", {}).get("radio_types", [])),
        }
        out[bid] = e
    return {"format": "rfoundry-board-registry/2",
            "_about": "Generated by tools/boards.py json --for rfoundry from boards/*/board.toml, platform/*/platform.toml "
                      "and the boards' build files. Don't edit: change the sources and run it again.",
            "boards": out,
            # the SPI NAND parts the driver knows by ID: [maker, device, blocks of 128 KB] (nand_parts)
            "nand_parts": nand_parts()}


BUILD_FORMAT = "rfoundry-build-matrix/1"


def _names():
    """rfoundry/names.py, the one naming rule for build directories, images and release files. It imports nothing, so
    loading it doesn't load the generated registry."""
    sys.path.insert(0, os.path.join(ROOT, "tools", "rfoundry"))
    try:
        from rfoundry import names
    finally:
        sys.path.pop(0)
    return names


def build_view(boards, root=ROOT):
    """What a tool that builds from a checkout needs (docs/dev/board-registry.md "The build view"): every board with its
    platform, build options and release state, each build's make arguments and file names, and each platform's
    toolchain. A stable interface: a change that breaks a reader bumps BUILD_FORMAT."""
    names = _names()
    vdir = os.path.join(root, "config", "variants")
    variants = sorted(f[:-3] for f in os.listdir(vdir) if f.endswith(".mk")) if os.path.isdir(vdir) else []
    plats = {}
    for pid, pl in sorted(load_platforms(root).items()):
        tc = pl.data["toolchain"]
        plats[pid] = {"isa": pl.data["isa"], "cpu": pl.data["cpu"], "toolchain": tc["id"], "cc": tc["cc"],
                      "version": tc["version"],
                      "image": tc.get("image"), "install": tc["build"], "sha256": tc.get("sha256")}
    out = {}
    for bid, b in sorted(boards.items()):
        d = b.data
        opts = [(o["name"], [v["id"] for v in o["values"]]) for o in d.get("build_options", [])]
        builds = []
        for combo in _product(opts):
            chosen = dict(combo)
            builds.append({
                "options": chosen,
                "make": ["BOARD=" + bid] + ["%s=%s" % kv for kv in combo],
                "release": ["--board", bid] + [x for n, v in combo if v != dict(opts)[n][0]
                                               for x in ("--build-option", "%s=%s" % (n, v))],
                "image_id": names.image_id(bid, opts, chosen),
                "build_dir": names.build_dir(bid, opts, chosen, names.VARIANT),
                "image": names.build_image(bid, opts, chosen, names.VARIANT, bool(b.bl2)),
                "release_image": names.release_name(names.release_id(bid, opts, chosen, names.VARIANT), "{version}"),
                "release_manifest": names.release_name(names.release_id(bid, opts, chosen, names.VARIANT), "{version}",
                                                       "json"),
            })
        out[bid] = {
            "name": d["name"], "platform": b.platform.id, "release": d["status"]["release"],
            "released": d["status"]["release"] == "stable", "bl2": bool(b.bl2),
            "build_options": [{"name": n, "default": vals[0], "values": vals} for n, vals in opts],
            "builds": builds,
        }
    return {"format": BUILD_FORMAT, "variants": ["full"] + variants, "platforms": plats, "boards": out}


def _product(opts):
    """Every combination of option values, [(name, value), ...] each, the all-default one first."""
    combos = [[]]
    for n, vals in opts:
        combos = [c + [(n, v)] for c in combos for v in vals]
    return combos


def _site_flash(b):
    """A board's flash entry for the site (radios.json flash)."""
    d, fl = b.data, b.data["flash"]
    stub = fl.get("stub") or {}
    flash = {"backend": b.family["web"] or "none", "board": b.id, "family": fl["family"], "link": b.link,
             "bootloader": list(fl["bootloader"]["steps"]), "stock_versions": list(fl["stock_versions"]),
             # the keys to hold, by key name: the flasher marks them on the radio's picture (radiotop.js)
             "bootloader_hold": list(fl["bootloader"].get("hold", [])),
             # the image starts with a BL2 of this size, its first word this signature (board.mk BOOT_*)
             "bl2": {"size": b.bl2[0], "head": b.bl2[1].hex()} if b.bl2 else None,
             "stock_console": stub.get("stock_console"), "update_mode": b.family["update_mode"],
             "read_rate": stub.get("read_rate"), "codec_version": (d.get("codec") or {}).get("stock_version"),
             "build_options": json.loads(json.dumps(d.get("build_options", []))),
             # what no write may touch ([[flash.protect]], site/static/js/flasher/protect.js)
             "protect": b.protect}
    if "stock_download" in fl:
        flash["stock_download"] = fl["stock_download"]
    if "notice" in fl:
        flash["notice"] = fl["notice"]
    if fl.get("led_hints") is False:
        flash["led_hints"] = False
    if fl["bootloader"].get("banner") is False:
        flash["update_banner"] = False
    # what the screen shows, drawn for the web flasher's picture: in update mode (site/static/img/update/<board>.svg) and
    # with the original firmware running (site/static/img/normal/<board>.svg)
    for key, d in (("update_screen", "update"), ("stock_screen", "normal")):
        if os.path.isfile(os.path.join(ROOT, "site/static/img", d, f"{b.id}.svg")):
            flash[key] = f"static/img/{d}/{b.id}.svg"
    if stub:
        flash["stub_tested"] = stub["tested"]
    return flash


def site_view(boards, root=ROOT):
    """What the web site and the web flasher read (site/rfoundrysite/repo.py), in the boards' order. The radio entries keep
    the keys the pages' scripts use (site/data/radios.json). A board that is part_of another and has a stub bridge is
    that radio's second receiver: not listed on its own, but its flash entry is its radio's flash.second (flashed
    through the radio's bridge)."""
    out, siblings = [], {}
    parts = {}
    for bid, b in sorted(boards.items()):
        if b.data.get("part_of") is not None:
            parts.setdefault(b.data["part_of"], []).append(b)
    for bid, b in sorted(boards.items(), key=lambda kv: kv[1].data["order"]):
        d, fl, hw = b.data, b.data["flash"], b.data["hardware"]
        flash = _site_flash(b)
        if d.get("variant_of"):
            # one radio, one card (the parent's): this board is the image of one of its hardware variants. Only what
            # differs per board goes with the parent, for the flasher to switch to once the variant is known
            # (site/static/js/flasher/app.js useVariantBoard)
            siblings.setdefault(d["variant_of"], []).append({
                "id": bid, "cpu": b.cpu, "flash": flash, "unsupported": dict(b.unsupported),
                "not_written": dict(b.not_written), "unconfirmed": dict(hw.get("unconfirmed", {})),
                "default_off": dict(b.default_off), "volts": b.volts,
                # the names this variant reports on the debug link: the codeplug is shared by the radio's builds, so
                # the editor matches a variant's name to the parent's codeplug (the flasher keeps the boards apart)
                "debuglink_names": b.debuglink_names()})
            continue
        if d.get("part_of") is not None:
            continue
        second = [p for p in parts.get(bid, []) if (p.data["flash"].get("stub") or {}).get("bridge")]
        if second:
            flash["second"] = _site_flash(second[0])
            if flash.get("led_hints") is False:
                flash["second"]["led_hints"] = False	# one radio, one LED: the radio's word holds for its second SoC
        out.append({
            "id": bid, "name": d["name"], "maker": d["maker"], "model": d["model"], "also": list(d["also"]),
            "kind": d["kind"], "order": d["order"], "level": d["status"]["level"], "release": d["status"]["release"],
            "summary": d["status"]["summary"], "bands": hw["bands"], "power": hw["power"],
            "cpu": b.cpu, "display": hw["display"], "gallery": hw["gallery"], "knobs": hw.get("knobs", 1), "docs": dict(d.get("docs", {})), "flash": flash,
            "backup": dict(fl["backup"]), "frame": json.loads(json.dumps(d["frame"])), "codeplug": b.codeplug(),
            "looks": json.loads(json.dumps(d.get("looks", []))),
            "unsupported": dict(b.unsupported), "not_written": dict(b.not_written),
            "unconfirmed": dict(hw.get("unconfirmed", {})),
            "default_off": dict(b.default_off), "volts": b.volts,
            "clock": hw["clock"]["rtc"],
            # the hardware variants and how the flasher reads them ([hardware] variants)
            "variants": json.loads(json.dumps(hw.get("variants", []))), "variant_pattern": hw.get("variant_pattern"),
            "variant_check": hw.get("variant_check")})
    for r in out:
        if r["id"] in siblings:
            r["variant_boards"] = siblings[r["id"]]
            # the codeplug is what the radio's builds share: the editor matches a variant's reported name to the
            # parent's codeplug, but the flasher still tells the boards apart (their own debuglink_names)
            if r.get("codeplug"):
                r["codeplug"]["names"] = sorted(set(r["codeplug"]["names"]) |
                                                {n for s in siblings[r["id"]] for n in s["debuglink_names"]})
    # the survey's radios without a board, planned or in progress (docs/spec/radios.md Port cells)
    rows, problems = registry_docs.survey(root, boards)
    if problems:
        raise RegistryError("; ".join(problems))
    planned = [{"radio": r["radio"], "status": r["status"], "pr": r["pr"], "hardware_needed": r["hardware_needed"],
                "note": registry_docs.plain(r["note"])} for r in registry_docs.planned(rows)]
    return {"format": "rfoundry-site-boards/1", "boards": out, "planned": planned}


def full_view(boards, root=ROOT):
    """Every board's TOML fields with the derived ones under "derived"."""
    out = {}
    for bid, b in sorted(boards.items()):
        e = json.loads(json.dumps(b.data))
        e["platform"] = b.platform.id
        e["derived"] = rfoundry_view({bid: b})["boards"][bid]
        e["derived"]["cpu"] = b.cpu
        out[bid] = e
    return {"boards": out, "platforms": {p: pl.data for p, pl in sorted(load_platforms(root).items())}}


def select(boards, platforms, platform=None, release=None, toolchain=None):
    """The ids `list` prints: the boards on any of the comma separated platforms, built with any of the comma
    separated toolchains ([toolchain] id), with that release. platforms is {id: Platform}. An unknown platform or
    toolchain is an error, so a misspelled one in CI never selects no board and passes."""
    def wanted(arg, known, what):
        want = [p for p in (arg or "").split(",") if p]
        unknown = [p for p in want if p not in known]
        if unknown:
            raise RegistryError("unknown %s %s (known: %s)" % (what, ", ".join(map(repr, unknown)), ", ".join(known)))
        return want
    plats = wanted(platform, list(platforms), "platform")
    tcs = wanted(toolchain, sorted({x.data["toolchain"]["id"] for x in platforms.values()}), "toolchain")
    return [b for b, x in boards.items() if (not plats or x.platform.id in plats)
            and (not tcs or x.platform.data["toolchain"]["id"] in tcs)
            and (not release or x.data["status"]["release"] == release)]


# Shell, Dockerfile and workflow variables that would hold a copy of a toolchain's pin: <ID>_GCC_VERSION and
# <ID>_GCC_SHA256 for the toolchain id. Set to a literal, the copy must equal platform.toml's
PIN_VARS = {"VERSION": "version", "SHA256": "sha256"}
PIN_DIRS = ("tools", ".github")


def pin_problems(root, platforms):
    """Every literal copy of a toolchain pin under tools/ or .github/ that differs from platform.toml: a Dockerfile's
    ARG ARM_GCC_VERSION=..., a script's or a workflow's ARM_GCC_SHA256: ... A value taken from a variable or a
    command ($...) is not a copy. Also every pair of platforms with the same toolchain id whose [toolchain] differ."""
    problems, pins = [], {}
    for pid, pl in sorted(platforms.items()):
        tc = pl.data["toolchain"]
        first = pins.setdefault(tc["id"], (pid, tc))
        if first[1] != tc:
            problems.append("platform/%s/platform.toml: [toolchain] differs from platform/%s/platform.toml's, which "
                            "has the same id %r (one toolchain, one pin)" % (pid, first[0], tc["id"]))
    want = {}
    for tid, (pid, tc) in pins.items():
        for suffix, key in PIN_VARS.items():
            if key in tc:
                want["%s_GCC_%s" % (tid.upper(), suffix)] = (tc[key], pid, key)
    if not want:
        return problems
    pat = re.compile(r"\b(%s)\b\s*[:=]\s*[\"']?([A-Za-z0-9][A-Za-z0-9._-]*)" % "|".join(map(re.escape, want)))
    for top in PIN_DIRS:
        for dirpath, dirs, files in os.walk(os.path.join(root, top)):
            dirs[:] = [d for d in dirs if d not in ("__pycache__", "node_modules")]
            for fn in files:
                path = os.path.join(dirpath, fn)
                try:
                    with open(path, encoding="utf-8") as f:
                        text = f.read()
                except (OSError, UnicodeDecodeError):
                    continue
                for m in pat.finditer(text):
                    value, pid, key = want[m.group(1)]
                    if m.group(2) != value:
                        line = text.count("\n", 0, m.start()) + 1
                        problems.append("%s:%d: %s=%s, but platform/%s/platform.toml [toolchain] %s is %s: take it "
                                        "from there" % (os.path.relpath(path, root), line, m.group(1), m.group(2),
                                                        pid, key, value))
    return problems


def dumps(view):
    return json.dumps(view, indent=1, sort_keys=False, ensure_ascii=False) + "\n"


def lookup(value, path):
    """value at a dotted path; a list on the way maps the rest of the path over its items."""
    if not path:
        return value
    head, _, rest = path.partition(".")
    if isinstance(value, list):
        return [lookup(v, path) for v in value]
    if not isinstance(value, dict) or head not in value:
        raise KeyError(path)
    return lookup(value[head], rest)


def _flat(v):
    if isinstance(v, list):
        for x in v:
            yield from _flat(x)
    else:
        yield v


# ---------------------------------------------------------------------------------------------------------------
# self-test: the parsers and the checks on a fixture tree

def ymodem_self_test(tmp, ok):
    """Family usb-ymodem on a fixture: a board with a [flash.ymodem] table switched onto the family passes check, and each
    inconsistency of the table fails it."""
    loaded = load(tmp)
    yb = [bid for bid in board_dirs(tmp) if loaded[bid].get("flash.ymodem")]
    if not yb:
        print("skip no board has a [flash.ymodem] table to make the usb-ymodem fixture from")
        return
    ypath = os.path.join(tmp, "boards", yb[0], "board.toml")
    ygood = open(ypath, encoding="utf-8").read()
    on = re.sub(r'(?m)^family = ".*"$', 'family = "usb-ymodem"', ygood)

    def ycheck(text):
        with open(ypath, "w", encoding="utf-8") as f:
            f.write(text)
        try:
            return check(tmp)
        finally:
            with open(ypath, "w", encoding="utf-8") as f:
                f.write(ygood)
    # the fixture's registry.json still has the board on its own family: that difference is the point, not a problem
    got = [p for p in ycheck(on) if "registry.json is out of date" not in p]
    ok(got == [], "a board on family usb-ymodem with its [flash.ymodem] table passes check (%s)" % got[:3])
    for text, what, want in (
            (re.sub(r"(?ms)^\[flash\.ymodem\]\n.*?(?=^\[|\Z)", "", on), "usb-ymodem without its table",
             "needs flash.ymodem"),
            (re.sub(r"(?m)^load_base = .*$", "load_base = 0x08004000", on), "a loader base that isn't the image's",
             "load_base 0x08004000 is not where the image starts"),
            (re.sub(r'(?m)^loaders = \[', 'loaders = ["%s", ' % next(iter(loaded[yb[0]].get("flash.ymodem")
                                                                         ["refuse_loaders"])), on, count=1),
             "a bootloader both accepted and refused", "both accepted and refused"),
            (re.sub(r"(?m)^image = .*$", "image = [0x200000, 0x100]", on), "image sizes out of order",
             "flash.ymodem image"),
            (re.sub(r'(?m)^family = ".*"$', 'family = "boot-rom"', ygood), "the table on another family",
             "[flash.ymodem] is for family usb-ymodem")):
        got = ycheck(text)
        ok(any(want in p for p in got), "check finds %s (%s)" % (what, got[:2]))


def self_test():
    import shutil
    import tempfile
    fails = []

    def ok(cond, what):
        if not cond:
            fails.append(what)
        print("%s %s" % ("ok  " if cond else "FAIL", what))

    # the ID database's room: area 1 whole once openfw_end passes it, area 2 from 0xB8000; half the data memory, 16 MB
    # at most, or a reason, and no reason once it fits
    ok(iddb_room({"openfw_eeprom": 0, "openfw_end": 0x120000}) == 0x88000 and
       iddb_room({"openfw_eeprom": 0x700000, "openfw_flash": 0x720000, "openfw_end": 0xF00000}) == 0x768000 and
       iddb_room({"openfw_eeprom": 0, "openfw_end": 0x60000}) == 0x10000 and
       iddb_room({"openfw_eeprom": 0, "openfw_end": 0x1120000}) == 0x1088000, "iddb_room: the two areas")
    ok(iddb_room_problem(0x1088000, 256 << 20, None) is None and iddb_room_problem(8 << 20, 16 << 20, None) is None
       and "under 16.0 MB" in (iddb_room_problem(0x88000, 256 << 20, None) or "")
       and "under 8.0 MB" in (iddb_room_problem(0x768000, 16 << 20, None) or "")
       and iddb_room_problem(0x88000, 256 << 20, "why") is None
       and "drop the reason" in (iddb_room_problem(16 << 20, 256 << 20, "why") or ""), "iddb_room_problem")
    # A nested registry query must read the queried board's defaults, not exported feature choices of its caller.
    from unittest.mock import patch
    with tempfile.TemporaryDirectory(prefix="rfoundry-boards-env-") as tmpenv:
        with open(os.path.join(tmpenv, "Makefile"), "w", encoding="utf-8") as f:
            f.write("CONFIG_REGISTRY_PROBE ?= n\nprint-vars:\n\t@echo CONFIG_REGISTRY_PROBE=$(CONFIG_REGISTRY_PROBE)\n")
        with patch.dict(os.environ, {"CONFIG_REGISTRY_PROBE": "y", "MAKEFLAGS": "CONFIG_REGISTRY_PROBE=y",
                                    "MAKEOVERRIDES": "CONFIG_REGISTRY_PROBE=y"}):
            ok(make_vars(tmpenv, "fixture", ["CONFIG_REGISTRY_PROBE"]) == {"CONFIG_REGISTRY_PROBE": "n"},
               "make_vars ignores inherited feature assignments")
            ok(make_vars(tmpenv, "fixture", ["CONFIG_REGISTRY_PROBE"], ["CONFIG_REGISTRY_PROBE=y"])
               == {"CONFIG_REGISTRY_PROBE": "y"}, "make_vars honors explicit query arguments")

    # the image stamp's models and the identity map
    def stamp_bad(d):
        out = []
        stamp_problems(d, out.append)
        return out
    sd = {"model": "R-1", "looks": [{"id": "b", "name": "B", "model": "B-1"}],
          "flash": {"anytone": {"models": {"STD": ["X1", "X2"]}, "stamp": {"X1": "B-1"}}}}
    ok(stamp_bad(sd) == [] and stamp_view(sd) == {"default": "R-1", "looks": {"b": "B-1"}, "identity": {"X1": "B-1"}},
       "stamp: look models and an identity map pass and are carried")
    ok(stamp_view(dict(sd, detects_model=True))["default"] is None, "stamp: a board that detects its model has no default")
    ok(stamp_view({"model": "R-1", "looks": [{"id": "b", "name": "B"}], "flash": {}}) is None,
       "stamp: no look model, nothing stamped")
    sd["looks"][0]["model"] = "Sixteen chars 16"
    sd["flash"]["anytone"]["stamp"] = {"X3": "B-2"}
    got = stamp_bad(sd)
    ok(len(got) == 3 and "1 to 15 printable" in got[0] and "'X3'" in got[1] and "'B-2'" in got[2],
       "stamp: a long model, an unknown answer, an unknown model %r" % got)
    ok(stamp_bad({"model": "R-1", "looks": [], "flash": {"anytone": {"models": {}, "stamp": {"X": "R-1"}}}}) ==
       ["flash.anytone.stamp: no look gives a model, so nothing is stamped"], "stamp: a map without look models")

    # list's selection (ci.sh --platform, the workflows' per-platform jobs)
    from types import SimpleNamespace as NS
    fp = {p: NS(id=p, data={"toolchain": {"id": t}}) for p, t in (("p1", "t1"), ("p2", "t2"), ("p3", "t1"))}
    fake = {"a": NS(platform=fp["p1"], data={"status": {"release": "stable"}}),
            "b": NS(platform=fp["p2"], data={"status": {"release": "testing"}}),
            "c": NS(platform=fp["p1"], data={"status": {"release": "testing"}}),
            "d": NS(platform=fp["p3"], data={"status": {"release": "stable"}})}
    ok(select(fake, fp) == ["a", "b", "c", "d"] and select(fake, fp, "p1") == ["a", "c"] and
       select(fake, fp, "p2,p1", "testing") == ["b", "c"] and select(fake, {**fp, "p4": fp["p1"]}, "p4") == [],
       "select: by platform, a comma separated list, by release; a platform without boards selects none")
    ok(select(fake, fp, toolchain="t1") == ["a", "c", "d"] and select(fake, fp, toolchain="t2,t1", release="stable")
       == ["a", "d"] and select(fake, fp, "p3", toolchain="t1") == ["d"],
       "select: by toolchain, every platform that has it; with a platform and a release")
    for args, what in ((("p1,px",), "'px'"), ((None, None, "tx"), "'tx'")):
        try:
            select(fake, fp, *args)
            ok(False, "select refuses an unknown platform or toolchain %s" % what)
        except RegistryError as e:
            ok(what in str(e), "select refuses an unknown platform or toolchain (%s)" % e)
    # one pin per toolchain: a second platform with the same id and another version, a copy that differs
    tmpp = tempfile.mkdtemp(prefix="rfoundry-boards-pin-")
    try:
        tc = {"id": "arm", "name": "Arm", "cc": "gcc", "build": "x.sh", "version": "13.3.rel1", "sha256": "ab12"}
        pl = {"p1": NS(data={"toolchain": tc}), "p2": NS(data={"toolchain": dict(tc)})}
        os.makedirs(os.path.join(tmpp, "tools", "img"))
        v = "ARM_GCC_" + "VERSION"	# split, so this file holds no copy pin_problems would find in the tree
        good = ("ARG V\nRUN V=${V} VER=${V:-$(x)} sh x\n# V=... tools/install-arm-toolchain.sh\nARM_GCC_" +
                "SHA256: \"ab12\"\n").replace("V", v)
        with open(os.path.join(tmpp, "tools", "img", "Dockerfile"), "w", encoding="utf-8") as f:
            f.write(good)
        ok(pin_problems(tmpp, pl) == [], "pin_problems: variables, commands and an equal literal pass %r"
           % pin_problems(tmpp, pl))
        with open(os.path.join(tmpp, "tools", "img", "Dockerfile"), "a", encoding="utf-8") as f:
            f.write("ARG %s=13.2.rel1\n" % v)
        got = pin_problems(tmpp, pl)
        ok(len(got) == 1 and "Dockerfile:5: %s=13.2.rel1" % v in got[0], "pin_problems: a differing copy %r"
           % got)
        pl["p2"].data["toolchain"]["version"] = "14.2.rel1"
        ok(any("same id 'arm'" in q for q in pin_problems(tmpp, pl)), "pin_problems: two pins for one toolchain id")
    finally:
        shutil.rmtree(tmpp)

    tmpc = tempfile.mkdtemp(prefix="rfoundry-boards-c-")
    with open(os.path.join(tmpc, "board.c"), "w", encoding="utf-8") as f:
        f.write('static const x_t other = { .name = "no" };\n// board_t b = { .name = "commented" };\n'
                'const board_t board = {\n  .caps = 1,\n    .name   =  "Radio X", /* { */ .y = { 1 },\n};\n'
                'const board_t b2 = { .name = BOARD_NAME };\n')
    with open(os.path.join(tmpc, "pins.h"), "w", encoding="utf-8") as f:
        f.write("#define PIN_A\t\t0x2D\t// note\n#define PIN_B 12u\n#define NOT_A_PIN (X + 1)\n")
    ok(board_t_names(tmpc) == [("Radio X", None), (None, "BOARD_NAME")],
       "board_t_names: only board_t, any whitespace, comments skipped, a macro %r" % board_t_names(tmpc))
    ok(pin_defines(os.path.join(tmpc, "pins.h")) == {"PIN_A": 0x2D, "PIN_B": 12}, "pin_defines: integer defines only")
    ok(gfx_defs("-DX=1 -DGFX_INDEXED=1 -DGFX_FB_BYTES=9600u -DGFX_MAX_ROWS=120u") ==
       {"GFX_FB_BYTES": 9600, "GFX_MAX_ROWS": 120, "GFX_INDEXED": 1, "GFX_FB_SAFE_AREA": 0} and
       gfx_defs(None) == GFX_DEFAULTS,
       "gfx_defs: MCU_DEFS values, gfx.h's defaults for the rest")
    ok(gfx_problems((160, 120, 4), gfx_defs("-DGFX_INDEXED=1 -DGFX_FB_BYTES=9600u -DGFX_MAX_ROWS=120u")) == [] and
       gfx_problems((128, 64, 1), gfx_defs("-DGFX_FB_BYTES=1024u -DGFX_MAX_ROWS=64u")) == [] and
       gfx_problems((240, 320, 16), GFX_DEFAULTS) == ["GFX_MAX_ROWS 160 is under the panel's 320 rows",
                                                       "GFX_FB_BYTES 40960 is under the 153600 B a 240x320 16 bpp panel needs"]
       and gfx_problems((160, 128, 4), GFX_DEFAULTS) == ["a 16-color panel needs GFX_INDEXED=1"],
       "gfx_problems: rows, bytes and the 16-color path")
    safe = gfx_defs("-DGFX_INDEXED=1 -DGFX_FB_SAFE_AREA=1 -DGFX_FB_BYTES=34100u -DGFX_MAX_ROWS=320u")
    ok(gfx_problems((240, 320, 4, 10, 5), safe) == [] and
       gfx_problems((240, 320, 4, 8, 5), safe) == ["GFX_FB_BYTES 34100 is under the 34720 B the 224x310 safe area of "
                                                   "a 240x320 4 bpp panel needs"] and
       gfx_problems((240, 320, 16, 10, 5), dict(safe, GFX_FB_BYTES=200000)) ==
       ["GFX_FB_SAFE_AREA needs a 16-color panel (bpp 4), not 16 bpp"],
       "gfx_problems: a safe-area frame buffer is sized by the class's insets")
    with open(os.path.join(tmpc, "flash.c"), "w", encoding="utf-8") as f:
        f.write("// hal_flash_map_t old = { .openfw_eeprom = 1 };\n"
                "static const hal_flash_map_t fmap = {\n\t.openfw_eeprom = 0x00700000u,\t/* { */\n"
                "\t.openfw_end = 0x00800000UL, .other = 5, .regions = { 1, 2 },\n\t.staging_addr = 0,\n};\n")
    ok(flash_map(tmpc) == {"openfw_eeprom": 0x700000, "openfw_end": 0x800000, "staging_addr": 0},
       "flash_map: the map's fields, suffixes and comments skipped %r" % flash_map(tmpc))
    ok(flash_map([tmpc]) == flash_map(tmpc), "flash_map: board and family source directories")
    with open(os.path.join(tmpc, "flash.c"), "w", encoding="utf-8") as f:
        f.write("static const hal_flash_map_t fmap = {\n"
                "\t.openfw_eeprom = 0x00700000u,\n"
                "\t.openfw_end = 0x00800000u,\n"
                "\t.staging_addr = 0xF00000u,\n"
                "\t.staging_size = CONFIG_SATELLITE_TLE ? 0x03D000u : 0x040000u,\n"
                "\t.satellite_addr = CONFIG_SATELLITE_TLE ? 0xF3D000u : 0u,\n"
                "\t.satellite_size = CONFIG_SATELLITE_TLE ? 0x003000u : 0u,\n};\n")
    ok(flash_map(tmpc) == {"staging_addr": 0xF00000, "staging_size": 0x3D000,
                           "satellite_addr": 0xF3D000, "satellite_size": 0x3000,
                           "openfw_eeprom": 0x700000, "openfw_end": 0x800000},
       "flash_map: reserves satellite sectors and checks the reduced staging range")
    fixture_board = Board({"id": "fixture"}, {}, {}, {"symbols": {}, "flash": (0, 0x100000)}, [], {},
                          fmap=flash_map(tmpc))
    ok((0xF3D000, 0xF40000, "satellite data") in fixture_board.map_areas() and
       any("satellite data" in p for p in write_test_problems(0xF3D000, False, 0x1000000,
                                                               fixture_board.map_areas(), [])),
       "map_areas: the satellite sectors are protected from stub writes")
    areas = [(0x700000, 0x710000, "EEPROM"), (0x711000, 0x719000, "settings"), (0x719000, 0x71B000, "journal"),
             (0x71B000, 0x71E000, "satellite data"), (0x720000, 0xF00000, "flash image")]
    prot = [{"start": 0x1000, "end": 0xC9000, "what": "cal"}]
    ok(write_test_problems(0x71C000, False, 0x1000000, areas, prot) == ["overlaps satellite data (0x71B000-0x71E000)"],
       "write_test: refuses satellite data")
    ok(write_test_problems(0x71E000, False, 0x1000000, areas, prot, size=0x2000) == [],
       "write_test: accepts the remaining two sectors")
    ok(write_test_problems(0x71E000, False, 0x1000000, areas, prot, size=0x1800) ==
       ["size is not a positive multiple of 0x1000"], "write_test: requires whole sectors")
    ok(len(write_test_problems(0xC00000, False, 0x1000000, areas, prot)) == 1, "write_test: inside the flash image")
    ok(any("journal" in p for p in write_test_problems(0x71A000, False, 0x1000000, areas, prot)),
       "write_test: over the journal's end")
    ok(len(write_test_problems(0x2000, False, 0x1000000, areas, prot)) == 1, "write_test: over a protected region")
    ok(any("past the data flash" in w for w in write_test_problems(0x71C000, False, 0x200000, areas, prot)),
       "write_test: past a smaller chip")
    ok(any("not on a 0x1000 sector boundary" in p for p in
           write_test_problems(0x71B800, False, 0x1000000, areas, prot)),
       "write_test: off a sector boundary")
    ok(write_test_problems(0x71C000, True, 0x1000000, [], []) != [], "write_test: never on a NAND")
    ok(write_test_problems(-0x4000, False, 0x1000000, areas, []) == ["a negative offset"], "write_test: not below 0")
    ok(write_test_problems(0x500000, False, 0x1000000, areas, prot, 0x700000) == ["below the write floor 0x700000 (the "
       "radio's own data)"] and write_test_problems(0x71E000, False, 0x1000000, areas, prot, 0x700000,
                                                      size=0x2000) == [],
       "write_test: not below the board's write floor")
    ok(openfw_bases("-DX=1 -DCODEPLUG_OPENFW_EEPROM_BASE=0x700000u -DCODEPLUG_OPENFW_FLASH_BASE=0x720000u") ==
       (0x700000, 0x720000) and openfw_bases("-DX=1") == (0, 0x20000) and openfw_bases(None) == (0, 0x20000),
       "openfw_bases: board.mk's, else the STM32 defaults")
    with open(os.path.join(tmpc, "flash3.c"), "w", encoding="utf-8") as f:
        f.write("static const hal_flash_map_t small = { .openfw_eeprom = 0, .openfw_end = 0x100000 };\n"
                "static const cfg_t cfg = { .map = &fmap, .small_map = &small };\n")
    ok(flash_map(tmpc) == {"staging_addr": 0xF00000, "staging_size": 0x3D000,
                           "satellite_addr": 0xF3D000, "satellite_size": 0x3000,
                           "openfw_eeprom": 0x700000, "openfw_end": 0x800000},
       "flash_map: a map for a smaller chip (.small_map) is not the board's map")
    os.remove(os.path.join(tmpc, "flash3.c"))
    tmpd = tempfile.mkdtemp()
    with open(os.path.join(tmpd, "flash.c"), "w", encoding="utf-8") as f:
        f.write("#define AREA_BASE\t0xD00000u\t// the area\n"
                "static const hal_flash_map_t map = {\n\t.openfw_eeprom = AREA_BASE,\t\t// 64 KB\n"
                "\t.settings_addr = AREA_BASE + 0x011000u,\n\t.openfw_end = AREA_BASE + 0x120000u - 0x1000,\n"
                "\t.staging_addr = UNKNOWN + 4,\n};\n")
    ok(flash_map(tmpd) == {"openfw_eeprom": 0xD00000, "settings_addr": 0xD11000, "openfw_end": 0xE1F000},
       "flash_map: the file's #defines with + and -, an unknown name left out %r" % flash_map(tmpd))
    shutil.rmtree(tmpd)
    with open(os.path.join(tmpc, "flash2.c"), "w", encoding="utf-8") as f:
        f.write("const hal_flash_map_t m2 = { .openfw_eeprom = 0x600000 };\n")
    try:
        flash_map([tmpc])
        ok(False, "flash_map refuses two maps that differ")
    except RegistryError:
        ok(True, "flash_map refuses two maps that differ")
    shutil.rmtree(tmpc)
    ok(ld_expr("0x030E8000 - 0x0300C000") == 0xDC000 and ld_expr("128K - 4") == 131068 and ld_expr("1M") == 1 << 20,
       "ld_expr: hex, K and M")
    try:
        ld_expr("__import__('os')")
        ok(False, "ld_expr refuses names")
    except RegistryError:
        ok(True, "ld_expr refuses names")
    lay = parse_ld("/* FLASH (rx) : ORIGIN = 0, LENGTH = 0 */\n__codec_slot = 0x030E8000;\n__stack_top = 1;\n"
                   "MEMORY\n{\n\tFLASH (rx) : ORIGIN = 0x0300C000, LENGTH = 0x030E8000 - 0x0300C000\t/* app */\n"
                   "\tRAM (rwx) : ORIGIN = 0x00010000, LENGTH = 128K\n}\n")
    ok(lay["symbols"] == {"__codec_slot": 0x030E8000} and lay["memory"]["FLASH"] == (0x0300C000, 0xDC000)
       and lay["memory"]["RAM"] == (0x10000, 0x20000), "parse_ld: codec symbols and MEMORY, comments ignored")
    for bad, what in (({"a": 1, "b": "x"}, "unknown key"), ({}, "missing key"), ({"a": "1"}, "wrong type"),
                      ({"a": True}, "bool is not an integer")):
        try:
            validate(bad, {"a": _req(int)}, "t")
            ok(False, "validate refuses: " + what)
        except RegistryError:
            ok(True, "validate refuses: " + what)
    ok(lookup({"v": [{"id": "a"}, {"id": "b"}]}, "v.id") == ["a", "b"], "lookup maps over lists")
    # [[flash.protect]]: a 1 MB program flash with 4 KB sectors, an STM32-like geometry, a 16 MB data flash
    mems = {"progmem": (0x100000, 0x1000), "data": (0x1000000, 0x1000), "secreg": (0x300, 0x100)}
    geo = {"progmem": (0x100000, [0, 0x4000, 0x8000, 0x10000, 0x20000, 0x100000])}
    owned = [("progmem", 0xC000, 0xE8000, "the application")]

    def pe(mem, start, end, what="factory calibration (hardware-x.md 6.1)"):
        return {"mem": mem, "start": start, "end": end, "what": what}
    ok(protect_problems([pe("progmem", 0xFE000, 0xFF000), pe("data", 0x1000, 0xC9000), pe("secreg", 0, 0x200)],
                        mems, owned) == [], "protect: aligned entries inside their memories pass")
    for ents, ms, want in (
            ([pe("nand", 0, 0x20000)], mems, "has no NAND"),
            ([pe("progmem", 0xFE800, 0xFF000)], mems, "erase boundaries"),
            ([pe("progmem", 0x4000, 0xC000)], geo, "erase boundaries"),
            ([pe("progmem", 0xFF000, 0x101000)], mems, "past the end"),
            ([pe("data", 0x2000, 0x2000)], mems, "below end"),
            ([pe("data", 0x1000, 0x3000), pe("data", 0x2000, 0x4000)], mems, "overlaps the entry"),
            ([pe("progmem", 0xE0000, 0xF0000)], mems, "every install writes"),
            ([pe("secreg", 0x80, 0x100)], mems, "erase boundaries"),
            ([pe("data", 0, 0x1000, "calibration")], mems, "cites the spec"),
            ([pe("data", 0, 0x1000, " ")], mems, "names the data")):
        got = protect_problems(ents, ms, owned)
        ok(len(got) == 1 and want in got[0], "protect refuses: %s %r" % (want, got))
    ok(protect_problems([pe("progmem", 0x8000, 0x10000)], geo) == [], "protect: on a geometry's sector boundaries")
    ok(protect_problems([pe("data", 0, 0x1000, "calibration")], mems, owned, cite=False) == [],
       "protect: no section to cite on a board without a hardware page")
    tmpm = tempfile.mkdtemp(prefix="rfoundry-boards-mk-")
    with open(os.path.join(tmpm, "config.mk"), "w", encoding="utf-8") as f:
        f.write("# BOARD_UNSUPPORTED += NO\nBOARD_UNSUPPORTED += USB\t# no USB port\nBOARD_UNSUPPORTED += AM_RX\n"
                "BOARD_UNSUPPORTED += X Y\t# two on a line\n")
    ok(unsupported_reasons(os.path.join(tmpm, "config.mk")) == {"USB": "no USB port", "AM_RX": "", "X": "", "Y": ""},
       "unsupported_reasons: one switch a line with its comment, none for a bare or shared line")
    with open(os.path.join(tmpm, "config.mk"), "w", encoding="utf-8") as f:
        f.write("BOARD_UNSUPPORTED += USB\t# no USB port\nBOARD_NOT_WRITTEN += DTMF\t# no tone path yet\n")
    ok(not_written_reasons(os.path.join(tmpm, "config.mk")) == {"DTMF": "no tone path yet"}
       and unsupported_reasons(os.path.join(tmpm, "config.mk")) == {"USB": "no USB port"},
       "not_written_reasons: BOARD_NOT_WRITTEN lines only, and BOARD_UNSUPPORTED's reader skips them")
    with open(os.path.join(tmpm, "config.mk"), "w", encoding="utf-8") as f:
        f.write("BOARD_NOT_WRITTEN += DTMF\t# no tone path yet\nBOARD_DEFAULT_OFF += PPP\t# may lock up the line\n")
    ok(default_off_reasons(os.path.join(tmpm, "config.mk")) == {"PPP": "may lock up the line"},
       "default_off_reasons: BOARD_DEFAULT_OFF lines only")
    fake = type("B", (), {"default_off": {"A": "why", "B": "", "C": "why", "D": "why"}, "unsupported": {"C": "x"},
                          "not_written": {}})
    probs = default_off_problems("t", fake, {"A": "n", "B": "n", "C": "n", "D": "y"})
    ok(len(probs) == 3 and "B has no reason" in probs[0] and "C is in" in probs[1] and "D is in" in probs[2],
       "default_off_problems: a reason, choosable, off by default")
    probs = listed_off_problems("t", ["A", "B", "C"], {"A": "n", "B": "y"})
    ok(len(probs) == 1 and "B is in" in probs[0], "listed_off_problems: a listed switch built by default")
    shutil.rmtree(tmpm)
    for bad, what in (({"hil": {"battery_mv": "5V"}}, "a [hil] value of the wrong type"),
                      ({"hil": {"no_such": 1}}, "an unknown [hil] key"),
                      ({"features": {"usb": {"state": "maybe", "reason": "x"}}}, "a [features] state"),
                      ({"features": {"usb": {"state": "unsupported"}}}, "a [features] entry without a reason"),
                      ({"cps": {"radio_types": ["8"]}}, "a [cps] radio type that isn't a number"),
                      ({"hil": {"limits": {"no_such_ms": {"value": 1, "reason": "x"}}}}, "a [hil.limits] name it doesn't know"),
                      ({"hil": {"limits": {"dmr_tx_ramp_ms": {"value": 1.75}}}}, "a [hil.limits] entry without a reason"),
                      ({"hil": {"limits": {"dmr_tx_ramp_ms": {"value": "1.75", "reason": "x"}}}},
                       "a [hil.limits] value that isn't a number")):
        try:
            validate(bad, {k: BOARD_SCHEMA[k] for k in ("hil", "features", "cps")}, "t")
            ok(False, "validate refuses " + what)
        except RegistryError:
            ok(True, "validate refuses " + what)

    validate({"hil": {"limits": {"dmr_tx_ramp_ms": {"value": 1.75, "reason": "x"}}}}, {"hil": BOARD_SCHEMA["hil"]}, "t")
    ok(True, "validate takes a [hil.limits] override with a value and a reason")

    # the voltage a board measures, from its sources
    tmpv = tempfile.mkdtemp(prefix="rfoundry-boards-volts-")
    try:
        def volts_of(src):
            with open(os.path.join(tmpv, "board.c"), "w", encoding="utf-8") as f:
                f.write(src)
            return source_volts(tmpv)
        ok(volts_of("const board_t board = { .caps = CAP_KEYPAD | CAP_DMR };") == "battery", "volts: a battery")
        ok(volts_of("const board_t board = { .caps = CAP_ENCODER | CAP_NO_BATTERY, };") == "none",
           "volts: no battery, no supply reading")
        ok(volts_of("const board_t board = { .caps = CAP_NO_BATTERY };\n"
                    "static const hal_power_t p = { .supply_mv = rd };") == "supply", "volts: the supply")
        ok(volts_of("// .caps = CAP_NO_BATTERY\nconst board_t board = { .caps = 0 };") == "battery",
           "volts: a comment doesn't count")
        ok(source_charging(tmpv) is False, "charging: none set")
        with open(os.path.join(tmpv, "board.c"), "a") as f:
            f.write("static const hal_power_t p = { .charging = chg };\n")
        ok(source_charging(tmpv) is True, "charging: a hal_power_t sets it")
    finally:
        shutil.rmtree(tmpv)

    # [hardware] clock: an rtc outside CLOCKS fails the schema
    clock = BOARD_SCHEMA["hardware"][0]["clock"][0]
    try:
        validate({"rtc": "maybe", "note": "x"}, clock, "hardware.clock")
        ok(False, "clock: an rtc outside CLOCKS fails")
    except RegistryError as e:
        ok("rtc" in str(e), "clock: an rtc outside CLOCKS fails")
    validate({"rtc": "backed", "note": "x"}, clock, "hardware.clock")

    # hardware switches: built, unsupported or unconfirmed, never off by default
    hw = {"VIBRATE": "a vibration motor", "NAND_STORAGE": "SPI NAND data flash"}
    hp = hardware_problems
    ok(hp("x", {"NAND_STORAGE": "NOR"}, {}, {"VIBRATE": "y", "NAND_STORAGE": "n"}, hw) == [],
       "hardware switches: one built, one in BOARD_UNSUPPORTED")
    ok(len(hp("x", {}, {}, {"VIBRATE": "y", "NAND_STORAGE": "n"}, hw)) == 1,
       "hardware switches: off by default and not in BOARD_UNSUPPORTED fails")
    ok(hp("x", {}, {"NAND_STORAGE": "unknown"}, {"VIBRATE": "y", "NAND_STORAGE": "n"}, hw) == [],
       "hardware switches: an unconfirmed fact passes")
    ok(len(hp("x", {}, {"VIBRATE": "unknown"}, {"VIBRATE": "y", "NAND_STORAGE": "y"}, hw)) == 1,
       "hardware switches: unconfirmed on a switch the board builds fails")
    ok(len(hp("x", {}, {"FONT_BIG": "?"}, {"VIBRATE": "y", "NAND_STORAGE": "y"}, hw)) == 1,
       "hardware switches: unconfirmed on a switch that isn't a hardware switch fails")
    ok(len(listed_off_problems("x", {"NAND_STORAGE": "NOR"}, {"VIBRATE": "y", "NAND_STORAGE": "y"})) == 1,
       "hardware switches: in BOARD_UNSUPPORTED but built by default fails (listed_off_problems)")
    ok(hp("x", {"NAND_STORAGE": "the driver isn't written"}, {}, {"VIBRATE": "y", "NAND_STORAGE": "n"}, hw) == [],
       "hardware switches: one in BOARD_NOT_WRITTEN (check() passes both lists) passes off by default")
    ok(hp("x", {}, {}, {"VIBRATE": "y", "NAND_STORAGE": "n"}, hw, ["NAND_STORAGE"]) == [],
       "hardware switches: one in MAXIMAL_SKIP (written, no room) passes off by default")

    # the survey's Port cells (check 5) and the floor, on a fixture survey
    class Stub:
        def __init__(self, bid, model, level="supported"):
            self.id, self.data = bid, {"model": model, "status": {"level": level},
                                       "docs": {"hardware": "docs/spec/hardware-%s.md" % bid}}
    tmps = tempfile.mkdtemp(prefix="rfoundry-boards-survey-")
    try:
        os.makedirs(os.path.join(tmps, "docs", "spec"))
        def survey_of(rows):
            with open(os.path.join(tmps, registry_docs.SURVEY), "w", encoding="utf-8") as f:
                f.write("## Summary table\n\n| Radio | MCU | Port |\n|---|---|---|\n" + "".join(
                    "| %s | x | %s |\n" % r for r in rows))
            part = Stub("ab", "AB-100 receiver B")
            part.data["part_of"] = "a"
            return registry_docs.survey(tmps, {"a": Stub("a", "AB-100"), "ab": part})
        rows, probs = survey_of([("Maker AB-100, Other", "Supported"), ("Maker CD-9", "In progress, #12. Its note"),
                                 ("Maker EF-1", "Planned, hardware needed"), ("Maker GH-2", "Not planned. No")])
        ok(probs == [] and [(r["board"], r["status"], r["pr"], r["hardware_needed"], r["note"]) for r in rows] ==
           [("a", "board", None, False, ""), (None, "in_progress", 12, False, "Its note"),
            (None, "planned", None, True, ""), (None, None, None, False, "No")],
           "survey: a board's row, in progress with its PR, planned, not planned %r" % (probs or rows))
        rows, probs = survey_of([("Maker EF-1", "Planned"), ("Maker CD-9", "In progress, #12, builds, host tests. N"),
                                 ("Maker GH-2", "In progress, #13")])
        ok(probs == [] and [(r["radio"], r["pr_marks"], r["note"]) for r in registry_docs.planned(rows)] ==
           [("Maker CD-9", ["builds", "host tests"], "N"), ("Maker GH-2", [], ""), ("Maker EF-1", [], "")],
           "survey: what a pull request has, and in progress before planned %r" % (probs or rows))
        ok(registry_docs.readme_radios(tmps, {}, rows)[2:] ==
           ["| Maker CD-9 | ◐ | ◐ | ○ | In progress ([#12](%s/pull/12)). N. |" % registry_docs.REPO_URL,
            "| Maker GH-2 | ○ | ○ | ○ | In progress ([#13](%s/pull/13)). |" % registry_docs.REPO_URL,
            "| Maker EF-1 | ○ | ○ | ○ | Planned. |"], "readme_radios: a pull request's marks read ◐")
        for lvl, rec, mark in (("supported", {}, "●"), ("bring-up", {}, "○"),
                               ("bring-up", {"a": {"runs": [], "seed": {"features": {}}}}, "○"),
                               ("bring-up", {"a": {"runs": [], "seed": {"features": {"fm": {"result": "pass"}}}}}, "◐"),
                               ("testing", {"a": {"runs": [{"tests": [{"outcome": "failed"}]}], "seed": None}}, "○"),
                               ("testing", {"a": {"runs": [{"tests": [{"outcome": "passed"}]}], "seed": None}}, "◐")):
            got = registry_docs.on_radio_mark(Stub("a", "AB-100", lvl), rec)
            ok(got == mark, "on_radio_mark: %s with %r reads %s (got %s)" % (lvl, rec, mark, got))
        for cells, what in ((("Maker AB-100", "Planned"),), "a planned row for an existing board"), \
                           ((("Maker CD-9", "In progress, #12, soon"),), "a pull request mark outside the set"), \
                           ((("Maker CD-9", "In progress"),), "in progress without a PR number"), \
                           ((("Maker CD-9", "Soon"),), "a Port cell outside the set"), \
                           ((("Maker AB-100", "Supported"), ("Maker AB-100 GPS", "Supported")), "two rows for a board"):
            ok(len(survey_of(cells)[1]) == 1, "survey check 5 finds " + what)
        ok(registry_docs.rebase_links("[x](hardware-a.md#k) [y](https://e/z)", "docs/spec", "") ==
           "[x](docs/spec/hardware-a.md#k) [y](https://e/z)", "rebase_links: relative links only")
        fill = registry_docs.fill
        yml = "o:\n  # generated: tools/boards.py docs r; edit old\n  - stale\n  # end generated\n  - Other\n"
        ok(fill(yml, "r", "src", ["- A", "- B"], "t", "yaml") ==
           "o:\n  # generated: tools/boards.py docs r; edit src\n  - A\n  - B\n  # end generated\n  - Other\n",
           "fill: a YAML block keeps its indent")
        bare = "<!-- x:\ngenerated: tools/boards.py docs r; edit s\nold\nend generated\n-->\n"
        ok(fill(bare, "r", "s", ["A, B"], "t", "bare") == bare.replace("old", "A, B"),
           "fill: a bare block inside a Markdown comment")
        try:
            fill(yml, "r", "s", [], "t")
            ok(False, "fill: the wrong marker style finds no block")
        except registry_docs.DocsError:
            pass
        ys = registry_docs.yaml_scalar
        ok(ys("Acme XR-100 / Other ZT-7") == "Acme XR-100 / Other ZT-7" and ys("A: B") == '"A: B"'
           and ys("No") == '"No"', "yaml_scalar: quoted only where a plain scalar would misread")
        cc = registry_docs.checked_cell	# the "Checked on each radio" cells, from tools/bringup.py's statuses
        ok(cc("built, not yet recorded", None, "") == "not recorded" and cc("pass", "run", "") == "pass"
           and cc("pass", "seed", "") == "pass (seed)" and cc("fail", "run", "") == "fail"
           and cc("needs re-run", "run", "fail at x; changed since: y") == "fail, needs re-run"
           and cc("needs re-run", "seed", "seed: z; changed since: y") == "pass (seed), needs re-run",
           "checked_cell: no record is never a pass; a stale check keeps its old result")
        import types
        fb = types.SimpleNamespace(unsupported={"A"}, not_written={"B"}, data={"hardware": {"unconfirmed": {"C": ""}}})
        fm = registry_docs.feature_mark
        ok([fm(fb, s, {"D": "y", "E": "y"}, {"E"}) for s in "ABCDEF"] == ["✕", "…", "?", "●", "◐", "○"],
           "feature_mark: on is ● and, while a radio has yet to confirm the feature, ◐")
        fe = [{"id": "x", "switch": "X", "confirm": "why", "planned_tests": [], "source": [], "spec": None},
              {"id": "y", "switch": "Y", "confirm": None, "planned_tests": [], "source": [], "spec": None}]
        seed = {"b": {"runs": [], "seed": {"source": "s", "features": {"x": {"result": "pass"}}}}}
        ok(registry_docs.unconfirmed_switches("b", fe, {}) == {"X"}
           and registry_docs.unconfirmed_switches("b", fe, seed) == set(),
           "unconfirmed_switches: a feature with confirm, until a record passes it")
        old = ("## Radios and status\n\n| Radio | Builds | Host tests | On the radio | Support |\n"
               "|---|---|---|---|---|\n"
               "| [Maker AB-100](x) | ● | ● | %s | ok |\n| Maker CD-9 | ○ | ○ | ○ | %s |\n")
        claims = registry_docs.readme_claims
        ok(claims(old % ("●", "In progress (#1)")) == {"AB-100": (3, [2, 2, 2]), "CD-9": (2, [0, 0, 0])},
           "readme_claims: marks and statuses by model code %r" % claims(old % ("●", "In progress (#1)")))
        top = claims(old % ("●", "In progress (#1)"))
        ok(claims(old % ("◐", "In progress (#1)"))["AB-100"][1] < top["AB-100"][1]
           and claims(old % ("●", "Planned"))["CD-9"][0] < top["CD-9"][0],
           "readme_claims: a lower mark and a lower status rank lower")
    finally:
        shutil.rmtree(tmps)

    # a fixture tree: the real registry copied, then broken one way at a time
    tmp = tempfile.mkdtemp(prefix="rfoundry-boards-")
    try:
        # boards and platforms with what make print-vars reads (the Makefile, config/, boot/boot.mk), pins.h and the
        # boards' headers (their key enums)
        for top in ("boards", "platform", "config"):
            shutil.copytree(os.path.join(ROOT, top), os.path.join(tmp, top),
                            ignore=lambda d, names: [n for n in names if not (n.endswith((".toml", ".mk", ".ld", ".c"))
                                                                              or n == "pins.h"
                                                                              or (top == "boards" and n.endswith(".h"))
                                                                              or os.path.isdir(os.path.join(d, n)))])
        shutil.copy(os.path.join(ROOT, "Makefile"), tmp)
        os.makedirs(os.path.join(tmp, "boot"))
        shutil.copy(os.path.join(ROOT, "boot", "boot.mk"), os.path.join(tmp, "boot"))
        os.makedirs(os.path.dirname(os.path.join(tmp, FLASH_PARTS_SRC)))
        shutil.copy(os.path.join(ROOT, FLASH_PARTS_SRC), os.path.join(tmp, FLASH_PARTS_SRC))
        shutil.copytree(os.path.join(ROOT, "tools", "rfoundry", "rfoundry"), os.path.join(tmp, "tools", "rfoundry", "rfoundry"))
        for t in CODEC_TOOLS:
            open(os.path.join(tmp, "tools", t + ".py"), "w").close()
        os.makedirs(os.path.dirname(os.path.join(tmp, UI_SIM)))
        shutil.copy(os.path.join(ROOT, UI_SIM), os.path.join(tmp, UI_SIM))
        for b in board_dirs(ROOT):
            for p in _tomllib().load(open(os.path.join(ROOT, "boards", b, "board.toml"), "rb")).get("docs", {}).values():
                os.makedirs(os.path.dirname(os.path.join(tmp, p)), exist_ok=True)
                open(os.path.join(tmp, p), "w").close()
        ok(check(tmp) == [], "the copied registry is consistent: %s" % check(tmp)[:3])
        # a board with the keys the cases below break: a universal stub profile ([flash.stub] hold_power)
        one = next(b for b in board_dirs(tmp) if re.search(r"(?m)^hold_power = ",
                                                         open(os.path.join(tmp, "boards", b, "board.toml")).read()))
        path = os.path.join(tmp, "boards", one, "board.toml")
        good = open(path, encoding="utf-8").read()

        def broken(text, what, want):
            with open(path, "w", encoding="utf-8") as f:
                f.write(text)
            got = check(tmp)
            ok(any(want in p for p in got), "check finds %s (%s)" % (what, got[:2]))
            with open(path, "w", encoding="utf-8") as f:
                f.write(good)
        broken("new_key = 1\n" + good, "an unknown key", "unknown key")	# first: the file may end in a table
        broken(good.replace('id = "%s"' % one, 'id = "other"', 1), "an id that isn't the directory", "directory name")
        broken(re.sub(r'(?m)^family = ".*"$', 'family = "usb-dfu"', good), "a family's missing table", "needs flash.dfu")
        broken(good.replace('hardware = "', 'hardware = "missing/', 1), "a missing docs page", "doesn't exist")
        with open(path, "w", encoding="utf-8") as f:	# hardware notes kept out of the repository: no pages, name unlinked
            f.write(re.sub(r"(?ms)^\[docs\]\n.*?(?=^\[)", "", good))
        b = load(tmp)[one]
        ok(check(tmp) == [] and registry_docs.board_title(b, "").startswith(b.data["name"])
           and "](" not in registry_docs.board_title(b, ""),
           "a board without docs pages: %s" % (check(tmp)[:2] or registry_docs.board_title(b, "")))
        with open(path, "w", encoding="utf-8") as f:
            f.write(good)
        broken(re.sub(r'(?m)^gallery = ".*"$', 'gallery = "200x100"', good), "a display class the gallery lacks",
               "sim_geoms")
        broken(re.sub(r"(?m)^hold_power = .*$", "", good), "a missing stub key", "needs hold_power")
        broken(re.sub(r"(?m)^(\[flash\.stub\]\n)id = .*$", r"\1id = %d" % STUB_TEST_ID, good),
               "the test profiles' stub id", "reserved for the stub tools' test profiles")
        broken(re.sub(r"(?m)^(hold_power = .*)$", r"\1\nspi = { bus = 1, mode = 0, hz = 1000000 }", good),
               "a key of another platform's stub", "not a key of the stubtool stub")
        broken(re.sub(r"(?m)^(hold_power = .*)$", r"\1\nbridge = { uart = 0x14090000, mux = [0x11000034, 0x6000] }", good),
               "a bridged stub on a board that isn't part of another", "bridge is for a board that is part_of")
        if "hold_power = true" in good:
            with open(path, "w", encoding="utf-8") as f:
                f.write(re.sub(r"(?m)^(hold_power = .*)$", r'\1\nuart = 7', good))
            b = load(tmp)[one]
            prof = b.stub()
            ok(not [p for p in check(tmp) if "flash.stub" in p] and prof["uart"] == 7, "stub: the UART %r" % prof.get("uart"))
            with open(path, "w", encoding="utf-8") as f:
                f.write(good)
        broken(re.sub(r"(?m)^(\[flash\.bootloader\]\n)", r'\1hold = ["ptt", "no_such_key"]\n',
                      re.sub(r"(?m)^hold = \[.*\n", "", good)),
               "a key to hold the board doesn't have", "no_such_key is not a key of the board")
        if load(tmp)[one].family["update_mode"]:
            broken(re.sub(r"(?ms)^steps = \[.*?^\]\n", "steps = []\n", good, count=1),
                   "an update mode without the steps into it", "flash.bootloader.steps is empty")
        ymodem_self_test(tmp, ok)
        two = next(b for b in board_dirs(tmp) if b != one)
        other = _tomllib().load(open(os.path.join(tmp, "boards", two, "board.toml"), "rb"))["order"]
        broken(re.sub(r"(?m)^order = .*$", "order = %d" % other, good), "an order another board has", "also the")
        other = _tomllib().load(open(os.path.join(tmp, "boards", two, "board.toml"), "rb"))["aprs_tocall"]
        broken(re.sub(r"(?m)^aprs_tocall = .*$", 'aprs_tocall = "%s"' % other, good), "an APRS tocall another board has",
               "also the")
        broken(re.sub(r"(?m)^aprs_tocall = .*$", 'aprs_tocall = "0"', good), "the host tests' APRS tocall", "1-9 or A-Z")
        fm_c = [os.path.join(tmp, "boards", one, f) for f, text in _c_sources(os.path.join(tmp, "boards", one))
                if "hal_flash_map_t" in text]
        fm_good = open(fm_c[0], encoding="utf-8").read()
        with open(fm_c[0], "w", encoding="utf-8") as f:
            f.write(fm_good.replace("hal_flash_map_t", "hal_other_t"))
        ok(any("no hal_flash_map_t" in p for p in check(tmp)), "check finds a board without a flash map")
        with open(fm_c[0], "w", encoding="utf-8") as f:
            f.write(fm_good)
        mkp = os.path.join(tmp, "boards", one, "config.mk")
        mk_good = open(mkp, encoding="utf-8").read()
        with open(mkp, "w", encoding="utf-8") as f:
            f.write(mk_good + "BOARD_UNSUPPORTED += SCAN\n")
        ok(any("SCAN has no reason" in p for p in check(tmp)), "check finds a BOARD_UNSUPPORTED switch without a reason")
        with open(mkp, "w", encoding="utf-8") as f:
            f.write(mk_good + "CONFIG_SCAN ?= n\nBOARD_NOT_WRITTEN += SCAN\n")
        ok(any("BOARD_NOT_WRITTEN SCAN has no reason" in p for p in check(tmp)),
           "check finds a BOARD_NOT_WRITTEN switch without a reason")
        with open(mkp, "w", encoding="utf-8") as f:
            f.write(mk_good + "CONFIG_SCAN ?= n\nBOARD_UNSUPPORTED += SCAN\t# a\nBOARD_NOT_WRITTEN += SCAN\t# b\n")
        ok(any("in both BOARD_UNSUPPORTED and BOARD_NOT_WRITTEN" in p for p in check(tmp)),
           "check finds a switch in both lists")
        with open(mkp, "w", encoding="utf-8") as f:
            f.write(mk_good)
        pins = os.path.join(tmp, "boards", one, "pins.h")
        if os.path.isfile(pins):
            os.remove(pins)
            ok(any("hold_power needs" in p for p in check(tmp)) or "hold_power = true" not in good,
               "check finds a hold_power stub without the pins in pins.h")
            shutil.copy(os.path.join(ROOT, "boards", one, "pins.h"), pins)
        # a build option whose board.toml values differ from board.mk's
        opt = next((b for b in board_dirs(tmp) if "[[build_options]]" in open(os.path.join(tmp, "boards", b, "board.toml"),
                                                                             encoding="utf-8").read()), None)
        if opt:
            mk = os.path.join(tmp, "boards", opt, "board.mk")
            mk_good = open(mk, encoding="utf-8").read()
            with open(mk, "w", encoding="utf-8") as f:
                f.write(re.sub(r"(?m)^(\w+_VALUES\s*:=\s*)(\S+)\s+(\S+)", r"\1\3 \2", mk_good))
            ok(any("_VALUES" in p for p in check(tmp)), "check finds build option values that differ from board.mk")
            with open(mk, "w", encoding="utf-8") as f:
                f.write(mk_good)
        # a frame buffer too small for the board's gallery class
        fb = next((b for b in board_dirs(tmp) if "-DGFX_FB_BYTES=" in open(os.path.join(tmp, "boards", b, "board.mk"),
                                                                             encoding="utf-8").read()), None)
        if fb:
            mk = os.path.join(tmp, "boards", fb, "board.mk")
            mk_good = open(mk, encoding="utf-8").read()
            with open(mk, "w", encoding="utf-8") as f:
                f.write(re.sub(r"-DGFX_FB_BYTES=\d+u?", "-DGFX_FB_BYTES=512u", mk_good))
            ok(any("GFX_FB_BYTES 512" in p for p in check(tmp)), "check finds a frame buffer smaller than the panel")
            with open(mk, "w", encoding="utf-8") as f:
                f.write(mk_good)
        # a stock-file codec: a list of SHA-256 digests, its profile and sources from them
        st = next((b for b in board_dirs(tmp) if re.search(r"(?m)^stock = \[", open(os.path.join(tmp, "boards", b,
                                                                                           "board.toml")).read())), None)
        if st:
            sp = os.path.join(tmp, "boards", st, "board.toml")
            st_good = open(sp, encoding="utf-8").read()
            # the stock array, on one line or several (one digest a line, each with its comment)
            arr = re.search(r"(?ms)^stock = \[.*?\]$", st_good)
            first = re.search(r"[0-9a-f]{64}", arr.group(0)).group(0)
            put = lambda new: st_good[:arr.start()] + new + st_good[arr.end():]
            for text, what, want in ((put('stock = "%s"' % first),
                                      "a codec.stock that isn't a list", "a list expected"),
                                     (put('stock = ["%s", "%s"]' % (first, first)),
                                      "a stock file listed twice", "once"),
                                     (re.sub(r'(?m)^stock = \[', 'stock = ["abc", ', st_good),
                                      "a codec.stock entry that isn't a SHA-256", "SHA-256"),
                                     (put(arr.group(0) + '\nsources = ["x"]'),
                                      "codec.sources beside codec.stock", "comes from the stock files")):
                with open(sp, "w", encoding="utf-8") as f:
                    f.write(text)
                got = check(tmp)
                ok(any(want in q for q in got), "check finds %s (%s)" % (what, got[:2]))
            with open(sp, "w", encoding="utf-8") as f:
                f.write(st_good)
        # a board that runs another board's codec ([codec] from): that board must exist, and its table window must
        # lie inside this board's
        fr = next((b for b in board_dirs(tmp) if re.search(r"(?m)^from = \[", open(os.path.join(tmp, "boards", b,
                                                                                         "board.toml")).read())), None)
        if fr:
            ok(not any("codec.from" in p for p in check(tmp)), "a [codec] from whose windows agree passes")
            fp = os.path.join(tmp, "boards", fr, "board.toml")
            fr_good = open(fp, encoding="utf-8").read()
            with open(fp, "w", encoding="utf-8") as f:
                f.write(re.sub(r"(?m)^from = \[.*\]$", 'from = ["no-such-board"]', fr_good))
            ok(any("is not another board" in p for p in check(tmp)), "check finds a codec.from naming no board")
            with open(fp, "w", encoding="utf-8") as f:
                f.write(fr_good)
            ld = os.path.join(tmp, "boards", fr, "memory.ld")
            ld_good = open(ld, encoding="utf-8").read()
            with open(ld, "w", encoding="utf-8") as f:
                f.write(re.sub(r"(?m)^(__codec_tab_hi\s*=\s*)0x[0-9A-Fa-f]+;", r"\g<1>0x18000004;", ld_good))
            ok(any("table window must lie inside" in p for p in check(tmp)),
               "check finds a codec.from whose tables fall outside this board's window")
            with open(ld, "w", encoding="utf-8") as f:
                f.write(ld_good)
        # the build view's file names against the Makefile's
        mkf = os.path.join(tmp, "Makefile")
        mkf_good = open(mkf, encoding="utf-8").read()
        with open(mkf, "w", encoding="utf-8") as f:
            f.write(mkf_good.replace("TARGET := $(BUILD)/rfoundry_", "TARGET := $(BUILD)/rfoundry-", 1))
        ok(any("the build view says" in p for p in check(tmp)), "check finds a Makefile image name the build view lacks")
        with open(mkf, "w", encoding="utf-8") as f:
            f.write(mkf_good)
        with open(path, "w", encoding="utf-8") as f:
            f.write(good.replace('name = "', 'name = "Renamed ', 1))
        ok(any("out of date" in p for p in check(tmp)), "check finds a stale %s" % RFOUNDRY_JSON)
        os.remove(path)
        ok(any("no board.toml" in p for p in check(tmp)), "check finds a board directory without board.toml")
    finally:
        shutil.rmtree(tmp)
    print("boards self-test %s (%d failure%s)" % ("PASSED" if not fails else "FAILED", len(fails),
                                                 "" if len(fails) == 1 else "s"))
    return 1 if fails else 0


# ---------------------------------------------------------------------------------------------------------------

def generic_problems(root=ROOT):
    """AGENTS.md rule 4 over the tree: a radio's id or name outside its own places (tools/check_generic.py). Apart
    from check(), which the self-test runs on copies without git history."""
    import check_generic
    radios, docs, part_of = check_generic.registry_radios(root)
    return ["generic: %s" % p for p in check_generic.check(root, radios, docs, part_of)]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("list", help="board ids, one per line")
    p.add_argument("--platform", help="only the boards on this platform (a comma separated list: on any of them)")
    p.add_argument("--toolchain", help="only the boards whose platform builds with this toolchain ([toolchain] id; a "
                                       "comma separated list: any of them)")
    p.add_argument("--release", choices=RELEASES)
    p.add_argument("--comma", action="store_true", help="one line, comma separated")
    p = sub.add_parser("get", help="one value of one board (a list: one item per line)")
    p.add_argument("board")
    p.add_argument("path", nargs="?", default="")
    p = sub.add_parser("platform", help="one value of one platform's platform.toml (no id: the platform ids)")
    p.add_argument("id", nargs="?")
    p.add_argument("path", nargs="?", default="")
    p = sub.add_parser("builds", help="a board's images besides the default ('name make-args', one per line)")
    p.add_argument("board")
    p.add_argument("--extra", action="store_true", help="the [ci] extra configurations instead")
    p = sub.add_parser("json", help="the merged view")
    p.add_argument("--for", dest="view", choices=("all", "rfoundry", "site", "build"), default="all",
                   help="all: every field; rfoundry: the flashing tools' registry.json; site: the web site's boards; "
                        "build: the build view")
    g = p.add_mutually_exclusive_group()
    g.add_argument("--out", metavar="FILE")
    g.add_argument("--check", metavar="FILE", help="fail if FILE differs from what would be written")
    sub.add_parser("check", help="registry consistency")
    p = sub.add_parser("docs", help="rewrite the docs blocks generated from the registry")
    p.add_argument("--check", action="store_true", help="fail if a generated block is out of date; write nothing")
    p.add_argument("--floor", metavar="REF", help="fail when the README lists a radio lower than at REF")
    sub.add_parser("self-test")
    a = ap.parse_args(argv)
    try:
        if a.cmd == "self-test":
            return self_test()
        if a.cmd == "check":
            problems = check()
            problems += generic_problems()
            for p in problems:
                print("boards: %s" % p, file=sys.stderr)
            if not problems:
                print("boards: %d boards, %d platforms, consistent" % (len(load()), len(load_platforms())))
            return 1 if problems else 0
        if a.cmd == "docs":
            boards = load()
            problems = registry_docs.docs(ROOT, boards, check=a.check)
            if a.floor:
                new = registry_docs.generate(ROOT, boards)[0]["README.md"]
                problems += registry_docs.floor(ROOT, a.floor, new)
            for p in problems:
                print("boards: %s" % p, file=sys.stderr)
            if not problems:
                print("boards: docs %s%s" % ("current" if a.check else "written",
                                            ", nothing lower than %s" % a.floor if a.floor else ""))
            return 1 if problems else 0
        # the board's make variables cost a make run each: load only what the command reads
        boards = {} if a.cmd == "platform" else load(only=[a.board] if a.cmd in ("get", "builds") else None)
        if a.cmd == "list":
            ids = select(boards, load_platforms(), a.platform, a.release, a.toolchain)
            print(",".join(ids) if a.comma else "\n".join(ids))
        elif a.cmd in ("get", "platform"):
            if a.cmd == "platform":
                platforms = load_platforms()
                if a.id is None:
                    print("\n".join(platforms))
                    return 0
                if a.id not in platforms:
                    raise RegistryError("unknown platform %r (known: %s)" % (a.id, ", ".join(platforms)))
                what, v = a.id, platforms[a.id].data
            else:
                if a.board not in boards:
                    raise RegistryError("unknown board %r (known: %s)" % (a.board, ", ".join(boards)))
                what, v = a.board, full_view({a.board: boards[a.board]})["boards"][a.board]
            try:
                v = lookup(v, a.path)
            except KeyError:
                raise RegistryError("%s has no %s" % (what, a.path))
            if isinstance(v, dict):
                print(json.dumps(v, indent=1, ensure_ascii=False))
            else:
                for x in _flat(v if isinstance(v, list) else [v]):
                    print(json.dumps(x) if isinstance(x, (dict, bool)) or x is None else x)
        elif a.cmd == "builds":
            if a.board not in boards:
                raise RegistryError("unknown board %r (known: %s)" % (a.board, ", ".join(boards)))
            b = boards[a.board]
            for name, args in (b.ci_extra() if a.extra else b.builds()):
                print(" ".join([name] + args))
        elif a.cmd == "json":
            text = dumps({"rfoundry": rfoundry_view, "site": site_view, "build": build_view,
                          "all": full_view}[a.view](boards))
            if a.check:
                try:
                    with open(a.check, encoding="utf-8") as f:
                        same = f.read() == text
                except OSError:
                    same = False
                if not same:
                    print("boards: %s is out of date: run tools/boards.py json --for %s --out %s"
                          % (a.check, a.view, a.check), file=sys.stderr)
                    return 1
            elif a.out:
                with open(a.out, "w", encoding="utf-8") as f:
                    f.write(text)
            else:
                sys.stdout.write(text)
        return 0
    except (RegistryError, registry_docs.DocsError) as e:
        print("boards: %s" % e, file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
