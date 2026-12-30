#!/usr/bin/env python3
"""Flash, read or update a RadioFoundry RT-4D AT32 over K1 without the green loader.

The radio must be running a diagnostic build with the resident K1 updater (K1_UPDATE=y).
The script sends KISS 0x0B "AT32", talks to the updater's binary frame protocol, and
can either write the app window (0x08002800..0x0803DFFF, preserving the top 8 KB
updater and the factory bootloader), or dump the internal flash (read-only).

    .venv/bin/python flash_firmware_k1.py --file ../RadioFoundry-full/build/rt4d/rfoundry_rt4d_diag.bin
    .venv/bin/python flash_firmware_k1.py --dump rt4d-internal-flash.bin
    .venv/bin/python flash_firmware_k1.py --read-app app-from-radio.bin
"""
from __future__ import annotations

import argparse
import hashlib
import struct
import sys
import time
import zlib
from pathlib import Path

import serial

APP_BASE = 0x08002800
APP_LIMIT = 0x0803E000
UPD_BASE = 0x0803E000
UPD_SIZE = 0x2000
PAGE = 0x800
CHUNK = 512
SYNC = b"\xA5\x5A"
KISS_AT32_UPDATE = b"\xC0\x0B" + b"AT32" + b"\xC0"
T_INFO = 0x01
T_ERASE = 0x02
T_WRITE = 0x03
T_READ = 0x04
T_FINISH = 0x05
T_REBOOT = 0x06


def frame(typ: int, payload: bytes = b"", reply: bool = False) -> bytes:
    body = bytes([typ | (0x80 if reply else 0)]) + struct.pack("<H", len(payload)) + payload
    crc = zlib.crc32(body) & 0xFFFFFFFF
    return SYNC + body + struct.pack("<I", crc)


class Updater:
    def __init__(self, port: str, baud: int = 115200, timeout: float = 1.0):
        self.ser = serial.Serial(port, baud, timeout=0.02, write_timeout=5, dsrdtr=False, rtscts=False)
        self.buf = bytearray()
        self.timeout = timeout

    def close(self):
        try:
            self.ser.close()
        except Exception:
            pass

    def _extract(self):
        while True:
            i = self.buf.find(SYNC)
            if i < 0:
                if len(self.buf) > 8192:
                    del self.buf[:-4096]
                return None
            if i:
                del self.buf[:i]
            if len(self.buf) < 9:
                return None
            typ = self.buf[2]
            ln = self.buf[3] | (self.buf[4] << 8)
            if ln > 520:
                del self.buf[:2]
                continue
            total = 5 + ln + 4
            if len(self.buf) < total:
                return None
            payload = bytes(self.buf[5:5 + ln])
            crc = struct.unpack_from("<I", self.buf, 5 + ln)[0]
            if (zlib.crc32(bytes(self.buf[2:5 + ln])) & 0xFFFFFFFF) != crc:
                del self.buf[:2]
                continue
            del self.buf[:total]
            return typ, payload

    def read_reply(self, typ: int, timeout: float | None = None, raw_len: int | None = None):
        deadline = time.monotonic() + (self.timeout if timeout is None else timeout)
        while time.monotonic() < deadline:
            got = self._extract()
            if got:
                rtyp, payload = got
                if rtyp == (typ | 0x80):
                    if raw_len is not None and len(payload) != raw_len:
                        raise RuntimeError(f"reply type {rtyp:#x}: length {len(payload)} want {raw_len}")
                    return payload
                # ignore stale frames
                continue
            chunk = self.ser.read(4096)
            if chunk:
                self.buf.extend(chunk)
        return None

    def transact(self, typ: int, payload: bytes = b"", tries: int = 3, timeout: float | None = None,
                 raw_len: int | None = None):
        for attempt in range(1, tries + 1):
            self.ser.write(frame(typ, payload))
            self.ser.flush()
            rep = self.read_reply(typ, timeout, raw_len)
            if rep is not None:
                return rep
            print(f"[k1] no reply to op {typ:#04x} (try {attempt}/{tries})", flush=True)
        raise TimeoutError(f"updater did not answer op {typ:#04x}")

    def enter(self):
        self.buf.clear()
        self.ser.reset_input_buffer()
        self.ser.write(KISS_AT32_UPDATE)
        self.ser.flush()
        # The app enters the updater from its host task and the updater waits 20 ms
        # before listening; INFO frames sent immediately are lost to the RX overrun.
        time.sleep(0.12)
        deadline = time.monotonic() + 4.0
        while time.monotonic() < deadline:
            try:
                rep = self.transact(T_INFO, b"", tries=1, timeout=0.25)
            except TimeoutError:
                rep = None
            if rep is not None and len(rep) == 24 and rep[:4] == b"RT4D":
                return decode_info(rep)
            time.sleep(0.05)
        raise RuntimeError("no RT4D updater response on K1 (diagnostic build flashed? radio on?)")

    def erase(self, length: int):
        rep = self.transact(T_ERASE, struct.pack("<I", length), tries=2, timeout=8.0, raw_len=1)
        if rep[0] != 0:
            raise RuntimeError(f"erase failed, status {rep[0]}")

    def write(self, addr: int, data: bytes):
        for attempt in range(1, 4):
            rep = self.transact(T_WRITE, struct.pack("<I", addr) + data, tries=1, timeout=2.0, raw_len=1)
            if rep[0] == 0:
                return
            if attempt == 3:
                raise RuntimeError(f"write {addr:#010x} failed, status {rep[0]}")

    def read(self, addr: int, length: int) -> bytes:
        if length <= 0 or length > CHUNK:
            raise ValueError("read length out of range")
        rep = self.transact(T_READ, struct.pack("<IH", addr, length), tries=3, timeout=2.0, raw_len=length)
        return rep

    def finish(self, addr: int, length: int, crc: int):
        rep = self.transact(T_FINISH, struct.pack("<III", addr, length, crc & 0xFFFFFFFF), tries=2,
                            timeout=5.0, raw_len=1)
        if rep[0] != 0:
            raise RuntimeError(f"verify failed, status {rep[0]}")

    def reboot(self):
        rep = self.transact(T_REBOOT, b"", tries=1, timeout=1.0, raw_len=1)
        if rep[0] != 0:
            raise RuntimeError(f"reboot refused, status {rep[0]}")


def decode_info(p: bytes) -> dict:
    magic = p[:4].decode("ascii", "replace")
    version = p[4]
    page = struct.unpack_from("<H", p, 6)[0]
    base, limit, ub, usz = struct.unpack_from("<IIII", p, 8)
    return {"magic": magic, "version": version, "page": page, "app_base": base,
            "app_limit": limit, "updater_base": ub, "updater_size": usz}


def read_flash(up: Updater, addr: int, length: int) -> bytes:
    out = bytearray()
    done = 0
    while done < length:
        n = min(CHUNK, length - done)
        out.extend(up.read(addr + done, n))
        done += n
        if done % (16 * 1024) == 0 or done == length:
            print(f"[k1] read {done}/{length}", flush=True)
    return bytes(out)


