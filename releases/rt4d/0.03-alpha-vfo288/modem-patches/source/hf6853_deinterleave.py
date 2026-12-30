#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""De-interleave a Beken BK7252 (HF6853) flash image.

The HF6853 app is stored as 32 bytes of code followed by 2 bytes of metadata,
repeated every 34 bytes.  The app header (app offset 0x00..0x43) and the 102-byte
RBL footer at app offset 0x174F9A are plain.  Raw disassembly of the flash image
therefore drifts by 2 bytes every 34-byte block; the loader de-interleaves the code
into a compact stream before executing it.

This tool produces the compact (logical) image.  The reset stub, the AT string pool
and the host->module dispatcher are used as self-tests.

Usage:
    python3 tools/hf6853_deinterleave.py IMAGE OUT.bin [--app-base 0x11000] [--verify]
    python3 tools/hf6853_deinterleave.py IMAGE --verify --json

The image may be either:
  * the 2 MB full-flash dump (app at 0x11000), or
  * the 1.5 MB standalone app (app at 0x0).

Layout (app-relative):
    0x00000..0x00043  header, plain
    0x00044..0x174F9A  code, 32 code + 2 metadata per 34-byte block
    0x174F9A..0x175000 RBL footer, plain (102 bytes)

The trailing code block is partial: 0x174F9A - 0x44 = 0x174F56, which is
44930 * 34 + 18, so the last code block contributes 18 bytes (not 32).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

HEADER_LEN = 0x44
BLOCK = 34
PAYLOAD = 32
APP_LEN = 0x175000
FOOTER_OFF = 0x174F9A
FOOTER_LEN = APP_LEN - FOOTER_OFF

# App-relative anchors (add app_base for the 2 MB dump).
RESET_OFF = 0x44
DISPATCH_TABLE_OFF = 0x23AEC          # 0x34AEC in the 2 MB dump
DISPATCH_DEFAULT_OFF = 0x229BC        # 0x339BC in the 2 MB dump
DISPATCH_ENTRIES = 0xEF               # cmd 0x01..0xEF
KNOWN_COMMANDS = [
    0x05, 0x25, 0x45, 0x0B, 0x0C, 0x48, 0x55, 0x4D, 0x02, 0x4C, 0x09,
    0x49, 0x06, 0x0A, 0x07, 0x62, 0x82, 0x81, 0x84, 0x57, 0x2A,
]
RESET_WORDS = [
    0xE10F0000,  # mrs r0, cpsr
    0xE38000C0,  # orr r0, r0, #0xc0
    0xE121F000,  # msr cpsr_c, r0
    0xE10F0000,  # mrs r0, cpsr
    0xE3C0001F,  # bic r0, r0, #0x1f
    0xE380001F,  # orr r0, r0, #0x1f
    0xE121F000,  # msr cpsr_c, r0
]
CLEAN_STRINGS = [
    b"ATC_SwitchChannel",
    b"ATVoiceEncryptQueryCnf",
    b"ATC_MonitorSwitch",
    b"mpb_select_tx_rate rate:%d",
]


def detect_file_base(data: bytes) -> int:
    """Return the file offset of the app header (0x11000 dump, 0 standalone)."""
    if len(data) >= 0x11004 and data[0x11000:0x11004] == b"\x0e\x00\x00\xea":
        return 0x11000
    if len(data) >= 4 and data[0:4] == b"\x0e\x00\x00\xea":
        return 0
    raise ValueError("not an HF6853 app image (no Beken header at 0x11000 or 0x0)")


def deinterleave(data: bytes, file_base: int) -> tuple[bytes, dict]:
    """Return the compact app image and interleave metadata.

    ``file_base`` is the file offset of the app header, not the link address.
    Both the 2 MB dump and the standalone app link at 0x11000; the standalone
    stores the app at file offset 0.
    """
    code_start = file_base + HEADER_LEN
    footer_start = file_base + FOOTER_OFF
    app_end = min(file_base + APP_LEN, len(data))
    if footer_start > len(data):
        # A truncated dump: de-interleave what is present and stop.
        footer_start = len(data)
        footer = b""
    else:
        footer = data[footer_start:app_end]

    prefix = data[:code_start]
    code = bytearray()
    blocks = 0
    pos = code_start
    while pos + BLOCK <= footer_start:
        code += data[pos:pos + PAYLOAD]
        blocks += 1
        pos += BLOCK
    tail = data[pos:footer_start]
    if tail:
        code += tail[:PAYLOAD]
    out = prefix + bytes(code) + footer
    meta = {
        "file_base": file_base,
        "code_start": code_start,
        "footer_start": footer_start,
        "blocks": blocks,
        "trailing_code_bytes": len(tail),
        "footer_bytes": len(footer),
        "input_bytes": len(data),
        "output_bytes": len(out),
        "output_sha256": hashlib.sha256(out).hexdigest(),
    }
    return out, meta


def log_to_phys(logical: int, file_base: int) -> int:
    start = file_base + HEADER_LEN
    if logical < start:
        return logical
    b, w = divmod(logical - start, PAYLOAD)
    return start + b * BLOCK + min(w, PAYLOAD)


def phys_to_log(physical: int, file_base: int) -> int:
    start = file_base + HEADER_LEN
    if physical < start:
        return physical
    b, w = divmod(physical - start, BLOCK)
    return start + b * PAYLOAD + min(w, PAYLOAD)


def verify(out: bytes, file_base: int, link_base: int) -> dict:
    """Self-test the compact image.  Raises AssertionError on failure.

    The table *address* follows the file layout (file_base); the table *values*
    follow the link address (link_base).  Both stock images link at 0x11000.
    """
    base = file_base
    # 1. Reset stub decodes as the known MRS/ORR/MSR sequence.
    for i, want in enumerate(RESET_WORDS):
        off = base + RESET_OFF + i * 4
        got = struct.unpack_from("<I", out, off)[0]
        assert got == want, f"reset word {i} at 0x{off:x}: 0x{got:08x} != 0x{want:08x}"

    # 2. The string pool is clean (the raw image shows ATC_Mon}, ATVoiceEncryptQum, etc.).
    for s in CLEAN_STRINGS:
        assert s in out, f"missing clean string {s!r}"

    # 3. Dispatcher table: 239 entries, first entry, default, and all 21 known commands.
    tbl = base + DISPATCH_TABLE_OFF
    entries = list(struct.unpack_from("<%dI" % DISPATCH_ENTRIES, out, tbl))
    assert len(entries) == DISPATCH_ENTRIES
    default = link_base + DISPATCH_DEFAULT_OFF
    assert entries[0] == link_base + 0x22EA4, (
        f"table[0]=0x{entries[0]:x}, expected 0x{link_base + 0x22EA4:x}"
    )
    assert default in entries, "default handler not present in the dispatch table"
    missing = []
    for cmd in KNOWN_COMMANDS:
        h = entries[cmd - 1]
        if h == default:
            missing.append(cmd)
    assert not missing, f"known commands fell to default: {missing}"

    return {
        "reset_stub": "ok",
        "strings": "ok",
        "dispatch_entries": len(entries),
        "dispatch_default": f"0x{default:06x}",
        "known_commands_non_default": len(KNOWN_COMMANDS),
    }


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("image", type=Path)
    ap.add_argument("output", type=Path, nargs="?")
    ap.add_argument("--file-base", type=lambda x: int(x, 0), default=None,
                    help="file offset of the app header (default: auto-detect 0x11000 or 0)")
    ap.add_argument("--link-base", type=lambda x: int(x, 0), default=0x11000,
                    help="link address of the app header (default: 0x11000)")
    ap.add_argument("--verify", action="store_true", help="run the self-test")
    ap.add_argument("--json", action="store_true", help="print a JSON summary")
    args = ap.parse_args(argv)

    data = args.image.read_bytes()
    file_base = args.file_base if args.file_base is not None else detect_file_base(data)
    link_base = args.link_base
    out, meta = deinterleave(data, file_base)
    meta["link_base"] = link_base
    result = {"meta": meta, "logical_e": {
        "reset_stub": f"0x{link_base + RESET_OFF:06x}",
        "dispatch_table": f"0x{link_base + DISPATCH_TABLE_OFF:06x}",
        "dispatch_default": f"0x{link_base + DISPATCH_DEFAULT_OFF:06x}",
    }}
    if args.verify:
        result["verify"] = verify(out, file_base, link_base)
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_bytes(out)
        result["output"] = str(args.output)
    if args.json:
        print(json.dumps(result, indent=2))
    else:
        print(f"file base        0x{file_base:06x}")
        print(f"link base        0x{link_base:06x}")
        print(f"input            {meta['input_bytes']} bytes")
        print(f"code blocks      {meta['blocks']} (32 code + 2 metadata)")
        print(f"trailing code    {meta['trailing_code_bytes']} bytes")
        print(f"footer           {meta['footer_bytes']} bytes (plain)")
        print(f"output           {meta['output_bytes']} bytes  sha256 {meta['output_sha256']}")
        if args.verify:
            v = result["verify"]
            print(f"verify           reset={v['reset_stub']} strings={v['strings']} "
                  f"entries={v['dispatch_entries']} known={v['known_commands_non_default']}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main(sys.argv[1:]))
    except (AssertionError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        raise SystemExit(1)
