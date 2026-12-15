#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Re-interleave a compact HF6853 image into the flashable 32+2 container.

This is the inverse of ``hf6853_deinterleave.py`` and the missing piece for
flashing a modified image.  From app offset 0x44 the code is stored as 32 data
bytes followed by a 2-byte tag, repeated every 34 bytes.  The tag is:

    CRC-16/CMS  poly 0x8005, init 0xFFFF, refin=false, refout=false,
                xorout=0, big-endian, over the 32 data bytes

Erased flash is ``32 * 0xFF + 0xFFFF``; the tool emits that for all-0xFF blocks
so a de-interleave -> re-interleave round-trip is byte-identical.

Usage:
    python3 tools/hf6853_reinterleave.py COMPACT OUT.bin [--footer-len 102]
    python3 tools/hf6853_reinterleave.py COMPACT OUT.bin --verify ORIGINAL.bin

The compact input is the output of ``hf6853_deinterleave.py`` (header 0x44 +
compacted code + plain footer).  Default footer length is 102 bytes (the RBL
footer of a standalone app); pass ``--footer-len 0`` for a footerless dump.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from hf6853_deinterleave import BLOCK, HEADER_LEN, PAYLOAD  # noqa: E402


def crc16_cms(data: bytes) -> int:
    """CRC-16/CMS: poly 0x8005, init 0xFFFF, no reflection, xorout 0."""
    crc = 0xFFFF
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x8005) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def reinterleave(compact: bytes, footer_len: int = 102) -> tuple[bytes, dict]:
    if len(compact) < HEADER_LEN + footer_len:
        raise ValueError("compact image is shorter than its header + footer")
    code_end = len(compact) - footer_len
    header = compact[:HEADER_LEN]
    code = compact[HEADER_LEN:code_end]
    footer = compact[code_end:]

    out = bytearray(header)
    blocks = 0
    erased = 0
    for pos in range(0, len(code), PAYLOAD):
        chunk = code[pos:pos + PAYLOAD]
        if len(chunk) == PAYLOAD:
            if chunk == b"\xFF" * PAYLOAD:
                out += chunk + b"\xFF\xFF"   # erased block: tag stays 0xFFFF
                erased += 1
            else:
                out += chunk + crc16_cms(chunk).to_bytes(2, "big")
            blocks += 1
        else:
            out += chunk                      # partial tail, no tag
    out += footer

    meta = {
        "input_bytes": len(compact),
        "output_bytes": len(out),
        "blocks": blocks,
        "erased_blocks": erased,
        "partial_tail_bytes": len(code) - blocks * PAYLOAD if len(code) % PAYLOAD else 0,
        "footer_bytes": len(footer),
        "output_sha256": hashlib.sha256(out).hexdigest(),
    }
    return bytes(out), meta


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("compact", type=Path)
    ap.add_argument("output", type=Path)
    ap.add_argument("--footer-len", type=int, default=102,
                    help="plain footer bytes at the end of the compact image (default 102)")
    ap.add_argument("--verify", type=Path, metavar="ORIGINAL",
                    help="compare the result byte-for-byte with ORIGINAL")
    ap.add_argument("--json", action="store_true")
    args = ap.parse_args(argv)

    compact = args.compact.read_bytes()
    out, meta = reinterleave(compact, args.footer_len)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(out)

    result: dict = {"meta": meta, "output": str(args.output)}
    if args.verify is not None:
        original = args.verify.read_bytes()
        same = original == out
        diff = None
        if not same and len(original) == len(out):
            diff = next((i for i, (a, b) in enumerate(zip(original, out)) if a != b), None)
        result["verify"] = {
            "original": str(args.verify),
            "original_bytes": len(original),
            "identical": same,
            "first_diff": diff,
        }
        if not same:
            print(f"verify FAILED at 0x{diff:x}" if diff is not None
                  else f"verify FAILED: size {len(original)} vs {len(out)}", file=sys.stderr)
            if args.json:
                print(json.dumps(result, indent=2))
            return 1

    if args.json:
        print(json.dumps(result, indent=2))
    else:
        print(f"input            {meta['input_bytes']} bytes")
        print(f"blocks           {meta['blocks']} (32 + 2 CRC-16/CMS)")
        print(f"erased blocks    {meta['erased_blocks']} (32*FF + FFFF)")
        print(f"partial tail     {meta['partial_tail_bytes']} bytes")
        print(f"footer           {meta['footer_bytes']} bytes")
        print(f"output           {meta['output_bytes']} bytes  sha256 {meta['output_sha256']}")
        if args.verify is not None:
            print(f"verify           {'identical' if result['verify']['identical'] else 'FAILED'}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main(sys.argv[1:]))
    except (AssertionError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        raise SystemExit(1)
