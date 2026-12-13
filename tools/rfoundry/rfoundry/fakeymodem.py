# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""A fake radio for usbymodem.py (family "usb-ymodem"), for the tests and rfoundry's --simulate: the stock firmware's
PC session in normal mode, or the bootloader's update mode, over a packet link (write one transfer, read one packet of
at most max_packet bytes).

It keeps a program flash model (1 MB from flash_base; the bootloader sector is never readable) and a sparse SPI flash,
and records everything a test checks: every command it got (commands), writes of any kind it was sent (writes: a read
only session must leave this empty), whether the bootloader erased (erased), what it wrote where, programming below
the load base and a header length that doesn't match the blocks sent (violations), and a lone ACK that restarts the
radio (restarted).
"""
import random
import struct

from . import usbymodem as ym

ACK = bytes([ym.ACK])


def flash_model(board, rng=None):
    """A 1 MB program flash: a bootloader and a configuration block below the application, a stock application."""
    rng = rng or random.Random(5)
    size = board.flash_end - board.rom_base
    data = bytearray(rng.getrandbits(8) for _ in range(board.app_base - board.rom_base))
    app = struct.pack("<IIII", 0x2001FF00, board.app_base | 0x1C1, board.app_base | 0x201, board.app_base | 0x203)
    data += app + bytes(rng.getrandbits(8) for _ in range(0x2000 - len(app)))
    data += b"\xFF" * (size - len(data))
    return data


class FakeRadio:
    """mode "normal" (stock firmware running) or "loader" (update mode)."""

    def __init__(self, board, mode="normal", model=None, version="L02.02.001", loader=None, password=False,
                 custom20=None, flash=None, spi=None, max_packet=64, areas=None):
        y = ym.table(board)
        self.board, self.y, self.mode = board, y, mode
        self.model = model if model is not None else y["models"][-1]["name"]
        self.version, self.password = version, password
        self.loader = loader if loader is not None else y["loaders"][0]
        self.custom = {0x00: bytes(range(10)), 0x10: bytes(10), 0x20: custom20 if custom20 is not None else
                       b"\x00\xFF" + bytes(8)}
        self.areas = areas or {6: (0x14B000, 0x159FFF), 7: (0x0FB000, 0x141FFF), 8: (0x142000, 0x144FFF),
                               9: (0, 0), 10: (0x001000, 0x0FAFFF), 14: (0x145000, 0x14AFFF), 15: (0x246000, 0xFFFFFF)}
        self.flash = bytearray(flash if flash is not None else flash_model(board))
        self.spi = dict(spi or {})		# sparse: address -> byte; unset reads 0xFF
        self.max_packet = max_packet
        self.out = bytearray()
        self.commands, self.writes, self.violations = [], [], []
        self.erased = False
        self.restarted = False
        self.state = "idle"
        self.header = None
        self.blocks = []
        self.done = False
        self.pending = None

    # the link
    def write(self, data):
        data = bytes(data)
        self.commands.append(data)
        (self._normal if self.mode == "normal" else self._loader)(data)

    def read(self, timeout_s):
        n = min(self.max_packet, len(self.out))
        pkt, self.out = bytes(self.out[:n]), self.out[n:]
        return pkt

    def close(self):
        pass

    def _say(self, b):
        self.out += b

    def fmt(self):
        return ym.model_format(self.board, self.model) or {"length_bytes": 1, "chunk": 40}

    def spi_read(self, a, n):
        return bytes(self.spi.get(a + i, 0xFF) for i in range(n))

    # normal mode
    def _normal(self, d):
        if self.state == "await-ack":		# after a read reply: host ACK, radio ACK
            if d == ACK:
                self._say(ACK)
            self.state = "session" if not self.spi_entered() else "spi"
            return
        if self.state == "spi-1":
            if d == b"\x02":
                self._say(b"\xFF" * 8)
                self.state = "spi-2"
            return
        if self.state == "spi-2":
            if d == ACK:
                self._say(ACK)
                self.state = "spi"
            return
        if d == b"PSEARCH":
            self._say(ACK + self.model.encode())
            self.state = "found"
        elif d == b"PASSSTA" and self.state == "found":
            self._say(b"\x50\x01\x00" if self.password else b"\x50\x00\x00")
            self.state = "found" if self.password else "pass"
        elif d == b"SYSINFO" and self.state == "pass":
            self._say(ACK)
            self.state = "session"
        elif d == ACK and self.state in ("idle", "found", "pass", "session", "spi"):
            self.restarted = True
            self.state = "idle"
        elif d.startswith(b"\xFF\xFF\xFF\xFF\x0C") and self.state == "session":
            if d[5:] == self.model.encode():
                self._say(ACK)
                self.state = "spi-1"
        elif self.state in ("session", "spi") and d:
            self._frame(d)

    def spi_entered(self):
        return self.pending == "spi"

    def _frame(self, d):
        cmd = d[0]
        if cmd in (0x57, 0x54):			# 'W' SPI write, 'T' time setting: a read only host never sends these
            self.writes.append(d)
            self._say(ACK)
            return
        if cmd == ym.CMD_INFO and len(d) == 5:
            item, addr = d[4], (d[1] << 8) | d[2]
            if item == ym.INFO_CUSTOM:
                data = self.custom.get(addr, bytes(10))[:d[3] or 10]
            elif item == ym.INFO_VERSION:
                data = self.version.encode()
            elif item in self.areas:
                data = struct.pack("<II", *self.areas[item])
            elif item in ym.TEXT_ITEMS:
                data = {3: b"2018-07-10", 4: b"D1.00.02.002", 5: b"S1.00.01.001", 11: b"C1.00.01.001"}[item]
            else:
                data = b""
            self._say(bytes([ym.CMD_INFO, item, len(data)]) + data)
            self.pending = "spi" if self.state == "spi" else None
            self.state = "await-ack"
            return
        lb = self.fmt()["length_bytes"]
        if len(d) != 4 + lb:
            return
        n = d[4] if lb == 1 else struct.unpack_from("<H", d, 4)[0]
        if cmd == ym.CMD_READ_PROGMEM and self.state == "session":
            off = ((d[1] >> 4) << 16) | (d[2] << 8) | d[3]
            a = self.y["read_base"] - self.board.rom_base + off
            if a + n > len(self.flash):
                return
            self._say(bytes([ym.REPLY_PROGMEM]) + d[1:])
            self._say(bytes(self.flash[a:a + n]))
            self.pending = None
        elif cmd == ym.CMD_READ_SPI and self.state == "spi":
            a = d[1] | (d[2] << 8) | (d[3] << 16)
            self._say(bytes([ym.REPLY_SPI]) + d[1:] + self.spi_read(a, n))
            self.pending = "spi"
        else:
            return
        self.state = "await-ack"

    # update mode
    def _loader(self, d):
        s = self.state
        if s == "idle" and d == b"R":
            self._say(ACK)
            self.state = "r"
        elif s == "r" and d == b"M\x00\x00\x00\x01":
            self._say(b"M\x01" + bytes([len(self.loader)]))
            self.state = "m"
        elif s == "m" and d == ACK:
            self._say(self.loader.encode())
            self.state = "named"
        elif s == "named" and d == b"E\x00\x00\x00\x00":
            # the whole area from the load base: which sectors the real one erases is not known
            lo = self.y["load_base"] - self.board.rom_base
            self.flash[lo:] = b"\xFF" * (len(self.flash) - lo)
            self.erased = True
            self._say(ACK)
            self.state = "erased"
        elif s == "erased" and d == b"1":
            self._say(b"C")
            self.state = "one"
        elif s == "one" and d == bytes([ym.SOH]):
            self._say(b"C")
            self.state = "header"
        elif s == "header" and len(d) == ym.HEADER_LEN:
            self.header = d
            self.state = "header-crc"
        elif s == "header-crc" and len(d) == 2:
            if d == ym.crc_bytes(self.header[2:]):
                self._say(ACK + b"C")
                self.state = "blocks"
        elif s == "blocks" and d == bytes([ym.STX]):
            self._say(b"C")
            self.state = "block"
        elif s == "block" and len(d) == 2 + ym.BLOCK:
            want = (len(self.blocks) + 1) & 0xFF
            if d[0] != want or d[1] != 0xFF - want:
                self.violations.append("block number %d, expected %d" % (d[0], want))
            self.pending = d[2:]
            self.state = "block-crc"
        elif s == "block-crc" and len(d) == 2:
            if d == ym.crc_bytes(self.pending):
                a = self.y["load_base"] - self.board.rom_base + len(self.blocks) * ym.BLOCK
                if a < self.y["load_base"] - self.board.rom_base:
                    self.violations.append(a)
                for i, b in enumerate(self.pending):
                    if self.flash[a + i] != 0xFF and b != 0xFF:
                        self.violations.append(self.board.rom_base + a + i)
                    self.flash[a + i] &= b
                self.blocks.append(self.pending)
                self._say(ACK)
            self.state = "blocks"
        elif s == "blocks" and d == bytes([ym.EOT]):
            # the vendor tool's pair (hardware page, update protocol): the header has the file's length, at least the
            # smallest image, and the blocks that length padded to whole 4 KB units
            n, sent = self.length_in_header()[1], len(self.blocks) * ym.BLOCK
            if not (sent - ym.PAD_UNIT < n <= sent and n >= self.y["image"][0] and sent % ym.PAD_UNIT == 0):
                self.violations.append("header length %d for %d bytes sent" % (n, sent))
            self._say(b"C")
            self.done = True
            self.state = "done"

    def length_in_header(self):
        body = self.header[2:]
        name, rest = body.split(b"\x00", 1)
        return name.decode(), int(rest.split(b"\x00", 1)[0])
