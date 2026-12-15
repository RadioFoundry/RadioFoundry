#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build a patched HF6853 (BK7252) baseband image for the Radtel RT-4D.

The vendor app image is a user-supplied dependency and is NOT in this tree.
Download the Radtel RT-4D DMR Upgrade Tool package (V1.2.0.24, 251010) which
contains FM100B_V1.2.0.24_20251010.bin (1,527,808 bytes), then run:

    python3 boards/rt4d/hf6853/build_patch.py /path/to/FM100B_V1.2.0.24_20251010.bin

The output is build/rt4d/hf6853/hf6853_patch.bin, a 1,527,808-byte flashable
application image for the stock OEM DMR Upgrade Tool.

Caves (compact app offsets):
  RX symbol stream  0xC8A50 (link 0xD8A4C, up to 1,678 B; currently ~900 B)
  TX 4FSK cave      0xCB600 (link 0xDB5FC, up to 384 B; currently 320 B)
  UART 0xB5 feeder  0xCB800 (link 0xDB7FC, up to 640 B; currently 544 B)
The TX and feeder caves live in the large application zero-padding run
(0xCB5A1..0xCC632) so the timing-recovery RX cave can grow.
Hooks (compact app offsets): RX state machine 0x42FB0; TX 0x4071C;
B5 dispatcher 0x24054.

The vendor image is de-interleaved (32 code + 2 CRC-16/CMS bytes per 34-byte
block), patched, then re-interleaved. No vendor bytes are shipped here.
"""
from __future__ import annotations

import argparse
import hashlib
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
sys.path.insert(0, str(HERE))
from hf6853_deinterleave import detect_file_base, deinterleave  # noqa: E402
from hf6853_reinterleave import reinterleave  # noqa: E402

EXPECTED_INPUT_SHA256 = "e4b679d39c972d07123dad62b6a50830f06bb73f91a4cdafa11ee958ed5cddb4"
EXPECTED_OUTPUT_SHA256 = "d5c2cd8f43409f9b8572db7b9d35d48b5b9ab10ff70a74b0fb2f25a966489207"
APP_BYTES = 0x175000
FOOTER_BYTES = 102
CROSS = os.environ.get("CROSS_COMPILE", "arm-none-eabi-")

RX_VMA, TX_VMA, FD_VMA = 0xD8A4C, 0xDB5FC, 0xDB7FC
CAVES = (
    (0xC8A50, "RX", 0x68E),
    (0xCB600, "TX", 0x180),
    (0xCB800, "FEEDER", 0x280),
)
HOOKS = (
    (0x42FB0, bytes.fromhex("f030d8e1"), "RX state machine"),
    (0x4071C, bytes.fromhex("0010a0e3"), "TX modulator"),
    (0x24054, bytes.fromhex("18169fe5"), "B5 dispatcher"),
)


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def asm_link(src: Path, work: Path, name: str, vma: int, defs: dict[str, int]) -> bytes:
    obj = work / f"{name}.o"
    elf = work / f"{name}.elf"
    binf = work / f"{name}.bin"
    run = lambda cmd: subprocess.run(cmd, check=True)
    run([CROSS + "as", "-march=armv5te", str(src), "-o", str(obj)])
    ld = [CROSS + "ld", f"-Ttext={hex(vma)}"]
    for key, value in defs.items():
        ld += ["--defsym", f"{key}={hex(value)}"]
    run(ld + ["-o", str(elf), str(obj)])
    run([CROSS + "objcopy", "-O", "binary", "--only-section=.text", str(elf), str(binf)])
    return binf.read_bytes()


def arm_bl(off: int, target_nominal: int) -> bytes:
    disp = (target_nominal - (off + 0xFFFC + 8)) >> 2
    return struct.pack("<I", 0xEB000000 | (disp & 0xFFFFFF))


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("firmware", type=Path,
                    help="Radtel FM100B_V1.2.0.24_20251010.bin (user-supplied)")
    ap.add_argument("--out-dir", type=Path, default=REPO / "build/rt4d/hf6853",
                    help="output directory (default: build/rt4d/hf6853)")
    args = ap.parse_args(argv)

    raw = args.firmware.read_bytes()
    digest = sha256(raw)
    if len(raw) != APP_BYTES or digest != EXPECTED_INPUT_SHA256:
        print(f"error: {args.firmware} is not the expected RT-4D V1.2.0.24 baseband image", file=sys.stderr)
        print(f"  expected: {APP_BYTES} bytes, sha256 {EXPECTED_INPUT_SHA256}", file=sys.stderr)
        print(f"  observed: {len(raw)} bytes, sha256 {digest}", file=sys.stderr)
        print("Download the Radtel RT-4D DMR Upgrade Tool package (251010) and use "
              "FM100B_V1.2.0.24_20251010.bin. See boards/rt4d/hf6853/README.md.", file=sys.stderr)
        return 1

    file_base = detect_file_base(raw)
    compact, meta = deinterleave(raw, file_base)
    if reinterleave(compact, FOOTER_BYTES)[0] != raw:
        print("error: de-interleave/re-interleave round-trip failed", file=sys.stderr)
        return 1
    print(f"stock compact    {len(compact)} bytes  sha256 {sha256(compact)}")

    with tempfile.TemporaryDirectory(prefix="rt4d_hf6853_") as td:
        work = Path(td)
        rx = asm_link(HERE / "rx_stream.s", work, "rx", RX_VMA,
                      {"malloc": 0x9F424, "submit_direct": 0x4CB9C, "free_buffer": 0x9F494})
        tx = asm_link(HERE / "tx_cave.s", work, "tx", TX_VMA, {})
        fd = asm_link(HERE / "feeder_cave.s", work, "feeder", FD_VMA,
                      {"malloc": 0x9F424, "submit_direct": 0x4CB9C, "free_buffer": 0x9F494,
                       "stock_b5_resume": 0x34054, "dispatcher_done": 0x33660})
        blobs = {"RX": rx, "TX": tx, "FEEDER": fd}
        for _, tag, limit in CAVES:
            if len(blobs[tag]) > limit:
                print(f"error: {tag} cave is {len(blobs[tag])} bytes, limit {limit}", file=sys.stderr)
                return 1

        app = bytearray(compact)
        for off, original, label in HOOKS:
            if app[off:off + 4] != original:
                print(f"error: unexpected {label} bytes at app 0x{off:x}", file=sys.stderr)
                return 1
        app[0x42FB0:0x42FB4] = arm_bl(0x42FB0, RX_VMA)
        app[0x4071C:0x40720] = arm_bl(0x4071C, TX_VMA)
        off = 0x24054
        disp = (FD_VMA - (off + 0xFFFC + 8)) >> 2
        app[off:off + 4] = struct.pack("<I", 0xEA000000 | (disp & 0xFFFFFF))
        for base, tag, _ in CAVES:
            blob = blobs[tag]
            if app[base:base + len(blob)] != b"\0" * len(blob):
                print(f"error: {tag} cave target 0x{base:x} is not empty", file=sys.stderr)
                return 1
            app[base:base + len(blob)] = blob

        flash, rmeta = reinterleave(bytes(app), FOOTER_BYTES)
        if len(flash) != APP_BYTES:
            print(f"error: output is {len(flash)} bytes, expected {APP_BYTES}", file=sys.stderr)
            return 1
        out_hash = sha256(flash)
        if out_hash != EXPECTED_OUTPUT_SHA256:
            print("error: patched image hash differs from the tested build", file=sys.stderr)
            print(f"  expected: {EXPECTED_OUTPUT_SHA256}", file=sys.stderr)
            print(f"  observed: {out_hash}", file=sys.stderr)
            return 1
        args.out_dir.mkdir(parents=True, exist_ok=True)
        out = args.out_dir / "hf6853_patch.bin"
        out.write_bytes(flash)
        print(f"caves            RX {len(rx)} B, TX {len(tx)} B, feeder {len(fd)} B")
        print(f"patch blocks     {rmeta['blocks']} (32 + 2 CRC-16/CMS), erased {rmeta['erased_blocks']}")
        print(f"output           {out} ({len(flash)} bytes)")
        print(f"output sha256    {out_hash}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main(sys.argv[1:]))
    except subprocess.CalledProcessError as exc:
        print(f"error: tool failed: {' '.join(exc.cmd)}", file=sys.stderr)
        raise SystemExit(exc.returncode or 1)
