# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""A vendor PC protocol over two USB bulk endpoints (boards.py family "usb-ymodem"): the stock firmware's command
session in normal mode, and the bootloader's YMODEM-like update. No USB class protocol: every exchange is bulk data.
The radio facts (USB ids, model strings and their frame formats, the accepted and the refused bootloaders) come from
the board's [flash.ymodem] table (docs/dev/board-registry.md); the protocol itself is described in the radio's
hardware page (the radios with the table: docs/feature-matrix.md, boards/*/board.toml).

What this module does, and what it never does:

  normal mode   open a session, identity and memory map queries, reads of program flash (from read_base) and of the
                SPI flash. Read only: the only commands it can frame are the read and info commands (READ_COMMANDS);
                there is no SPI flash write, no time setting, no codeplug write. So no write path can reach the SPI
                flash calibration.
  update mode   the bootloader handshake (it changes nothing), then, only for an accepted bootloader, the erase and
                the transfer of an image that prepare_image() checked: 1 KB blocks with CRC-16/XMODEM, padded with 0xFF.
                The bootloader always writes from its own fixed base (load_base); nothing here addresses flash below it.

The gates (each raises Refused before anything is sent that could change the radio):

  check_firmware  the model string must be one the board lists, the firmware version must start with an accepted
                  prefix and with none the board refuses
  check_loader    the bootloader string must be one the board lists as accepted; a refused one (a bootloader known to
                  break with this protocol) and any other string are refused
  prepare_image   size limits, the vector table, the padding, and the protected regions: the loader's erase is taken to
                  cover the whole area from load_base to the end of flash (which sectors it erases is not known), so a
                  [[flash.protect]] region there refuses the install
  trim_readout    a stock application readout written back (rfoundry stock-restore): the trailing 0xFF cut to a size
                  the loader takes, then prepare_image as any image
  Loader.install  runs only after a handshake whose bootloader passed check_loader, with an image from prepare_image

Linux binds its usblp printer driver to the radio's interface; usblp_bound() finds that through sysfs and
unbind_help() says how to release it. rfoundry never runs sudo or unbinds anything itself.

The tests run all of it against fakeymodem.py; nothing here opens a USB device unless connect() is called.
"""
import os
import re
import struct
import sys
import time

from . import protect

ACK = 0x06
C = 0x43		# 'C': the bootloader's "send the next part"
SOH, STX, EOT = 0x01, 0x02, 0x04
BLOCK = 1024
PAD_UNIT = 4096		# the image is padded to whole 4 KB units, so the last block is a full 1 KB one
HEADER_LEN = 130	# 0x00, 0xFF, then 128 bytes: the file name, NUL, the length in decimal ASCII, zero padded

# The commands a session may frame: read program flash, read SPI flash, info query. A write ('W'), the time setting
# ('T') and anything else are refused by _frame(), so no code path here can send them
CMD_READ_PROGMEM, CMD_READ_SPI, CMD_INFO = 0x47, 0x52, 0x56		# 'G', 'R', 'V'
REPLY_PROGMEM, REPLY_SPI = 0x53, 0x57					# 'S', 'W'
READ_COMMANDS = (CMD_READ_PROGMEM, CMD_READ_SPI, CMD_INFO)
PROGMEM_WINDOW = 0x100000	# the 'G' address encoding reaches offsets 0..0xFFFFF from read_base

# Info items (the hardware page's table): text items, area items (start, end inclusive, 32-bit little endian each)
INFO_VERSION, INFO_DEVICE_ID, INFO_DATE, INFO_DATA_FORMAT, INFO_GPS_FORMAT = 1, 2, 3, 4, 5
INFO_CPS_FORMAT, INFO_CUSTOM = 11, 13
TEXT_ITEMS = {INFO_VERSION: "firmware version", INFO_DATE: "reference date", INFO_DATA_FORMAT: "data format",
              INFO_GPS_FORMAT: "GPS format", INFO_CPS_FORMAT: "CPS format"}
AREA_ITEMS = {6: "voice prompts", 7: "font", 8: "unknown area", 9: "recordings", 10: "codeplug", 14: "boot logo",
              15: "CSV contacts"}
# The length byte of an info query for every item but 13. Spec gap: the hardware page gives the frame's shape but
# the length only for item 13 (10). 0 is a guess; a wrong one only makes the radio not answer a read-only query
INFO_LEN_DEFAULT = 0

NORMAL_TIMEOUT_S = 2.0
LOADER_TIMEOUT_S = 60.0		# the erase takes a while (hardware page, update protocol)


class ProtocolError(Exception):
    """The radio answered something else, or nothing."""


class Refused(Exception):
    """A safety gate said no. Nothing that changes the radio was sent."""


# ---------------------------------------------------------------------------------------------------------------
# board facts

def table(board):
    """The board's [flash.ymodem] table, or Refused when it has none."""
    y = getattr(board, "ymodem", None)
    if not y:
        raise Refused("the %s has no [flash.ymodem] table: rfoundry doesn't know its USB protocol" % board.name)
    return y


def model_format(board, model):
    """The frame format of a model string: {"name", "length_bytes", "chunk"}, or None for a model the board doesn't
    list."""
    return next((m for m in table(board)["models"] if m["name"] == model), None)


def check_firmware(board, model, version):
    """Refuse a write to a radio whose stock firmware identity is unknown or refused. model: the session's model
    string; version: info item 1."""
    y = table(board)
    if model_format(board, model) is None:
        raise Refused("the radio reports model %r, not one the %s lists (%s): refusing to write"
                      % (model, board.name, ", ".join(m["name"] for m in y["models"])))
    for prefix, why in sorted((y.get("refuse_firmware") or {}).items()):
        if (version or "").startswith(prefix):
            raise Refused("the radio runs firmware %s (%s...): %s. Refusing to write" % (version, prefix, why))
    if not any((version or "").startswith(p) for p in y["firmware"]):
        raise Refused("the radio runs firmware %r, which the %s's table doesn't list (%s): refusing to write an "
                      "unrecognized radio" % (version, board.name, ", ".join(y["firmware"])))


def check_loader(board, ident):
    """Refuse a bootloader that is refused by name or isn't one of the accepted ones."""
    y = table(board)
    why = (y.get("refuse_loaders") or {}).get(ident)
    if why is not None:
        raise Refused("the bootloader is %s: %s. Nothing was erased or written; switch the radio off" % (ident, why))
    if ident not in y["loaders"]:
        raise Refused("the bootloader reports %r, not one rfoundry knows for the %s (%s). Nothing was erased or "
                      "written; switch the radio off" % (ident, board.name, ", ".join(y["loaders"])))


def check_vectors(board, raw):
    """The image must start with a Cortex-M vector table the bootloader accepts: initial stack pointer in the board's
    sp range, reset, NMI and HardFault vectors Thumb addresses inside the image."""
    y = table(board)
    if len(raw) < 16:
        raise Refused("the image is %d bytes: too short for a vector table" % len(raw))
    sp, reset, nmi, hard = struct.unpack_from("<IIII", raw, 0)
    lo, hi = y["sp"]
    if not lo <= sp < hi:
        raise Refused("the image's initial stack pointer 0x%08X is outside 0x%08X..0x%08X, which the bootloader "
                      "refuses: not an image for the %s" % (sp, lo, hi - 1, board.name))
    base = y["load_base"]
    for name, v in (("reset", reset), ("NMI", nmi), ("HardFault", hard)):
        if not (v & 1 and base <= (v & ~1) < base + len(raw)):
            raise Refused("the image's %s vector 0x%08X is not a Thumb address inside the image (0x%08X..0x%08X): "
                          "not an image built for 0x%08X" % (name, v, base, base + len(raw) - 1, base))


def file_length(board, raw):
    """The length the update's header gives: the image as the vendor tool would send it, a file of at least the
    smallest size the board's table gives (the image padded with 0xFF to it), before the padding to 4 KB units. The
    vendor tool's header carries the file's own length while its blocks carry the 4 KB padding (hardware page, update
    protocol); this sends the same pair for our image."""
    return max(len(raw), table(board)["image"][0])


def prepare_image(board, raw):
    """The bytes the bootloader gets: the image checked and padded with 0xFF to the smallest size the board's table
    gives, then to whole 4 KB units. Refused when anything about it isn't safe to send. The header's length is
    file_length(board, raw)."""
    y = table(board)
    base = y["load_base"]
    if base != board.app_base:
        raise Refused("the bootloader writes from 0x%08X, the %s image starts at 0x%08X: refusing"
                      % (base, board.name, board.app_base))
    for plo, phi in board.protected:		# the bootloader and anything below the application
        if base < phi and plo < board.flash_end:
            raise Refused("the bootloader's area from 0x%08X overlaps the protected 0x%08X..0x%08X: refusing"
                          % (base, plo, phi - 1))
    lo, hi = y["image"]
    if len(raw) > hi:
        raise Refused("the image is %d bytes, more than the bootloader takes (%d)" % (len(raw), hi))
    check_vectors(board, raw)
    n = -(-file_length(board, raw) // PAD_UNIT) * PAD_UNIT
    if n > hi or base + n > board.flash_end:
        raise Refused("the image padded to %d bytes doesn't fit (at most %d, to 0x%08X)" % (n, hi, board.flash_end))
    # Which sectors the bootloader erases is not known (it may erase every sector from load_base, or only as many as
    # the header's length): take the whole area, so a protected region anywhere in it refuses the install
    try:
        protect.check_absolute(board, board.rom_base, base, board.flash_end, "erase and write")
    except protect.ProtectedError as e:
        raise Refused(str(e))
    return bytes(raw) + b"\xFF" * (n - len(raw))


def trim_readout(board, data):
    """A readout of the application area (program flash from load_base, as stock-read writes it, up to the end of
    flash) as an image the bootloader takes back: the trailing 0xFF (erased flash) cut off. Writing it back gives the
    same flash, as the update pads with 0xFF again. Refused when the readout doesn't fit the area, is empty, or has
    data past the largest image the bootloader takes."""
    y = table(board)
    area = board.flash_end - y["load_base"]
    if len(data) > area:
        raise Refused("the readout is %d bytes, more than the application area 0x%08X..0x%08X (%d): not a readout of "
                      "it" % (len(data), y["load_base"], board.flash_end - 1, area))
    raw = bytes(data).rstrip(b"\xFF")
    if not raw:
        raise Refused("the readout is all 0xFF: there is no firmware in it")
    hi = y["image"][1]
    if len(raw) > hi:
        raise Refused("the readout has data up to offset 0x%X, past the largest image the bootloader takes (0x%X): "
                      "it can't be written back whole" % (len(raw), hi))
    return raw


def header(name, length):
    """The update's 130-byte header: 0x00, 0xFF, the file name, NUL, the length in decimal ASCII, zero padded."""
    digits = str(length).encode()
    name = re.sub(r"[^A-Za-z0-9._-]", "_", os.path.basename(name or "rfoundry.bin")).encode()[:128 - 2 - len(digits)]
    body = name + b"\x00" + digits
    return b"\x00\xFF" + body + b"\x00" * (128 - len(body))


def crc16(data, crc=0):
    """CRC-16/XMODEM: polynomial 0x1021, initial value 0, no reflection."""
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) if crc & 0x8000 else crc << 1
            crc &= 0xFFFF
    return crc


def crc_bytes(data):
    return struct.pack(">H", crc16(data))	# high byte first


def plan_lines(board, image, name, length=None):
    """What install() sends, for --dry-run and before the confirmation. length: the header's (file_length)."""
    y = table(board)
    base = y["load_base"]
    blocks = len(image) // BLOCK
    length = len(image) if length is None else length
    return [
        "board %s, route: the bootloader's update mode over USB (%04X:%04X)" % (board.name, y["vid"], y["pid"]),
        "handshake 'R', 'M' 00 00 00 01, ACK: the bootloader names itself; accepted: %s" % ", ".join(y["loaders"]),
        "refused: %s" % (", ".join(sorted(y.get("refuse_loaders") or {})) or "none listed") + ", and any other",
        "then 'E' 00 00 00 00: the bootloader erases the application area from 0x%08X (which sectors exactly is not "
        "known: up to 0x%08X)" % (base, board.flash_end - 1),
        "header %r, length %d (the image, padded with 0xFF to at least %d bytes); sent padded with 0xFF to whole "
        "4 KB units, %d bytes" % (header(name, length)[2:].split(b"\x00")[0].decode(), length, y["image"][0],
                                  len(image)),
        "%d blocks of 1 KB, each with CRC-16/XMODEM, written by the bootloader to 0x%08X..0x%08X, then EOT"
        % (blocks, base, base + len(image) - 1),
    ] + ["never erased or written: 0x%08X..0x%08X (the bootloader and what lies below the application)"
         % (lo, hi - 1) for lo, hi in board.protected] + \
        ["never erased or written: " + protect.describe(p) for p in protect.entries(board)]


# ---------------------------------------------------------------------------------------------------------------
# the wire

class Wire:
    """Byte stream over a packet link: link.write(bytes) sends one transfer, link.read(timeout_s) returns one packet
    (b"" when nothing came)."""

    def __init__(self, link, timeout=NORMAL_TIMEOUT_S):
        self.link, self.timeout, self.buf = link, timeout, b""

    def send(self, data):
        self.buf = b""		# a late byte of an earlier answer must not be taken for this one's
        self.link.write(bytes(data))

    def _fill(self, what):
        got = self.link.read(self.timeout)
        if not got:
            raise ProtocolError("no answer to %s" % what)
        self.buf += bytes(got)

    def recv(self, n, what):
        while len(self.buf) < n:
            self._fill(what)
        out, self.buf = self.buf[:n], self.buf[n:]
        return out

    def recv_some(self, what):
        if not self.buf:
            self._fill(what)
        out, self.buf = self.buf, b""
        return out

    def expect(self, want, what):
        got = self.recv(len(want), what)
        if got != want:
            raise ProtocolError("%s: expected %s, got %s" % (what, want.hex(" "), got.hex(" ")))


# ---------------------------------------------------------------------------------------------------------------
# normal mode

class StockSession:
    """The stock firmware's PC session: identity and memory reads. Read only."""

    def __init__(self, link, board, log=None):
        self.board, self.y = board, table(board)
        self.wire = Wire(link, NORMAL_TIMEOUT_S)
        self.log = log or (lambda m: None)
        self.model = self.fmt = None
        self.custom = {}
        self.spi_mode = False

    def open(self):
        """PSEARCH, PASSSTA, SYSINFO, the codeplug area and the item 13 check. Refused for a model the board doesn't
        list, a programming password or an unexpected item 13 reply; the radio is left alone then (nothing of it
        changes)."""
        w = self.wire
        w.send(b"PSEARCH")
        r = w.recv_some("PSEARCH")
        if r[:1] != bytes([ACK]):
            raise ProtocolError("PSEARCH: no ACK (%s): the radio isn't in normal mode, or isn't this kind of radio"
                                % r[:8].hex(" "))
        model = r[1:] or w.recv_some("PSEARCH")
        self.model = model.rstrip(b"\x00 \r\n").decode("ascii", "replace")
        self.fmt = model_format(self.board, self.model)
        if self.fmt is None:
            raise Refused("the radio reports model %r, not one the %s lists (%s): stopped"
                          % (self.model, self.board.name, ", ".join(m["name"] for m in self.y["models"])))
        w.send(b"PASSSTA")
        if w.recv(3, "PASSSTA") != b"\x50\x00\x00":
            raise Refused("the radio has a programming password: rfoundry stops (remove it with the vendor CPS)")
        w.send(b"SYSINFO")
        w.expect(bytes([ACK]), "SYSINFO")
        self.codeplug = self.area(10)
        for a in (0x00, 0x10, 0x20):
            self.custom[a] = self.info(INFO_CUSTOM, a, 10)
        # The vendor tool stops unless byte 1 of the 0x20 reply is 0xFF; what else means is not known, so this stops too
        c = self.custom[0x20]
        if len(c) < 2 or c[1] != 0xFF:
            raise Refused("item 13 at 0x20 is %s, not 0xFF at byte 1: an unknown radio state, stopped" % c.hex(" "))
        return self.model

    def _frame(self, cmd, addr3, length):
        if cmd not in READ_COMMANDS:
            raise Refused("command 0x%02X is not a read: this session never writes" % cmd)
        n = struct.pack("<H", length) if self.fmt["length_bytes"] == 2 else bytes([length])
        if length > (0xFFFF if self.fmt["length_bytes"] == 2 else 0xFF):
            raise ValueError("length %d doesn't fit the frame" % length)
        return bytes([cmd]) + bytes(addr3) + n

    def _ack(self, what):
        self.wire.send(bytes([ACK]))
        self.wire.expect(bytes([ACK]), what + " (ACK)")

    def info(self, item, addr=0, length=INFO_LEN_DEFAULT):
        """Info query: the item's data bytes."""
        w = self.wire
        w.send(bytes([CMD_INFO, (addr >> 8) & 0xFF, addr & 0xFF, length, item]))
        h = w.recv(3, "info item %d" % item)
        if h[0] != CMD_INFO:
            raise ProtocolError("info item %d: reply %s" % (item, h.hex(" ")))
        data = w.recv(h[2], "info item %d" % item)
        self._ack("info item %d" % item)
        return data

    def text(self, item):
        return self.info(item).rstrip(b"\x00\xFF").decode("ascii", "replace")

    def area(self, item):
        d = self.info(item)
        if len(d) < 8:
            raise ProtocolError("info item %d: %d bytes, an area is 8" % (item, len(d)))
        return struct.unpack_from("<II", d, 0)

    def version(self):
        return self.text(INFO_VERSION)

    def _read(self, cmd, reply, addr3, n, what):
        w = self.wire
        w.send(self._frame(cmd, addr3, n))
        hl = 4 + self.fmt["length_bytes"]
        h = w.recv(hl, what)
        got = h[4] if hl == 5 else struct.unpack_from("<H", h, 4)[0]
        if h[0] != reply or h[1:4] != bytes(addr3) or got != n:
            raise ProtocolError("%s: reply header %s" % (what, h.hex(" ")))
        data = w.recv(n, what)
        self._ack(what)
        return data

    def read_progmem(self, addr, n, progress=None):
        """Program flash [addr, addr + n), absolute addresses from read_base up to the end of flash."""
        base = self.y["read_base"]
        if addr < base or addr + n > min(base + PROGMEM_WINDOW, self.board.flash_end) or n < 0:
            raise ValueError("program flash reads reach 0x%08X..0x%08X"
                             % (base, min(base + PROGMEM_WINDOW, self.board.flash_end) - 1))
        out = bytearray()
        while len(out) < n:
            off = addr - base + len(out)
            k = min(self.fmt["chunk"], n - len(out))
            a3 = (((off >> 16) & 0xF) << 4, (off >> 8) & 0xFF, off & 0xFF)
            out += self._read(CMD_READ_PROGMEM, REPLY_PROGMEM, a3, k, "program flash read at 0x%08X" % (addr + len(out)))
            if progress:
                progress(len(out), n)
        return bytes(out)

    def enter_spi(self):
        w = self.wire
        w.send(b"\xFF\xFF\xFF\xFF\x0C" + self.model.encode())
        w.expect(bytes([ACK]), "SPI mode")
        w.send(b"\x02")
        w.expect(b"\xFF" * 8, "SPI mode")
        self._ack("SPI mode")
        self.spi_mode = True

    def read_spi(self, addr, n, progress=None):
        """SPI flash [addr, addr + n)."""
        size = getattr(self.board, "spi_size", 0)
        if not size:
            raise ValueError("the %s's SPI flash size is not known (board.toml backup.spi_size)" % self.board.name)
        if addr < 0 or n < 0 or addr + n > size:
            raise ValueError("SPI flash reads reach 0x000000..0x%06X" % (size - 1))
        if not self.spi_mode:
            self.enter_spi()
        out = bytearray()
        while len(out) < n:
            a = addr + len(out)
            k = min(self.fmt["chunk"], n - len(out))
            out += self._read(CMD_READ_SPI, REPLY_SPI, struct.pack("<I", a)[:3], k, "SPI flash read at 0x%06X" % a)
            if progress:
                progress(len(out), n)
        return bytes(out)

    def close(self):
        """A lone ACK: the radio leaves PC mode and restarts normally (writes nothing)."""
        try:
            self.wire.send(bytes([ACK]))
        except Exception:
            pass


# ---------------------------------------------------------------------------------------------------------------
# update mode

class Loader:
    """The bootloader's update mode. handshake() reads its name and runs check_loader; install() runs only after a
    handshake that passed."""

    def __init__(self, link, board, log=None, timeout=LOADER_TIMEOUT_S):
        self.board = board
        table(board)
        self.wire = Wire(link, timeout)
        self.log = log or (lambda m: None)
        self.ident = None
        self.accepted = False

    def identify(self):
        """Steps 1-3: 'R', 'M' frame, ACK; the bootloader's name. Changes nothing."""
        w = self.wire
        w.send(b"R")
        r = w.recv(1, "'R'")
        if r != bytes([ACK]):
            raise ProtocolError("'R': %s, not ACK: the radio isn't in its update mode" % r.hex())
        w.send(b"M\x00\x00\x00\x01")
        h = w.recv(3, "'M'")
        if h[:2] != b"M\x01":
            raise ProtocolError("'M': %s" % h.hex(" "))
        w.send(bytes([ACK]))
        self.ident = w.recv(h[2], "the bootloader's name").rstrip(b"\x00 \r\n").decode("ascii", "replace")
        return self.ident

    def handshake(self):
        """identify(), then the gate. Refused leaves the radio as it was."""
        self.accepted = False
        ident = self.identify()
        check_loader(self.board, ident)
        self.accepted = True
        return ident

    def install(self, image, name="rfoundry.bin", progress=None, length=None):
        """Steps 4-9: erase, header, blocks, EOT. image: from prepare_image(); length: the header's, file_length()
        (default: the image's own)."""
        if not self.accepted:
            raise Refused("no accepted bootloader handshake: nothing erased")
        if len(image) % PAD_UNIT or not image:
            raise Refused("the image isn't padded to whole 4 KB units (prepare_image): nothing erased")
        length = len(image) if length is None else length
        if not len(image) - PAD_UNIT < length <= len(image):
            raise Refused("the header's length %d doesn't match the %d bytes sent: nothing erased" % (length, len(image)))
        w = self.wire
        w.send(b"E\x00\x00\x00\x00")
        w.expect(bytes([ACK]), "erase")
        w.send(b"1")
        w.expect(b"C", "'1'")
        w.send(bytes([SOH]))
        w.expect(b"C", "SOH")
        h = header(name, length)
        w.send(h)
        w.send(crc_bytes(h[2:]))
        w.expect(bytes([ACK]), "header")
        w.expect(b"C", "header")
        total = len(image) // BLOCK
        for i in range(total):
            n = (i + 1) & 0xFF
            block = image[i * BLOCK:(i + 1) * BLOCK]
            w.send(bytes([STX]))
            w.expect(b"C", "block %d" % (i + 1))
            w.send(bytes([n, 0xFF - n]) + block)
            w.send(crc_bytes(block))
            w.expect(bytes([ACK]), "block %d" % (i + 1))
            if progress:
                progress(i + 1, total)
        w.send(bytes([EOT]))
        w.expect(b"C", "EOT")


# ---------------------------------------------------------------------------------------------------------------
# USB

class UsbLink:
    """Interface 0's first OUT and first IN endpoint of a pyusb device."""

    def __init__(self, usb, dev, ep_out, ep_in):
        self.usb, self.dev, self.ep_out, self.ep_in = usb, dev, ep_out, ep_in

    def write(self, data):
        self.ep_out.write(data, timeout=5000)

    def read(self, timeout_s):
        try:
            return bytes(self.ep_in.read(self.ep_in.wMaxPacketSize, timeout=int(timeout_s * 1000)))
        except self.usb.core.USBTimeoutError:
            return b""

    def close(self):
        try:
            self.usb.util.release_interface(self.dev, 0)
            self.usb.util.dispose_resources(self.dev)
        except Exception:
            pass


def usblp_bound(vid, pid, sysfs="/sys"):
    """The interfaces of vid:pid that Linux's usblp printer driver holds (["1-2:1.0"]): sysfs only, nothing is
    opened. [] elsewhere."""
    drv = os.path.join(sysfs, "bus", "usb", "drivers", "usblp")
    out = []
    try:
        names = sorted(os.listdir(drv))
    except OSError:
        return out
    for n in names:
        m = re.fullmatch(r"(\d+-[\d.]+):\d+\.\d+", n)
        if not m:
            continue
        dev = os.path.join(sysfs, "bus", "usb", "devices", m.group(1))
        try:
            with open(os.path.join(dev, "idVendor")) as f:
                v = int(f.read().strip(), 16)
            with open(os.path.join(dev, "idProduct")) as f:
                p = int(f.read().strip(), 16)
        except (OSError, ValueError):
            continue
        if (v, p) == (vid, pid):
            out.append(n)
    return out


def unbind_help(vid, pid, interfaces):
    """How the user releases the interface from usblp. rfoundry runs none of it."""
    lines = ["Linux's printer driver (usblp) holds the radio's USB interface (%s), so rfoundry can't open it. "
             "rfoundry doesn't change your system; release it yourself, one of:" % ", ".join(interfaces)]
    for n in interfaces:
        lines.append("  echo -n %s | sudo tee /sys/bus/usb/drivers/usblp/unbind      (until the radio is replugged)"
                     % n)
    lines.append("  sudo modprobe -r usblp      (unloads the driver; only when no printer uses it)")
    lines.append("  a udev rule that gives your user the device and unbinds usblp for %04x:%04x whenever it appears"
                 % (vid, pid))
    return "\n".join(lines)


def permission_hint(vid, pid):
    """Access denied: the device node belongs to another group (a printer interface's is often group lp, 0664)."""
    if not sys.platform.startswith("linux"):
        return "access to the radio's USB device was denied: close other programs that use it, unplug and replug it"
    return ("Linux: your user can't open the radio's USB device. Either join the group that owns it (often lp: "
            "sudo usermod -aG lp $USER, then log in again), or add a udev rule and replug the radio:\n"
            "  echo 'SUBSYSTEM==\"usb\", ATTRS{idVendor}==\"%04x\", ATTRS{idProduct}==\"%04x\", MODE=\"0660\", "
            "TAG+=\"uaccess\"' | sudo tee /etc/udev/rules.d/50-rfoundry-usb.rules\n"
            "  sudo udevadm control --reload-rules && sudo udevadm trigger\n"
            "rfoundry runs none of this itself" % (vid, pid))


def import_usb():
    try:
        import usb.core
        import usb.util
    except ImportError:
        raise ProtocolError("pyusb is not installed: pip install pyusb libusb-package (or use the rfoundry executable)")
    return usb


def _backend():
    try:
        import libusb_package
        return libusb_package.get_libusb1_backend()
    except Exception:
        return None


def find(usb, board):
    y = table(board)
    try:
        return list(usb.core.find(find_all=True, idVendor=y["vid"], idProduct=y["pid"], backend=_backend()))
    except usb.core.NoBackendError:
        raise ProtocolError("no libusb found: macOS 'brew install libusb', Linux 'apt install libusb-1.0-0', or "
                            "pip install libusb-package")


def describe(usb, dev):
    """The device's descriptors (reading them sends nothing to the radio's firmware): {strings, bcdDevice,
    interfaces: [{number, class, endpoints: [(address, type, max packet)]}]}."""
    def s(i):
        if not i:
            return None
        try:
            return usb.util.get_string(dev, i)
        except Exception as e:
            return "? (%s)" % e
    out = {"manufacturer": s(dev.iManufacturer), "product": s(dev.iProduct), "serial": s(dev.iSerialNumber),
           "bcdDevice": "%04X" % dev.bcdDevice, "interfaces": []}
    types = {0: "control", 1: "isochronous", 2: "bulk", 3: "interrupt"}
    for cfg in dev:
        for intf in cfg:
            out["interfaces"].append({
                "config": cfg.bConfigurationValue, "number": intf.bInterfaceNumber, "alt": intf.bAlternateSetting,
                "class": "%02X/%02X/%02X" % (intf.bInterfaceClass, intf.bInterfaceSubClass, intf.bInterfaceProtocol),
                "endpoints": [("0x%02X" % e.bEndpointAddress, types[e.bmAttributes & 3], e.wMaxPacketSize)
                              for e in intf]})
    return out


def open_link(usb, dev, board):
    """Claim interface 0 and take its first OUT and IN endpoints. On Linux the usblp check comes first: rfoundry
    doesn't detach the kernel driver, it says how to."""
    y = table(board)
    if sys.platform.startswith("linux"):
        held = usblp_bound(y["vid"], y["pid"])
        if held:
            raise ProtocolError(unbind_help(y["vid"], y["pid"], held))
        try:
            if dev.is_kernel_driver_active(0):
                raise ProtocolError("a kernel driver holds the radio's interface 0: unbind it (see 'rfoundry detect "
                                    "--board %s')" % board.id)
        except (NotImplementedError, usb.core.USBError):
            pass
    try:
        dev.set_configuration(1)
    except usb.core.USBError as e:
        if getattr(e, "errno", None) == 13:
            raise ProtocolError(permission_hint(y["vid"], y["pid"]))
        # already configured
    intf = dev.get_active_configuration()[(0, 0)]
    out = usb.util.find_descriptor(intf, custom_match=lambda e: usb.util.endpoint_direction(e.bEndpointAddress)
                                   == usb.util.ENDPOINT_OUT)
    inp = usb.util.find_descriptor(intf, custom_match=lambda e: usb.util.endpoint_direction(e.bEndpointAddress)
                                   == usb.util.ENDPOINT_IN)
    if out is None or inp is None:
        raise ProtocolError("interface 0 has no OUT and IN endpoint pair")
    try:
        usb.util.claim_interface(dev, 0)
    except usb.core.USBError as e:
        if getattr(e, "errno", None) == 13:
            raise ProtocolError(permission_hint(y["vid"], y["pid"]))
        raise ProtocolError("can't claim the radio's interface 0: %s (close the vendor CPS and other tools)" % e)
    return UsbLink(usb, dev, out, inp)


def connect(board, wait_s=0, log=None, sleep=time.sleep):
    """The radio's link, waiting up to wait_s for it to appear. Exactly one device with the board's ids."""
    usb = import_usb()
    end = time.monotonic() + wait_s
    while True:
        devs = find(usb, board)
        if len(devs) == 1:
            return open_link(usb, devs[0], board)
        if len(devs) > 1:
            raise ProtocolError("%d devices with the radio's USB ids: connect only one" % len(devs))
        if time.monotonic() >= end:
            y = table(board)
            raise ProtocolError("no radio %04X:%04X on USB" % (y["vid"], y["pid"]))
        sleep(0.5)
