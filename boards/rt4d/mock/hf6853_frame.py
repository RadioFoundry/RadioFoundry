#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""HF6853 (BK7252) baseband frame codec.

Clean-room implementation written from the disassembly of the stock AT32 image
(`docs/external/rt4d/stock-at32-v3_22.bin`), not from any vendor SDK and not from
the source of any emulator. See `docs/reverse-engineering/hf6853-protocol.md`.

Wire format
-----------
    off  0      1      2   3    4   5     6   7     8 .. n-2   n-1
        0x68   cmd    a1  a2   ck_hi ck_lo arg4_lo arg4_hi tail   0x10

* `ck` is the internet checksum of the frame, and it reads **big-endian** on the
  wire. The AT32 builder produces that by computing the checksum, byte-swapping
  it, and storing the result as a little-endian halfword; the two swaps cancel.
* `arg4` is little-endian. The short builder hardcodes it to 1, so short frames
  carry `00 01` at offsets 6-7.
* `tail` depends on which builder produced the frame:
    - short builder: exactly one byte (`a3`), terminator at offset 9, 10 total;
    - long builder:  `len` payload bytes, terminator at `8+len`, `9+len` total.
  A long frame with an empty payload is therefore 9 bytes, with the terminator at
  offset 8 and no `a3` byte at all. The two forms are indistinguishable by length
  alone when `len == 1`; `arg4` is the practical discriminator.

Provenance: the layout is **image** (static disassembly). The boot frame used as a
test vector is **emulator**-observed. Neither is silicon-confirmed.
"""

from __future__ import annotations

import sys
from dataclasses import dataclass

MAGIC = 0x68
TERMINATOR = 0x10
SHORT_ARG4 = 0x0001


def checksum(frame: bytes) -> int:
    """Internet checksum: 16-bit big-endian words, fold carries, one's complement.

    Bytes 4-5 may hold the 0xFFFF placeholder while checksumming. That is
    equivalent to zeroing them, because 0xFFFF is negative zero in
    one's-complement arithmetic, so either convention gives the same answer.
    """
    total = 0
    n = len(frame) & ~1
    for i in range(0, n, 2):
        total += (frame[i] << 8) | frame[i + 1]
    if len(frame) & 1:
        total += frame[-1] << 8  # odd trailing byte occupies the high half
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    return (~total) & 0xFFFF


def _assemble(cmd: int, a1: int, a2: int, arg4: int, tail: bytes) -> bytes:
    frame = bytearray([
        MAGIC, cmd & 0xFF, a1 & 0xFF, a2 & 0xFF,
        0xFF, 0xFF,                        # checksum placeholder
        (arg4 >> 8) & 0xFF, arg4 & 0xFF,   # big-endian on the wire too
    ] + list(tail) + [TERMINATOR])

    ck = checksum(bytes(frame))
    # Big-endian on the wire, which is what swap-then-little-endian-store yields.
    frame[4] = ck >> 8
    frame[5] = ck & 0xFF
    return bytes(frame)


def build_short(cmd: int, a1: int = 0, a2: int = 0, a3: int = 0) -> bytes:
    """Frame from the 10-byte control builder at 0x08018568."""
    return _assemble(cmd, a1, a2, SHORT_ARG4, bytes([a3 & 0xFF]))


def build_long(cmd: int, a1: int = 0, a2: int = 0, arg4: int = 0,
               payload: bytes = b"") -> bytes:
    """Frame from the payload builder at 0x080185E8."""
    return _assemble(cmd, a1, a2, arg4, bytes(payload))


@dataclass
class Frame:
    cmd: int
    a1: int
    a2: int
    arg4: int
    tail: bytes

    def __str__(self) -> str:
        body = self.tail.hex(" ") if self.tail else ""
        return (f"cmd=0x{self.cmd:02x} a1=0x{self.a1:02x} a2=0x{self.a2:02x} "
                f"arg4=0x{self.arg4:04x} tail=[{body}]")


def parse(frame: bytes) -> Frame:
    """Parse and verify any frame, short or long."""
    if len(frame) < 8:
        raise ValueError(f"frame too short: {len(frame)} bytes")
    if frame[0] != MAGIC:
        raise ValueError(f"bad magic 0x{frame[0]:02x}, expected 0x68")
    if frame[-1] != TERMINATOR:
        raise ValueError(
            f"bad terminator 0x{frame[-1]:02x}, expected 0x10 "
            "(a payload frame terminates after the payload, not at offset 9)")
    if checksum(frame) != 0:
        stored = (frame[4] << 8) | frame[5]
        raise ValueError(
            f"checksum mismatch: stored 0x{stored:04x}, "
            f"frame sums to 0x{checksum(frame) ^ 0xFFFF:04x}")
    return Frame(
        cmd=frame[1], a1=frame[2], a2=frame[3],
        arg4=(frame[6] << 8) | frame[7],
        tail=bytes(frame[8:-1]),
    )


# Boot frame emitted unprompted by the HF6853 firmware on 1.2.0.32.
# Provenance: emulator-observed (BekenEmulator, black box), not silicon.
BOOT_FRAME = bytes.fromhex("681a000087e5000010")

# Short control frame for command 0x25 with all arguments zero.
CONTROL_FRAME_25 = bytes.fromhex("6825000097c900010010")


def selftest() -> int:
    failures = 0

    def check(name: str, got, want) -> None:
        nonlocal failures
        if got != want:
            failures += 1
            print(f"FAIL {name}: got {got!r}, want {want!r}")
        else:
            print(f"ok   {name}")

    # --- vector 1: the chip's own boot frame (9 bytes, empty payload) ---
    check("boot -> verifies", checksum(BOOT_FRAME), 0)
    f = parse(BOOT_FRAME)
    check("boot cmd", f.cmd, 0x1A)
    check("boot arg4", f.arg4, 0)
    check("boot tail", f.tail, b"")
    check("boot length", len(BOOT_FRAME), 9)
    check("boot rebuild", build_long(0x1A, 0, 0, 0, b""), BOOT_FRAME)

    # --- vector 2: AT32 short builder, a3 = 0 (10 bytes) ---
    check("ctrl25 -> verifies", checksum(CONTROL_FRAME_25), 0)
    c = parse(CONTROL_FRAME_25)
    check("ctrl25 cmd", c.cmd, 0x25)
    check("ctrl25 arg4", c.arg4, 1)
    check("ctrl25 tail", c.tail, b"\x00")
    check("ctrl25 length", len(CONTROL_FRAME_25), 10)
    check("ctrl25 rebuild", build_short(0x25), CONTROL_FRAME_25)

    # --- long frame with a payload: terminator follows the payload ---
    payload = bytes(range(13))
    lf = build_long(0x07, 1, 1, 0x0100, payload)
    check("long length", len(lf), 9 + len(payload))
    check("long terminator", lf[-1], 0x10)
    check("long verifies", checksum(lf), 0)
    check("long payload", parse(lf).tail, payload)

    # --- corrupted frame must be rejected ---
    bad = bytearray(CONTROL_FRAME_25)
    bad[1] ^= 0x01
    try:
        parse(bytes(bad))
        check("corruption rejected", "accepted", "rejected")
    except ValueError:
        check("corruption rejected", "rejected", "rejected")

    print("PASS" if failures == 0 else f"{failures} FAILED")
    return 1 if failures else 0


def main(argv: list[str]) -> int:
    if "--selftest" in argv:
        return selftest()
    if len(argv) >= 2:
        try:
            print(parse(bytes.fromhex(argv[1].replace(" ", ""))))
        except ValueError as e:
            print(f"error: {e}")
            return 1
        return 0
    print(__doc__)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
