#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Distinct BT01 frames in a `rfoundry_debug.py bt dump` log: direction, first time, count and full payload.

The dump records what the module sends the radio (mic -> radio). The radio's side is not recorded: each mic frame's
reply is computed here the way drivers/input/bt_at/bt01_link.h builds it, marked "radio*".

    python tools/bt01_frames.py DUMP.txt
"""
import re
import sys

ITEMS = {0x02: 33, 0x05: 99, 0x06: 99, 0x07: 39, 0x09: 163, 0x0A: 131, 0x0B: 131, 0x0C: 36, 0x0D: 123, 0x0E: 145,
         0x10: 64, 0x11: 67, 0x12: 35, 0x13: 17, 0x14: 35, 0x15: 35, 0x16: 103, 0x17: 103, 0x18: 103, 0x19: 103,
         0x1A: 103, 0x1B: 68, 0x1C: 119, 0x1D: 18, 0x1E: 25, 0x1F: 109, 0x22: 147, 0x23: 147, 0x24: 35, 0x26: 172,
         0x28: 35, 0x29: 37, 0x2A: 37, 0x2C: 73, 0x2D: 73, 0x30: 35, 0x31: 35, 0x32: 35, 0x33: 35, 0x34: 35,
         0x35: 35, 0x37: 103, 0x38: 103, 0x4A: 135, 0x4D: 29, 0x4E: 7, 0x4F: 71, 0x50: 5, 0x51: 12, 0x52: 94,
         0x59: 59, 0x5A: 17, 0x5B: 4, 0x5E: 19}


def reply(p):
    """The radio's reply in short form (the item records are not rebuilt byte for byte)"""
    if p[:1] == b"\x04" and len(p) == 6:
        return f"04 {p[1]:02x} ... ({ITEMS.get(p[1], 35)} bytes)"
    if p[:1] == b"\x5a" and len(p) == 5:
        return "03 5a 00 00 5d"
    whole = {0x01: 16, 0x56: 23, 0x08: 23, 0x61: 1, 0x64: 14}
    if p and whole.get(p[0]) == len(p):
        f = bytes([3, p[0], 0, 0])
        return (f + bytes([sum(f) & 0xFF])).hex(" ")
    return "(none: not a whole frame)"


def frames(path):
    """(time, payload) for each +ADATA payload the module passed on, cut to its stated length"""
    stream = bytearray()
    marks = []  # (offset in stream, time)
    for line in open(path, encoding="utf-8-sig", errors="replace"):
        m = re.match(r"\s+([\d.]+)s\s+((?:[0-9a-f]{2} ?)+)", line)
        if m:
            marks.append((len(stream), float(m.group(1))))
            stream += bytes.fromhex(m.group(2))
    for m in re.finditer(rb"\+ADATA:\d\d,(\d{3})\r\n", stream):
        t = 0.0
        for off, tt in marks:
            if off > m.start():
                break
            t = tt
        n = int(m.group(1))
        yield t, bytes(stream[m.end():m.end() + n])


def main():
    seen = {}
    for t, p in frames(sys.argv[1]):
        k = p.hex(" ")
        if k not in seen:
            seen[k] = [t, 0, p]
        seen[k][1] += 1
    for k, (t, c, p) in sorted(seen.items(), key=lambda kv: kv[1][0]):
        print(f"{t:7.2f}s  x{c:<3d} mic    {k}")
        print(f"{'':16s}radio* {reply(p)}")


if __name__ == "__main__":
    main()
