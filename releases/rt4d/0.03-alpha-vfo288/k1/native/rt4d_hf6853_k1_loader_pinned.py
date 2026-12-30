#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Offline-only corrected RT-4D K1 HF6853 bootloader protocol and verification logic.

RX118 clean-room fix for the quarantined K1 HF6853 loader:
  * uses the exact OEM 43-entry erase table (15 x 4 KiB + 22 x 64 KiB + 6 x 4 KiB),
    whose sectors cover the complete app range 0x011000..0x185FFF (1,527,808 B);
  * builds all protocol frames (CONNECT, ERASE, 4 KiB WRITE, FINISH/VERIFY);
  * strictly parses the 11-byte verify reply and compares the little-endian chip
    JAMCRC with the host JAMCRC of the image, failing closed on mismatch, timeout,
    truncation, extra bytes, wrong frame prefix, or a wrong range.

DEVICE IO IS HARD-DISABLED IN THIS MODULE. There is no serial/pyserial import, no
port option, and no live transport implementation. Only an in-memory MockTransport
is accepted by OfflineLoader; the CLI supports --dry-run, --mock-session,
--check-reply and --self-test/--selftest. Nothing here can write a device or flash.

Physical verification/recovery remains deferred to a separately authorized
owner/bench procedure (bench is HELD after the RX109 CRC mismatch: observed
0x1130FB6A vs expected 0x411D0233 for 13f03fc1...).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
import zlib
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable, Optional, Sequence

# ── Protocol constants (functional protocol facts, clean-room implementation) ──
BLOCK = 4096
APP_BASE = 0x00011000
APP_END_EXCLUSIVE = 0x00186000
APP_END_INCLUSIVE = APP_END_EXCLUSIVE - 1
APP_SIZE = APP_END_EXCLUSIVE - APP_BASE
assert APP_SIZE == 0x175000 == 1_527_808
WRITE_BLOCKS = APP_SIZE // BLOCK
assert WRITE_BLOCKS == 373

CONNECT = bytes.fromhex("01e0fc0100")
CONNECT_ACK = bytes.fromhex("040e0501e0fc0100")
ERASE_ACK_PREFIX = bytes.fromhex("040eff01e0fcf407000f00")
WRITE_ACK_PREFIX = bytes.fromhex("040eff01e0fcf40600070000")
VERIFY_REPLY_PREFIX = bytes.fromhex("040e0801e0fc10")
VERIFY_REPLY_LEN = len(VERIFY_REPLY_PREFIX) + 4  # 11 bytes total
EXPECTED_CLEAN_13F_CRC = 0x411D0233
# The actual RX109 read-only reply bytes and their observed CRC (context/tests).
RX109_OBSERVED_REPLY = bytes.fromhex("040e0801e0fc106afb3011")
RX109_OBSERVED_CRC = 0x1130FB6A


class LoaderError(RuntimeError):
    """Base error for the offline loader."""


class DeviceIOHardDisabled(LoaderError):
    """Raised when anything tries to use a non-mock/live transport."""


class WrongRangeError(LoaderError):
    """Image or verify range is not the fixed HF6853 app range."""


class WrongEraseAddressError(LoaderError):
    """Erase address is not an OEM 43-entry erase address."""


class WrongWriteAddressError(LoaderError):
    """Write block address is not a 4 KiB-aligned address in the app range."""


class EraseTableError(LoaderError):
    """Erase table does not exactly match the OEM 43-entry coverage table."""


class AckTimeoutError(LoaderError):
    """Expected erase/write/connect ACK did not arrive in the mock transport."""


class AckMismatchError(LoaderError):
    """ACK bytes did not equal the expected address-bearing ACK."""


class VerifyTimeoutError(LoaderError):
    """No verify reply arrived before the timeout/mock boundary."""


class VerifyTruncatedError(LoaderError):
    """Verify reply was shorter than the required 11 bytes."""


class VerifyExtraBytesError(LoaderError):
    """Unexpected trailing bytes followed the verify reply."""


class VerifyFrameError(LoaderError):
    """Verify reply did not start with the exact 11-byte frame prefix."""


class VerifyCrcMismatchError(LoaderError):
    """Chip verify CRC did not match the host JAMCRC (fail closed)."""

    def __init__(self, observed: int, expected: int, reply: bytes):
        self.observed_crc = observed
        self.expected_crc = expected
        self.reply_hex = reply.hex()
        super().__init__(
            f"verify CRC mismatch: observed=0x{observed:08X} expected=0x{expected:08X} "
            f"reply={self.reply_hex}"
        )


class MockProtocolError(LoaderError):
    """The mock transport received a malformed or unexpected frame."""


@dataclass(frozen=True)
class EraseEntry:
    index: int
    group: int
    encoded: int
    sector_start: int
    size: int
    sector_end_exclusive: int


# Explicit OEM 43-entry table (functional protocol facts from the documented
# OEM erase sequence; the formula below is cross-checked against this table).
_OEM_ENCODED_EXPLICIT = (
    0x01100020, 0x01200020, 0x01300020, 0x01400020, 0x01500020,
    0x01600020, 0x01700020, 0x01800020, 0x01900020, 0x01A00020,
    0x01B00020, 0x01C00020, 0x01D00020, 0x01E00020, 0x01F00020,
    0x020000D8, 0x030000D8, 0x040000D8, 0x050000D8, 0x060000D8,
    0x070000D8, 0x080000D8, 0x090000D8, 0x0A0000D8, 0x0B0000D8,
    0x0C0000D8, 0x0D0000D8, 0x0E0000D8, 0x0F0000D8, 0x100000D8,
    0x110000D8, 0x120000D8, 0x130000D8, 0x140000D8, 0x150000D8,
    0x160000D8, 0x170000D8, 0x18000020, 0x18100020, 0x18200020,
    0x18300020, 0x18400020, 0x18500020,
)
# (group, encoded base, encoded stride, count, physical sector size)
_GROUPS = (
    (1, 0x01100020, 0x100000, 15, 0x1000),
    (2, 0x020000D8, 0x1000000, 22, 0x10000),
    (3, 0x18000020, 0x100000,  6, 0x1000),
)
assert tuple(base + n * stride for _g, base, stride, count, _sz in _GROUPS for n in range(count)) == _OEM_ENCODED_EXPLICIT


def _make_entries() -> tuple[EraseEntry, ...]:
    out: list[EraseEntry] = []
    for group, base, stride, count, size in _GROUPS:
        for n in range(count):
            encoded = base + n * stride
            start = encoded >> 8
            out.append(EraseEntry(len(out), group, encoded, start, size, start + size))
    return tuple(out)


OEM_ERASE_ENTRIES: tuple[EraseEntry, ...] = _make_entries()
OEM_ERASE_TABLE: tuple[int, ...] = tuple(e.encoded for e in OEM_ERASE_ENTRIES)
_OEM_BY_ENCODED = {e.encoded: e for e in OEM_ERASE_ENTRIES}
assert len(OEM_ERASE_TABLE) == 43 == len(_OEM_BY_ENCODED)


def _check_coverage(entries: Sequence[EraseEntry]) -> tuple[int, int, int]:
    ordered = sorted(entries, key=lambda e: e.sector_start)
    if not ordered:
        raise EraseTableError("erase table is empty")
    pos = APP_BASE
    total = 0
    for e in ordered:
        if e.sector_start != pos:
            raise EraseTableError(
                f"erase coverage gap/overlap at 0x{e.sector_start:06x}, expected 0x{pos:06x}"
            )
        if e.size <= 0 or (e.sector_start & (e.size - 1)) != 0:
            raise EraseTableError(f"unexpected sector geometry at 0x{e.sector_start:06x} size {e.size}")
        pos = e.sector_end_exclusive
        total += e.size
    if pos != APP_END_EXCLUSIVE or total != APP_SIZE:
        raise EraseTableError(
            f"erase coverage ends at 0x{pos:06x} total {total}, expected 0x{APP_END_EXCLUSIVE:06x} / {APP_SIZE}"
        )
    return ordered[0].sector_start, pos, total


_check_coverage(OEM_ERASE_ENTRIES)


def erase_table() -> list[int]:
    """Return the corrected OEM 43-entry encoded erase table."""
    return list(OEM_ERASE_TABLE)


def erase_entries() -> list[EraseEntry]:
    """Return the corrected 43 OEM erase entries with physical ranges and sizes."""
    return list(OEM_ERASE_ENTRIES)


def compare_erase_table(encoded_entries: Iterable[int]) -> dict:
    """Compare a candidate erase table with the OEM table; never mutates input."""
    values = list(encoded_entries)
    value_set = set(values)
    oem_set = set(OEM_ERASE_TABLE)
    matching = [x for x in values if x in oem_set]
    wrong = [x for x in values if x not in oem_set]
    missing = [x for x in OEM_ERASE_TABLE if x not in value_set]
    missing_bytes = sum(_OEM_BY_ENCODED[x].size for x in missing)
    result = {
        "candidate_count": len(values),
        "unique_candidate_count": len(value_set),
        "oem_count": len(OEM_ERASE_TABLE),
        "matching_count": len(matching),
        "wrong_count": len(wrong),
        "wrong_values": wrong,
        "missing_count": len(missing),
        "missing_values": missing,
        "missing_bytes": missing_bytes,
        "exact": len(values) == len(OEM_ERASE_TABLE) and len(value_set) == len(OEM_ERASE_TABLE)
                 and not wrong and not missing,
    }
    return result


def validate_erase_table(encoded_entries: Iterable[int]) -> list[EraseEntry]:
    """Return the entries if the table is exactly the corrected OEM table; else raise."""
    values = list(encoded_entries)
    stats = compare_erase_table(values)
    if not stats["exact"]:
        raise EraseTableError(
            "erase table does not match OEM 43-entry coverage: "
            f"matches={stats['matching_count']}/43 wrong={stats['wrong_count']} "
            f"missing={stats['missing_count']} missing_bytes={stats['missing_bytes']} "
            f"(0x{stats['missing_bytes']:x})"
        )
    entries = [_OEM_BY_ENCODED[v] for v in values]
    _check_coverage(entries)
    return entries


def jamcrc(data: bytes) -> int:
    """JAMCRC used by the HF6853 verify reply: reflected CRC-32 init/xorout 0xFFFFFFFF, final invert."""
    return (~zlib.crc32(data)) & 0xFFFFFFFF


def build_connect_frame() -> bytes:
    return CONNECT


def build_erase_frame(encoded_address: int) -> bytes:
    if encoded_address not in _OEM_BY_ENCODED:
        raise WrongEraseAddressError(f"erase address 0x{encoded_address:08X} is not an OEM erase entry")
    return b"\x01\xE0\xFC\xFF\xF4\x06\x00\x0F" + struct.pack("<I", encoded_address) + b"\x00"


def expected_erase_ack(encoded_address: int) -> bytes:
    if encoded_address not in _OEM_BY_ENCODED:
        raise WrongEraseAddressError(f"erase address 0x{encoded_address:08X} is not an OEM erase entry")
    return ERASE_ACK_PREFIX + struct.pack("<I", encoded_address) + b"\x00"


def write_addresses() -> list[int]:
    return [APP_BASE + i * BLOCK for i in range(WRITE_BLOCKS)]


def build_write_frame(address: int, data: bytes) -> bytes:
    if len(data) != BLOCK:
        raise WrongWriteAddressError(f"write block must be {BLOCK} bytes, got {len(data)}")
    if address < APP_BASE or address >= APP_END_EXCLUSIVE or (address - APP_BASE) % BLOCK != 0:
        raise WrongWriteAddressError(f"write address 0x{address:08X} is outside aligned app range")
    a16 = (address >> 8) & 0xFFFF
    return (b"\x01\xE0\xFC\xFF\xF4\x05\x10\x07\x00" + struct.pack("<H", a16) + b"\x00" + bytes(data))


def expected_write_ack(address: int) -> bytes:
    if address < APP_BASE or address >= APP_END_EXCLUSIVE or (address - APP_BASE) % BLOCK != 0:
        raise WrongWriteAddressError(f"write address 0x{address:08X} is outside aligned app range")
    a16 = (address >> 8) & 0xFFFF
    return WRITE_ACK_PREFIX + struct.pack("<H", a16) + b"\x00"


def build_verify_frame(start: int = APP_BASE, end_inclusive: int = APP_END_INCLUSIVE) -> bytes:
    """Build the fixed-range FINISH/VERIFY request; any other range is rejected."""
    if start != APP_BASE or end_inclusive != APP_END_INCLUSIVE:
        raise WrongRangeError(
            f"verify range not allowed: start=0x{start:08X} end=0x{end_inclusive:08X}; "
            f"only 0x{APP_BASE:08X}..0x{APP_END_INCLUSIVE:08X}"
        )
    frame = bytes.fromhex("01e0fc09") + b"\x10" + struct.pack("<II", start, end_inclusive)
    assert len(frame) == 13
    return frame


VERIFY_REQUEST = build_verify_frame()
assert VERIFY_REQUEST == bytes.fromhex("01e0fc091000100100ff5f1800")


def expected_verify_reply(expected_crc: int) -> bytes:
    if not isinstance(expected_crc, int) or not 0 <= expected_crc <= 0xFFFFFFFF:
        raise ValueError(f"invalid CRC32 value: {expected_crc!r}")
    return VERIFY_REPLY_PREFIX + struct.pack("<I", expected_crc)


def parse_verify_reply(reply: Optional[bytes], expected_crc: int) -> int:
    """Strictly parse an 11-byte verify reply and compare its CRC with expected_crc.

    Fail-closed rules: no/empty reply -> VerifyTimeoutError; short or partial
    reply -> VerifyTruncatedError; wrong prefix -> VerifyFrameError; any trailing
    byte after 11 bytes -> VerifyExtraBytesError (never silently discarded);
    CRC mismatch -> VerifyCrcMismatchError carrying observed/expected/reply.
    """
    if reply is None or len(reply) == 0:
        raise VerifyTimeoutError("no verify reply (timeout/empty)")
    b = bytes(reply)
    prefix_len = len(VERIFY_REPLY_PREFIX)
    n = min(len(b), prefix_len)
    if b[:n] != VERIFY_REPLY_PREFIX[:n]:
        raise VerifyFrameError(f"verify reply prefix mismatch: {b.hex()}")
    if len(b) < VERIFY_REPLY_LEN:
        raise VerifyTruncatedError(f"verify reply truncated: {len(b)} of {VERIFY_REPLY_LEN} bytes ({b.hex()})")
    if len(b) > VERIFY_REPLY_LEN:
        raise VerifyExtraBytesError(
            f"unexpected trailing bytes after verify reply: {b[VERIFY_REPLY_LEN:].hex()}"
        )
    observed = int.from_bytes(b[prefix_len:prefix_len + 4], "little")
    if observed != expected_crc:
        raise VerifyCrcMismatchError(observed, expected_crc, b)
    return observed


def verify_compact_image_reply(image: bytes, reply: Optional[bytes],
                               start: int = APP_BASE,
                               end_inclusive: int = APP_END_INCLUSIVE) -> int:
    """Compute host JAMCRC and strictly verify a chip reply for the fixed app range."""
    if start != APP_BASE or end_inclusive != APP_END_INCLUSIVE:
        raise WrongRangeError("verify range is not the fixed HF6853 app range")
    if len(image) != APP_SIZE:
        raise WrongRangeError(f"image length {len(image)} != required 0x{APP_SIZE:X} ({APP_SIZE})")
    return parse_verify_reply(reply, jamcrc(image))


@dataclass(frozen=True)
class ImagePlan:
    size: int
    blocks: int
    sha256: str
    jamcrc: int
    verify_request: bytes
    expected_reply: bytes
    erase_entries: tuple[EraseEntry, ...]

    def as_dict(self) -> dict:
        return {
            "device_io": "hard-disabled (no serial/port path exists)",
            "size": self.size,
            "blocks": self.blocks,
            "sha256": self.sha256,
            "jamcrc": f"0x{self.jamcrc:08X}",
            "verify_request": self.verify_request.hex(),
            "expected_reply": self.expected_reply.hex(),
            "erase_count": len(self.erase_entries),
            "erase_groups": {
                str(g): [e.encoded for e in self.erase_entries if e.group == g] for g in (1, 2, 3)
            },
            "erase_ranges": [
                [f"0x{e.sector_start:06X}", f"0x{e.sector_end_exclusive - 1:06X}", e.size]
                for e in self.erase_entries
            ],
            "erase_coverage_bytes": sum(e.size for e in self.erase_entries),
            "write_range": [f"0x{APP_BASE:06X}", f"0x{APP_END_EXCLUSIVE - 1:06X}"],
        }


def plan_image(image: bytes) -> ImagePlan:
    """Validate a compact 0x175000 update image and produce the offline plan."""
    if len(image) != APP_SIZE:
        raise WrongRangeError(f"image length {len(image)} != required 0x{APP_SIZE:X} ({APP_SIZE})")
    crc = jamcrc(image)
    validate_erase_table(OEM_ERASE_TABLE)
    return ImagePlan(
        size=len(image),
        blocks=len(image) // BLOCK,
        sha256=hashlib.sha256(image).hexdigest(),
        jamcrc=crc,
        verify_request=VERIFY_REQUEST,
        expected_reply=expected_verify_reply(crc),
        erase_entries=OEM_ERASE_ENTRIES,
    )


# ── Device IO hard-disabled, in-memory mock transport only ───────────────────
def open_live_transport(*_args, **_kwargs):
    """Always refuse: this offline fix deliberately has no live/serial transport."""
    raise DeviceIOHardDisabled(
        "device IO is hard-disabled in RX118 offline K1 loader; use MockTransport/--dry-run only"
    )


class MockTransport:
    """In-memory simulated HF6853 bootloader; the ONLY transport accepted by OfflineLoader.

    It models NOR flash as initial 0x00 bytes: ERASE sets the requested sector to
    0xFF and WRITE only clears bits (AND). Thus a wrong erase table leaves the
    unerased range corrupted and the simulated verify CRC mismatches, just as the
    RX112 faulty-K1 model describes. No file, serial, port or hardware access.
    """

    def __init__(self, *, erase_table: Optional[Sequence[int]] = None,
                 reply_mode: str = "match", reply_crc_override: Optional[int] = None,
                 reply_override: Optional[bytes] = None, truncate_to: int = 7,
                 extra_bytes: bytes = b"\x00", initial_flash: Optional[bytes] = None):
        self.accepted_erase_table = tuple(OEM_ERASE_TABLE if erase_table is None else erase_table)
        self.reply_mode = reply_mode
        self.reply_crc_override = reply_crc_override
        self.reply_override = reply_override
        self.truncate_to = truncate_to
        self.extra_bytes = bytes(extra_bytes)
        self.flash = bytearray(initial_flash if initial_flash is not None else bytes(APP_SIZE))
        if len(self.flash) != APP_SIZE:
            raise ValueError("initial_flash must be APP_SIZE bytes")
        self._rx = bytearray()
        self.frames: list[bytes] = []
        self.unexpected_frames: list[bytes] = []
        self.erase_requests: list[int] = []
        self.write_requests: list[tuple[int, int]] = []
        self.verify_requests: list[bytes] = []

    def read(self, n: int) -> bytes:
        if n <= 0:
            return b""
        out = bytes(self._rx[:n])
        del self._rx[:len(out)]
        return out

    def read_all(self) -> bytes:
        out = bytes(self._rx)
        self._rx.clear()
        return out

    def _erase(self, entry: EraseEntry) -> None:
        off = entry.sector_start - APP_BASE
        self.flash[off:off + entry.size] = b"\xFF" * entry.size

    def write(self, frame: bytes) -> None:
        frame = bytes(frame)
        self.frames.append(frame)
        if frame == CONNECT:
            self._rx.extend(CONNECT_ACK)
            return
        if len(frame) == 13 and frame[:8] == b"\x01\xE0\xFC\xFF\xF4\x06\x00\x0F" and frame[12:] == b"\x00":
            addr = int.from_bytes(frame[8:12], "little")
            self.erase_requests.append(addr)
            if addr in self.accepted_erase_table:
                entry = _OEM_BY_ENCODED.get(addr)
                if entry is not None:
                    self._erase(entry)
                self._rx.extend(ERASE_ACK_PREFIX + frame[8:12] + b"\x00")
            return
        if len(frame) == 12 + BLOCK and frame[:9] == b"\x01\xE0\xFC\xFF\xF4\x05\x10\x07\x00" and frame[11:12] == b"\x00":
            a16 = int.from_bytes(frame[9:11], "little")
            addr = a16 << 8
            self.write_requests.append((addr, len(frame) - 12))
            if APP_BASE <= addr < APP_END_EXCLUSIVE and (addr - APP_BASE) % BLOCK == 0:
                off = addr - APP_BASE
                payload = frame[12:]
                for i, b in enumerate(payload):
                    self.flash[off + i] &= b
                self._rx.extend(WRITE_ACK_PREFIX + frame[9:11] + b"\x00")
            return
        if frame == VERIFY_REQUEST:
            self.verify_requests.append(frame)
            self._queue_verify_reply()
            return
        self.unexpected_frames.append(frame)

    def _queue_verify_reply(self) -> None:
        if self.reply_override is not None:
            self._rx.extend(self.reply_override)
            return
        if self.reply_mode == "timeout":
            return
        crc = self.reply_crc_override
        if crc is None:
            crc = jamcrc(bytes(self.flash))
            if self.reply_mode == "mismatch":
                crc = RX109_OBSERVED_CRC
        reply = expected_verify_reply(crc)
        if self.reply_mode == "truncated":
            reply = reply[:self.truncate_to]
        elif self.reply_mode == "extra":
            reply = reply + self.extra_bytes
        elif self.reply_mode == "wrong_prefix":
            reply = bytes([reply[0] ^ 0xFF]) + reply[1:]
        self._rx.extend(reply)


@dataclass(frozen=True)
class OfflineRunResult:
    sha256: str
    jamcrc: int
    verify_crc: int
    erase_count: int
    write_count: int
    verify_reply_hex: str
    total_frames: int


class OfflineLoader:
    """Corrected loader logic restricted to the in-memory MockTransport only."""

    def __init__(self, transport: Optional[MockTransport] = None):
        if transport is None:
            transport = MockTransport()
        if not isinstance(transport, MockTransport):
            raise DeviceIOHardDisabled(
                "only MockTransport is accepted; live/serial transport is hard-disabled in RX118"
            )
        self.transport = transport

    def _expect_ack(self, expected: bytes, what: str) -> None:
        got = self.transport.read(len(expected))
        if not got:
            raise AckTimeoutError(f"{what}: no ACK")
        if got != expected:
            raise AckMismatchError(f"{what}: ACK {got.hex()} != {expected.hex()}")

    def run(self, image: bytes) -> OfflineRunResult:
        plan = plan_image(image)
        t = self.transport
        if not isinstance(t, MockTransport):
            raise DeviceIOHardDisabled("only MockTransport is accepted")
        t.write(CONNECT)
        self._expect_ack(CONNECT_ACK, "connect")
        validate_erase_table(OEM_ERASE_TABLE)
        for entry in OEM_ERASE_ENTRIES:
            frame = build_erase_frame(entry.encoded)
            t.write(frame)
            self._expect_ack(expected_erase_ack(entry.encoded), f"erase[{entry.index}] 0x{entry.encoded:08X}")
        for idx, addr in enumerate(write_addresses()):
            block = image[idx * BLOCK:(idx + 1) * BLOCK]
            frame = build_write_frame(addr, block)
            t.write(frame)
            self._expect_ack(expected_write_ack(addr), f"write[{idx}] 0x{addr:08X}")
        t.write(VERIFY_REQUEST)
        got = bytearray()
        while len(got) < VERIFY_REPLY_LEN:
            chunk = t.read(VERIFY_REPLY_LEN - len(got))
            if not chunk:
                break
            got.extend(chunk)
        # Never discard bytes following the expected reply: strict fail-closed check.
        got.extend(t.read_all())
        verify_crc = parse_verify_reply(bytes(got), plan.jamcrc)
        return OfflineRunResult(
            sha256=plan.sha256,
            jamcrc=plan.jamcrc,
            verify_crc=verify_crc,
            erase_count=len(t.erase_requests),
            write_count=len(t.write_requests),
            verify_reply_hex=bytes(got).hex(),
            total_frames=len(t.frames),
        )


# ── Offline CLI / selftest ────────────────────────────────────────────────────
def _selftest() -> int:
    checks = 0

    def check(cond: bool, msg: str) -> None:
        nonlocal checks
        checks += 1
        if not cond:
            raise AssertionError(msg)

    # Erase table: all 43 entries, exact OEM list + coverage.
    check(erase_table() == list(_OEM_ENCODED_EXPLICIT), "OEM 43-entry table mismatch")
    check(len(erase_entries()) == 43, "OEM erase entry count")
    for e in erase_entries():
        check(e.encoded in _OEM_BY_ENCODED, f"entry {e.index} not indexed")
        check(e.sector_start == (e.encoded >> 8), f"entry {e.index} physical decode")
        check(e.size in (0x1000, 0x10000), f"entry {e.index} size")
        check(e.sector_end_exclusive == e.sector_start + e.size, f"entry {e.index} end")
    check(sum(e.size for e in erase_entries()) == APP_SIZE, "erase coverage total")
    check(min(e.sector_start for e in erase_entries()) == APP_BASE, "erase start")
    check(max(e.sector_end_exclusive for e in erase_entries()) == APP_END_EXCLUSIVE, "erase end")
    legacy = ([0x01100020 + n * 0x100000 for n in range(15)]
              + [0x020000D8 + n * 0x100000 for n in range(22)]
              + [0x18000020 + n * 0x1000 for n in range(6)])
    stats = compare_erase_table(legacy)
    check(stats["matching_count"] == 18 and stats["wrong_count"] == 25
          and stats["missing_count"] == 25 and stats["missing_bytes"] == 0x145000,
          f"legacy table stats unexpected: {stats}")
    try:
        validate_erase_table(legacy)
    except EraseTableError:
        pass
    else:
        raise AssertionError("legacy erase table unexpectedly accepted")
    check(validate_erase_table(OEM_ERASE_TABLE) == list(OEM_ERASE_ENTRIES), "OEM table validation")

    # Protocol frame exact bytes and strict reply parsing.
    check(build_verify_frame() == bytes.fromhex("01e0fc091000100100ff5f1800"), "VERIFY frame bytes")
    for bad_start, bad_end in ((0, APP_END_INCLUSIVE), (APP_BASE, APP_END_INCLUSIVE - 1),
                               (APP_BASE + BLOCK, APP_END_INCLUSIVE), (APP_BASE, APP_END_EXCLUSIVE)):
        try:
            build_verify_frame(bad_start, bad_end)
        except WrongRangeError:
            pass
        else:
            raise AssertionError(f"wrong verify range accepted: {bad_start:#x}..{bad_end:#x}")
    check(jamcrc(b"123456789") == 0x340BC6D9, "JAMCRC check vector")
    clean_reply = bytes.fromhex("040e0801e0fc1033021d41")
    check(parse_verify_reply(clean_reply, EXPECTED_CLEAN_13F_CRC) == EXPECTED_CLEAN_13F_CRC, "clean 13f reply")
    check(parse_verify_reply(RX109_OBSERVED_REPLY, RX109_OBSERVED_CRC) == RX109_OBSERVED_CRC, "RX109 reply parse")
    try:
        parse_verify_reply(RX109_OBSERVED_REPLY, EXPECTED_CLEAN_13F_CRC)
    except VerifyCrcMismatchError as exc:
        check(exc.observed_crc == RX109_OBSERVED_CRC and exc.expected_crc == EXPECTED_CLEAN_13F_CRC, "mismatch fields")
    else:
        raise AssertionError("RX109 mismatch reply accepted")
    for bad_reply, exc_type in (
        (None, VerifyTimeoutError), (b"", VerifyTimeoutError),
        (clean_reply[:7], VerifyTruncatedError), (clean_reply[:10], VerifyTruncatedError),
        (clean_reply + b"\x00", VerifyExtraBytesError),
        (b"\xff" + clean_reply[1:], VerifyFrameError),
    ):
        try:
            parse_verify_reply(bad_reply, EXPECTED_CLEAN_13F_CRC)
        except exc_type:
            pass
        else:
            raise AssertionError(f"bad reply not rejected as {exc_type.__name__}: {bad_reply!r}")

    # Live transport is hard-disabled.
    try:
        open_live_transport("/dev/cu.fake")
    except DeviceIOHardDisabled:
        pass
    else:
        raise AssertionError("live transport was not disabled")
    try:
        OfflineLoader(transport=object())  # type: ignore[arg-type]
    except DeviceIOHardDisabled:
        pass
    else:
        raise AssertionError("non-mock transport accepted")

    # Full mock session on a synthetic valid-size image; no device/file writes.
    image = bytes(((i * 37 + 11) & 0xFF) for i in range(APP_SIZE))
    check(len(image) == APP_SIZE and len(image) % BLOCK == 0, "synthetic image size")
    mock = MockTransport()
    result = OfflineLoader(mock).run(image)
    check(result.erase_count == 43 and result.write_count == 373 and result.total_frames == 418,
          f"mock session counts unexpected: {result}")
    check(result.verify_crc == jamcrc(image) and bytes(mock.flash) == image, "mock session flash/verify")
    check(mock.verify_requests == [VERIFY_REQUEST], "one verify request")
    # Faulty legacy table on the mock leaves un-erased flash corrupted -> fail closed.
    legacy_mock = MockTransport(erase_table=legacy)
    try:
        OfflineLoader(legacy_mock).run(image)
    except (AckTimeoutError, VerifyCrcMismatchError):
        pass
    else:
        raise AssertionError("legacy erase table session unexpectedly passed")
    # Verify negative controls through the mock session.
    for kwargs, exc_type in (
        ({"reply_mode": "mismatch"}, VerifyCrcMismatchError),
        ({"reply_override": RX109_OBSERVED_REPLY}, VerifyCrcMismatchError),
        ({"reply_mode": "timeout"}, VerifyTimeoutError),
        ({"reply_mode": "truncated", "truncate_to": 7}, VerifyTruncatedError),
        ({"reply_mode": "extra"}, VerifyExtraBytesError),
        ({"reply_mode": "wrong_prefix"}, VerifyFrameError),
    ):
        try:
            OfflineLoader(MockTransport(**kwargs)).run(image)
        except exc_type:
            pass
        else:
            raise AssertionError(f"mock fault {kwargs} not rejected as {exc_type.__name__}")

    print(f"rt4dK1Hf6853LoaderSelfTest: ok (checks={checks}; device IO hard-disabled; mock only)")
    return 0


def main(argv: Optional[Sequence[str]] = None) -> int:
    ap = argparse.ArgumentParser(
        description="Offline-only corrected RT-4D K1 HF6853 loader logic (device IO hard-disabled; mock/dry-run only).",
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    ap.add_argument("--image", help="compact 0x175000 HF6853 update image for offline plan/reply check")
    ap.add_argument("--dry-run", action="store_true", help="print read-only plan (no device IO; default offline mode)")
    ap.add_argument("--check-reply", metavar="HEX", help="strictly verify an 11-byte verify reply hex against --image JAMCRC")
    ap.add_argument("--mock-session", action="store_true", help="run full corrected sequence in the in-memory mock transport")
    ap.add_argument("--mock-fault", choices=("match", "mismatch", "rx109-reply", "timeout", "truncated", "extra", "wrong-prefix"),
                    default="match", help="with --mock-session: inject a known fault for negative-control proof")
    ap.add_argument("--self-test", "--selftest", dest="selftest", action="store_true", help="run offline self-test (no device/file writes)")
    args = ap.parse_args(argv)

    if args.selftest:
        try:
            return _selftest()
        except Exception as exc:
            print(f"rt4dK1Hf6853LoaderSelfTest: FAILED: {exc}", file=sys.stderr)
            return 1
    if not args.image:
        ap.error("--image is required (offline plan/reply/mock modes only; no device IO exists)")
    try:
        image = Path(args.image).read_bytes()
        plan = plan_image(image)
    except (OSError, LoaderError) as exc:
        print(f"rt4dK1Hf6853Loader: FAILED: {exc}", file=sys.stderr)
        return 2
    if args.check_reply is not None:
        try:
            reply = bytes.fromhex(args.check_reply)
        except ValueError as exc:
            print(f"rt4dK1Hf6853Loader: bad hex reply: {exc}", file=sys.stderr)
            return 2
        try:
            crc = verify_compact_image_reply(image, reply)
        except VerifyCrcMismatchError as exc:
            print(f"rt4dK1Hf6853Loader: VERIFY CRC MISMATCH: observed=0x{exc.observed_crc:08X} "
                  f"expected=0x{exc.expected_crc:08X} reply={exc.reply_hex} (fail-closed; no retry/repair)")
            return 3
        except LoaderError as exc:
            print(f"rt4dK1Hf6853Loader: VERIFY REJECTED: {type(exc).__name__}: {exc}", file=sys.stderr)
            return 3
        print(f"rt4dK1Hf6853Loader: VERIFY CRC MATCH: observed=0x{crc:08X} reply={reply.hex()}")
        return 0
    if args.mock_session:
        if args.mock_fault == "match":
            mock = MockTransport()
        elif args.mock_fault == "mismatch":
            mock = MockTransport(reply_mode="mismatch")
        elif args.mock_fault == "rx109-reply":
            mock = MockTransport(reply_override=RX109_OBSERVED_REPLY)
        elif args.mock_fault == "timeout":
            mock = MockTransport(reply_mode="timeout")
        elif args.mock_fault == "truncated":
            mock = MockTransport(reply_mode="truncated", truncate_to=7)
        elif args.mock_fault == "extra":
            mock = MockTransport(reply_mode="extra")
        else:
            mock = MockTransport(reply_mode="wrong_prefix")
        try:
            result = OfflineLoader(mock).run(image)
        except VerifyCrcMismatchError as exc:
            print(f"rt4dK1Hf6853Loader: MOCK SESSION FAIL-CLOSED: {type(exc).__name__}: {exc}")
            return 3
        except LoaderError as exc:
            print(f"rt4dK1Hf6853Loader: MOCK SESSION FAIL-CLOSED: {type(exc).__name__}: {exc}")
            return 3
        print(f"rt4dK1Hf6853Loader: MOCK SESSION PASS: sha256={result.sha256} jamcrc=0x{result.jamcrc:08X} "
              f"verify_crc=0x{result.verify_crc:08X} erase={result.erase_count} writes={result.write_count} "
              f"frames={result.total_frames} (device IO hard-disabled; in-memory mock only)")
        return 0
    # Default offline plan/dry-run.
    print(json.dumps(plan.as_dict(), indent=2, sort_keys=True))
    print("DRY RUN: no serial/port opened, no device IO performed, nothing flashed (device IO hard-disabled)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
