#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Decode the HF6853 `0xBE` demod-tap diagnostic frame.

The bench image sends one frame per 30 ms slot:

    68 BE 02 00 CK CK 00 4E | D1 01 00 00 | t0 t1 t2 |
    16 signed soft symbols | 36 sliced dibits | 10

Thresholds and samples are little-endian int16.  The same frame can be fed
from a file, stdin, or a serial port.  The decoder validates the frame
checksum before printing anything.
"""
from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from hf6853_frame import checksum  # noqa: E402

MAGIC = b"\xD1\x01"
PROBE_MAGIC = b"\xD1\x05"
PROBE_PAYLOAD_LEN = 8
PROBE_WRAPPED_LEN = 14
PAYLOAD_LEN = 78
FRAME_LEN = 87
TERMINATOR = 0x10


def build_diagnostic(thresholds, soft, sliced) -> bytes:
    """Build one diagnostic frame; used by --self-test."""
    payload = bytearray(MAGIC)
    payload += b"\x00\x00"
    for value in thresholds:
        payload += int(value).to_bytes(2, "little", signed=True)
    for value in soft:
        payload += int(value).to_bytes(2, "little", signed=True)
    payload += bytes(sliced)
    if len(payload) != PAYLOAD_LEN:
        raise ValueError(f"payload is {len(payload)} bytes, want {PAYLOAD_LEN}")
    frame = bytearray(b"\x68\xBE\x02\x00\x00\x00\x00" + bytes([PAYLOAD_LEN]))
    frame += payload
    frame.append(TERMINATOR)
    value = checksum(bytes(frame))
    frame[4] = value >> 8
    frame[5] = value & 0xFF
    return bytes(frame)


def decode(frame: bytes) -> dict:
    if len(frame) != FRAME_LEN:
        raise ValueError(f"frame is {len(frame)} bytes, want {FRAME_LEN}")
    if frame[0] != 0x68 or frame[1] != 0xBE or frame[2] != 0x02:
        raise ValueError("not a 0xBE upload frame")
    if frame[7] != PAYLOAD_LEN or frame[-1] != TERMINATOR:
        raise ValueError("bad length/terminator")
    if frame[8:10] != MAGIC:
        raise ValueError("not a demod-tap diagnostic payload")
    expected = checksum(bytes(frame[:4]) + b"\x00\x00" + bytes(frame[6:]))
    got = (frame[4] << 8) | frame[5]
    if expected != got:
        raise ValueError(f"bad checksum: got 0x{got:04X}, want 0x{expected:04X}")
    thresholds = list(struct.unpack_from("<3h", frame, 12))
    soft = list(struct.unpack_from("<16h", frame, 18))
    sliced = frame[50:86]
    return {
        "thresholds": thresholds,
        "soft": soft,
        "sliced": sliced,
        "sliced_hex": sliced.hex(" "),
    }


def decode_probe(data: bytes, offset: int = 0) -> dict:
    """Decode either the 14-byte 5F5F wrapper or its 8-byte payload."""
    if data[offset:offset + 2] == b"\x5F\x5F":
        if offset + PROBE_WRAPPED_LEN > len(data):
            raise ValueError("short wrapped probe")
        if data[offset + 2:offset + 4] != b"\x00\x08":
            raise ValueError("bad probe wrapper length")
        if data[offset + 12:offset + 14] != b"\x55\xAA":
            raise ValueError("bad probe wrapper trailer")
        payload = data[offset + 4:offset + 12]
    else:
        payload = data[offset:offset + PROBE_PAYLOAD_LEN]
        if len(payload) != PROBE_PAYLOAD_LEN:
            raise ValueError("short probe payload")
    if payload[:2] != PROBE_MAGIC:
        raise ValueError("not a threshold-probe payload")
    values = struct.unpack_from("<3h", payload, 2)
    return {"kind": "thresholds", "thresholds": list(values)}


def iter_frames(data: bytes):
    """Yield diagnostic frames, resynchronising on either transport shape."""
    i = 0
    while i < len(data):
        if data[i:i + 2] == b"\x5F\x5F":
            try:
                yield decode_probe(data, i)
                i += PROBE_WRAPPED_LEN
                continue
            except ValueError:
                pass
        if data[i:i + 4] == b"\x68\xBE\x02\x00" and i + FRAME_LEN <= len(data):
            try:
                item = decode(data[i:i + FRAME_LEN])
                item["kind"] = "demod"
                yield item
                i += FRAME_LEN
                continue
            except ValueError:
                pass
        if data[i:i + 2] == PROBE_MAGIC:
            try:
                yield decode_probe(data, i)
                i += PROBE_PAYLOAD_LEN
                continue
            except ValueError:
                pass
        i += 1


def show(item: dict, index: int) -> None:
    th = item["thresholds"]
    if item["kind"] == "thresholds":
        print(f"probe {index}: t0={th[0]} t1={th[1]} t2={th[2]}")
        return
    print(f"frame {index}: t0={th[0]} t1={th[1]} t2={th[2]}")
    print("  soft:", " ".join(str(v) for v in item["soft"]))
    print("  sliced:", item["sliced_hex"])


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("input", nargs="?", help="capture file, or - for stdin")
    ap.add_argument("--port", help="serial device to read continuously")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--self-test", action="store_true")
    args = ap.parse_args()

    if args.self_test:
        frame = build_diagnostic((-100, 0, 100), range(-8, 8), bytes(range(36)))
        item = decode(frame)
        assert item["thresholds"] == [-100, 0, 100]
        probe = b"\x5F\x5F\x00\x08\xD1\x05\x9C\xFF\x00\x00\x64\x00\x55\xAA"
        got = list(iter_frames(probe))
        assert got == [{"kind": "thresholds", "thresholds": [-100, 0, 100]}], got
        print("self-test OK:", item["thresholds"], item["soft"][:3], item["sliced"][:4].hex())
        return 0

    if args.port:
        import serial
        with serial.Serial(args.port, args.baud, timeout=1) as port:
            count = 0
            while True:
                data = port.read(port.in_waiting or 1)
                if not data:
                    continue
                for item in iter_frames(data):
                    count += 1
                    show(item, count)
                    if count >= 20:
                        return 0
    if not args.input:
        ap.error("give an input file, --port, or --self-test")
    data = sys.stdin.buffer.read() if args.input == "-" else Path(args.input).read_bytes()
    for count, item in enumerate(iter_frames(data), 1):
        show(item, count)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
