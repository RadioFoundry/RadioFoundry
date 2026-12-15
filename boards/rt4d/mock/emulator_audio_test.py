#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Emulator regression for the HF6853 audio bridge (capture + playback).

Runs a patched RT-4D HF6853 full image in BekenEmulator with synthetic audio:
1. Capture: B0 + B5 opt6 + BE, feed a 100 Hz 24 kSa/s sine, expect D1 08
   frames with 80 mu-law bytes per 10 ms and an identical 80-sample period.
2. Playback: B0 + B1 + B5 opt7 (120 mu-law bytes) + B5 start, expect one
   360-sample half-slot in the DAC capture with each decoded sample held 3x.

Model/emulator provenance only; no vendor firmware is included. Supply the
user-built patched full image and an emulator binary:
  python3 emulator_audio_test.py --bekensim /path/bekensim --image /path/patched_full.bin \
      [--t0 34800000 for .24 or 42000000 for .32]
"""
from __future__ import annotations

import argparse
import math
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from hf6853_frame import build_long, parse  # noqa: E402


def frame(cmd: int, payload: bytes = b"") -> bytes:
    """Host request with a1=a2=1 and arg4=len(payload), matching baseband_build."""
    return build_long(cmd, 1, 1, len(payload), payload)


def ulaw_encode(pcm: int) -> int:
    mag = pcm
    sign = 0
    if mag < 0:
        mag = -mag
        sign = 0x80
    if mag > 32635:
        mag = 32635
    mag += 132
    seg = 7
    bit = 0x4000
    while seg > 0 and not (mag & bit):
        bit >>= 1
        seg -= 1
    mant = (mag >> (seg + 3)) & 0x0F
    return (~(sign | (seg << 4) | mant)) & 0xFF


def ulaw_decode(code: int) -> int:
    c = (~code) & 0xFF
    seg = (c >> 4) & 7
    mag = ((((c & 0x0F) << 3) + 132) << seg) - 132
    return -mag if (c & 0x80) else mag


def make_sine(path: Path, rate: int, hz: int, n: int, amp: int) -> bytes:
    raw = b"".join(struct.pack("<h", int(amp * math.sin(2.0 * math.pi * hz * i / rate)))
                   for i in range(n))
    path.write_bytes(raw)
    return raw


def run_emu(bekensim: Path, image: Path, schedule: Path, t0: int, extra: int,
            env_extra: dict[str, str], cwd: Path) -> bytes:
    env = dict(os.environ)
    env.update(env_extra)
    env["EMU_MAX_INSNS"] = str(t0 + extra)
    env["BK_UART_BINARY"] = "1"
    env["BK_UART_GATE"] = "1"
    env["BK_UART_SCHED"] = str(schedule)
    cmd = [str(bekensim), "--only-uart", "--chip", "BK7252",
           "--uart1-rx-delay", str(t0), str(image)]
    p = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                       cwd=str(cwd))
    if p.returncode != 0:
        raise RuntimeError(f"bekensim exited {p.returncode}")
    return p.stdout


def write_sched(path: Path, t0: int, payload: bytes) -> None:
    path.write_bytes(struct.pack("<QI", t0, len(payload)) + payload)


def parse_audio_frames(data: bytes) -> list[bytes]:
    frames: list[bytes] = []
    i = 0
    while True:
        j = data.find(b"\x5F\x5F", i)
        if j < 0:
            break
        if j + 4 <= len(data):
            n = (data[j + 2] << 8) | data[j + 3]
            end = j + 4 + n + 2
            if end <= len(data) and data[j + 4:j + 6] == b"\xD1\x08" and data[j + 4 + n:end] == b"\x55\xAA":
                frames.append(data[j + 6:j + 4 + n])
        i = j + 2
    return frames


def check_capture(bekensim: Path, image: Path, t0: int, work: Path) -> int:
    sine = work / "sine24.raw"
    make_sine(sine, 24000, 100, 24000, 12000)
    schedule = work / "rx_sched.bin"
    init = frame(0xB0, b"\x01") + frame(0xB5, bytes([6, 1, 0])) + \
        frame(0xBE, bytes([1, 1, 0, 1]))
    write_sched(schedule, t0, init)
    out = run_emu(bekensim, image, schedule, t0, 30_000_000,
                  {"BK_AUDIO_IN": str(sine), "BK_AUDIO_IN_LOOP": "1"}, work)
    frames = parse_audio_frames(out)
    if len(frames) < 2:
        raise AssertionError(f"capture frames {len(frames)}, expected >=2")
    if any(len(f) != 80 for f in frames):
        raise AssertionError(f"capture frame lengths {set(map(len, frames))}")
    # 100 Hz at 8 kSa/s is exactly one 80-sample frame period: all steady
    # frames are identical. Allow the very first frame to be a startup partial.
    steady = frames[1:]
    if any(f != steady[0] for f in steady):
        raise AssertionError("capture frames are not periodic 80-sample sine frames")
    print(f"capture ok: {len(frames)} frames x 80 bytes (periodic 100 Hz period)")
    return len(frames)


def check_playback(bekensim: Path, image: Path, t0: int, work: Path) -> int:
    # 120 samples = 15 ms (one B5/TX half-slot) at 8 kSa/s, 100 Hz sine.
    samples = [int(12000 * math.sin(2.0 * math.pi * 100 * i / 8000)) for i in range(120)]
    ulaw = bytes(ulaw_encode(s) for s in samples)
    init = frame(0xB0, b"\x01") + frame(0xB5, bytes([6, 1, 0])) + \
        frame(0xB1, bytes.fromhex(
            "01 01 03 17 d9 6c 48 17 d9 6c 48 19 ef 7b 08 19 ef 7b 08 "
            "1c 03 3f d8 1c 03 3f d8")) + \
        frame(0xB5, bytes([7]) + ulaw) + frame(0xB5, bytes([1, 1, 0, 2]))
    schedule = work / "playback_sched.bin"
    write_sched(schedule, t0, init)
    dac = work / "playback_dac.raw"
    run_emu(bekensim, image, schedule, t0, 9_000_000,
            {"BK_AUDIO_OUT": str(dac)}, work)
    raw = dac.read_bytes()
    vals = struct.unpack(f"<{len(raw) // 2}h", raw)[0::2]
    # Stock modulator scaling: 2850 + (sample * 9600 >> 14), sample held 3x.
    expected = [2850 + ((ulaw_decode(b) * 9600) >> 14) for b in ulaw if ulaw_decode(b) != 0]
    found: list[int] = []
    i = 0
    while i + 2 < len(vals):
        v = vals[i]
        if v in (0, 2850):
            i += 1
            continue
        if vals[i] == vals[i + 1] == vals[i + 2]:
            found.append(v)
            i += 3
        else:
            i += 1
    if len(found) < len(expected) or found[:len(expected)] != expected:
        raise AssertionError(
            f"playback DAC mismatch: found {len(found)} triples, expected {len(expected)}; "
            f"first found {found[:8]} expected {expected[:8]}")
    print(f"playback ok: {len(found)} x 3-sample DAC triples match mu-law decode")
    return len(found)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--bekensim", type=Path, required=True)
    ap.add_argument("--image", type=Path, required=True,
                    help="patched HF6853 full 2 MB image with audio caves")
    ap.add_argument("--t0", type=int, default=34800000,
                    help="instruction count to release UART/schedule (.24 34.8M, .32 42M)")
    a = ap.parse_args(argv)
    if not a.bekensim.is_file():
        print(f"error: bekensim not found: {a.bekensim}", file=sys.stderr)
        return 2
    if not a.image.is_file():
        print(f"error: image not found: {a.image}", file=sys.stderr)
        return 2
    with tempfile.TemporaryDirectory(prefix="rt4d_emu_audio_") as td:
        work = Path(td)
        ncap = check_capture(a.bekensim, a.image, a.t0, work)
        nplay = check_playback(a.bekensim, a.image, a.t0, work)
    print(f"emulatorAudioTest: ok (capture {ncap} frames, playback {nplay} triples)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
