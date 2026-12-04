#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Run the actual firmware decoder against the generated font pack, not a radio dump."""
import ctypes
import hashlib
import importlib.util
import os
from pathlib import Path
import shlex
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
raw = (ROOT / "tools/cjk-extension.bin").read_bytes()
assert hashlib.sha256(raw).hexdigest() == "634f2296eff3c823bf17ed6fe31a7cefd33773c2e3a0a0fbbad8ed2b0dd7511b"
_, size, count, pages, dataoff, _, _ = struct.unpack_from("<8s6I", raw)
image = raw[:size]
import re
header = (ROOT / "core/ui/cjk-row-dict.h").read_text()
db = struct.pack(">256H", *(int(v, 16) for v in re.findall(r"0x([0-9a-fA-F]{4})u", header)))
spec = importlib.util.spec_from_file_location("cjk_pack", ROOT / "tools/cjk_pack.py")
p = importlib.util.module_from_spec(spec)
spec.loader.exec_module(p)

with tempfile.TemporaryDirectory(prefix="rf-cjk-test-") as tmp:
    src = Path(tmp) / "test.c"
    src.write_text(r"""
#include "hal_flash.h"
#include <string.h>
#define CJK_FONT_BYTES 32
static uint8_t flash[90112];
static unsigned violations, reads;
static bool reject;
static bool rd(uint32_t a, void *b, uint32_t n) {
    reads++;
    if (a < 0xFEA000u || a - 0xFEA000u >= sizeof flash || n > sizeof flash - (a - 0xFEA000u)) {
        violations++; return false;
    }
    if (reject) return false;
    memcpy(b, flash + a - 0xFEA000u, n);
    return true;
}
static hal_flash_map_t map = {.openfw_end=0xE00000u, .staging_addr=0xF00000u,
    .staging_size=0x40000u, .cjk_addr=0xFEA000u, .cjk_size=90112};
static hal_flash_t f = {.size=0x1000000u, .erase_size=4096, .read=rd, .map=&map};
static const struct { const hal_flash_t *flash; } board = {&f};
void load(const uint8_t *b) { memcpy(flash, b, sizeof flash); }
void flip(unsigned i) { flash[i] ^= 1; }
void fail(int b) { reject = b; }
void overlap(int b) { map.staging_size = b ? 0x100000u : 0x40000u; }
void absent(int b) { map.cjk_size = b ? 0 : 90112; }
void small(int b) { f.size = b ? 0x800000u : 0x1000000u; }
unsigned bad_reads(void) { return violations; }
unsigned read_count(void) { return reads; }
#include "cjk-extension.inc"
""")
    so = Path(tmp) / "test.so"
    subprocess.run(shlex.split(os.environ.get("CC", "cc")) + ["-std=c11", "-O2", "-Wall", "-Wextra", "-Werror", "-shared", "-fPIC",
        "-I" + str(ROOT / "hal"), "-I" + str(ROOT / "core/ui"), str(src), "-o", str(so)], check=True)
    lib = ctypes.CDLL(str(so))
    lib.load.argtypes = [ctypes.c_char_p]
    lib.load(raw)
    lib.cjk_font_extension.argtypes = [ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint8)]
    lib.cjk_font_extension.restype = ctypes.c_bool
    out = (ctypes.c_uint8 * 32)()
    keys = set()
    for pg in range(pages):
        first, n, rel = struct.unpack_from("<HHI", image, 32 + pg * 8)
        for i in range(first, first + n):
            low, off = struct.unpack_from("<BH", image, 688 + 3 * i)
            cp = ((pg + 0x4e) << 8) | low
            assert lib.cjk_font_extension(cp, out) and bytes(out) == p.unpack(image, db, cp), hex(cp)
            keys.add(cp)
    assert len(keys) == count == 2974
    for cp in range(0x4e00, 0xa000):
        if cp not in keys:
            assert not lib.cjk_font_extension(cp, out), hex(cp)
    for cp in (0, 0x4dff, 0xa000, 0x110000, 0xffffffff):
        assert not lib.cjk_font_extension(cp, out)
    cp = min(keys)
    lib.flip(0)
    assert not lib.cjk_font_extension(cp, out)
    lib.flip(0)
    lib.fail(1)
    assert not lib.cjk_font_extension(cp, out)
    lib.fail(0)
    for toggle in (lib.overlap, lib.absent, lib.small):
        toggle(1)
        before = lib.read_count()
        assert not lib.cjk_font_extension(cp, out) and lib.read_count() == before
        toggle(0)
    pg = (cp >> 8) - 0x4e
    first, n, rel = struct.unpack_from("<HHI", image, 32 + pg * 8)
    _, off = struct.unpack_from("<BH", image, 688 + 3 * first)
    pos = dataoff + rel + off
    mask = struct.unpack_from("<I", image, pos)[0]
    crcpos = pos + 4 + sum((0, 0, 1, 2)[(mask >> (2*i)) & 3] for i in range(16))
    lib.flip(crcpos)
    assert not lib.cjk_font_extension(cp, out)
    lib.flip(crcpos)
    assert lib.cjk_font_extension(cp, out)
    assert lib.bad_reads() == 0
print("cjkExtensionTest: 2974 glyphs, missing glyphs, bad headers/CRC, read errors, absent/overlapping/small maps: PASS")
