#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Fail a C-SKY image that uses the HI/LO multiply unit outside the objects allowed to (docs/spec/gotchas.md 13.13).

The hrc7000 port's context switch and interrupt entry save r0-r13, r15, PSR and PC, not HI and LO
(platform/hrc7000/freertos/portasm.S). Code built with -mdsp keeps 64-bit products in HI:LO (muls, mulu, mulsa, ...,
read back with mfhi and mflo), so it is correct only while one task alone uses the unit and no interrupt handler
does. The platform builds the objects that run in the audio task alone with -mdsp (platform/hrc7000/platform.mk); this
check, run after every link, fails when any other code in the image holds a HI/LO instruction.

The linked image carries the first object's ISA attribute (no DSP), so objdump would print every HI/LO instruction
as .long. The check disassembles a copy whose Tag_CSKY_ISA_FLAGS has the DSP bits set, then places each HI/LO
instruction in its input section through the link map.

  make BOARD=<radio>        (the platform's ELF_CHECK runs it after the link)
  tools/csky_hilo_check.py --objdump csky-elf-objdump --objcopy csky-elf-objcopy --map x.map --allow a.o x.elf
  tools/csky_hilo_check.py --self-test
"""
import argparse
import bisect
import os
import re
import subprocess
import sys
import tempfile

# Instructions that read or write HI and LO on the CK803S with its DSP unit. The base ISA's mult (32 x 32 -> 32) and
# mulsh (16 x 16 -> 32) write a general register; every other multiply mnemonic is counted, so a DSP form missing from
# this list still fails the check
HILO_MOVES = {"mfhi", "mflo", "mthi", "mtlo", "mfhis", "mflos"}
BASE_MULTIPLIES = {"mult", "mulsh"}

# The attribute vendor subsection: tags 4 (arch name), 5 (CPU name) and 21 (FPU number module) are strings, the rest
# ULEB128 numbers. ISA_FLAGS is tag 6; csky-elf-gcc 14 -mdsp adds these bits to it (readelf -A of an -mdsp object:
# 0x18a84e against 0xa84e)
TAG_ISA_FLAGS = 6
STRING_TAGS = {4, 5, 21}
ISA_DSP_BITS = 0x180000

FUNC_RE = re.compile(r"^([0-9a-f]+) <(.+)>:$")
INSN_RE = re.compile(r"^\s*([0-9a-f]+):\t(?:[0-9a-f]{4}|[0-9a-f]{8})\s*\t(\S+)")
MAP_ONE_RE = re.compile(r"^ (\S+)\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S+)$")
MAP_NAME_RE = re.compile(r"^ (\S+)$")
MAP_REST_RE = re.compile(r"^\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S+)$")


def is_hilo(mnemonic):
    m = mnemonic.lower()
    if m in HILO_MOVES:
        return True
    if m in BASE_MULTIPLIES:
        return False
    return m.startswith("mul") or m.startswith("vmul")


def uleb(data, i):
    value = shift = 0
    while True:
        b = data[i]
        i += 1
        value |= (b & 0x7F) << shift
        shift += 7
        if not b & 0x80:
            return value, i


def uleb_bytes(value):
    out = bytearray()
    while True:
        b = value & 0x7F
        value >>= 7
        out.append(b | (0x80 if value else 0))
        if not value:
            return bytes(out)


def with_dsp(attrs):
    """The .csky.attributes contents with the DSP bits in Tag_CSKY_ISA_FLAGS (added if missing)."""
    if attrs[:1] != b"A":
        raise ValueError("not an attribute section (no 'A' version byte)")
    out = bytearray(b"A")
    i = 1
    while i < len(attrs):
        length = int.from_bytes(attrs[i:i + 4], "little")
        end = i + length
        vendor_end = attrs.index(b"\0", i + 4) + 1
        vendor = attrs[i + 4:vendor_end]
        body = bytearray()
        j = vendor_end
        while j < end:
            tag = attrs[j]
            sub_len = int.from_bytes(attrs[j + 1:j + 5], "little")
            sub_end = j + sub_len
            k = j + 5
            tags = bytearray()
            found = False
            while k < sub_end:
                t, k = uleb(attrs, k)
                if t in STRING_TAGS:
                    z = attrs.index(b"\0", k) + 1
                    tags += uleb_bytes(t) + attrs[k:z]
                    k = z
                else:
                    v, k = uleb(attrs, k)
                    if vendor == b"csky\0" and tag == 1 and t == TAG_ISA_FLAGS:
                        v |= ISA_DSP_BITS
                        found = True
                    tags += uleb_bytes(t) + uleb_bytes(v)
            if vendor == b"csky\0" and tag == 1 and not found:
                tags += uleb_bytes(TAG_ISA_FLAGS) + uleb_bytes(ISA_DSP_BITS)
            body += bytes([tag]) + (5 + len(tags)).to_bytes(4, "little") + tags
            j = sub_end
        sub = vendor + body
        out += (4 + len(sub)).to_bytes(4, "little") + sub
        i = end
    return bytes(out)


def elf_section(elf, name):
    """The contents of a little-endian ELF32 file's section, or None."""
    if elf[:4] != b"\x7fELF" or elf[4] != 1 or elf[5] != 1:
        raise ValueError("not a little-endian ELF32 file")
    u16 = lambda o: int.from_bytes(elf[o:o + 2], "little")
    u32 = lambda o: int.from_bytes(elf[o:o + 4], "little")
    shoff, shentsize, shnum, shstrndx = u32(0x20), u16(0x2E), u16(0x30), u16(0x32)
    hdr = lambda i: shoff + i * shentsize
    strtab = u32(hdr(shstrndx) + 0x10)
    for i in range(shnum):
        h = hdr(i)
        n = strtab + u32(h)
        if elf[n:elf.index(b"\0", n)].decode() == name:
            return elf[u32(h + 0x10):u32(h + 0x10) + u32(h + 0x14)]
    return None


def map_sections(lines):
    """(start, size, object) of every input section placed in the image, from a GNU ld map."""
    out = []
    placed = False
    pending = None
    for line in lines:
        line = line.rstrip("\n")
        if line.startswith("Linker script and memory map"):
            placed = True
            continue
        if not placed:
            continue
        m = MAP_ONE_RE.match(line)
        if m:
            start, size, obj = int(m.group(2), 16), int(m.group(3), 16), m.group(4)
            pending = None
        elif pending:
            m = MAP_REST_RE.match(line)
            pending = None
            if not m:
                continue
            start, size, obj = int(m.group(1), 16), int(m.group(2), 16), m.group(3)
        else:
            m = MAP_NAME_RE.match(line)
            if m and m.group(1).startswith("."):
                pending = m.group(1)
            continue
        if size and start and (obj.endswith(".o") or ".a(" in obj):
            out.append((start, size, obj))
    out.sort()
    return out


def hilo_insns(lines):
    """(address, function, mnemonic) of every HI/LO instruction in objdump -d output."""
    out = []
    fn = "?"
    for line in lines:
        m = FUNC_RE.match(line.rstrip("\n"))
        if m:
            fn = m.group(2)
            continue
        m = INSN_RE.match(line)
        if m and is_hilo(m.group(2)):
            out.append((int(m.group(1), 16), fn, m.group(2)))
    return out


def norm(path):
    return os.path.normpath(os.path.abspath(path))


def classify(insns, sections, allowed):
    """Split HI/LO instructions into those inside the allowed objects and the rest (address, function, mnemonic,
    object)."""
    starts = [s[0] for s in sections]
    allowed = {norm(a) for a in allowed}
    ok, bad = [], []
    for addr, fn, mn in insns:
        i = bisect.bisect_right(starts, addr) - 1
        obj = None
        if i >= 0 and addr < sections[i][0] + sections[i][1]:
            obj = sections[i][2]
        row = (addr, fn, mn, obj or "?")
        (ok if obj and norm(obj) in allowed else bad).append(row)
    return ok, bad


def check(args):
    with tempfile.TemporaryDirectory() as tmp:
        attrs_out = os.path.join(tmp, "attrs.dsp")
        copy = os.path.join(tmp, "image.elf")
        with open(args.elf, "rb") as f:
            attrs = elf_section(f.read(), ".csky.attributes")
        if not attrs:
            print("hilo check: %s has no .csky.attributes section" % args.elf)
            return 1
        open(attrs_out, "wb").write(with_dsp(attrs))
        subprocess.run([args.objcopy, "--update-section", ".csky.attributes=" + attrs_out, args.elf, copy],
                       check=True)
        dis = subprocess.run([args.objdump, "-d", copy], check=True, capture_output=True, text=True).stdout
    with open(args.map) as f:
        sections = map_sections(f)
    ok, bad = classify(hilo_insns(dis.splitlines()), sections, args.allow)
    label = "hilo check %s" % os.path.basename(args.elf)
    if bad:
        print("%s: %d HI/LO instructions outside the objects built for the unit (docs/spec/gotchas.md 13.13):"
              % (label, len(bad)))
        seen = set()
        for addr, fn, mn, obj in bad:
            if (fn, obj) not in seen:
                seen.add((fn, obj))
                print("  %08x %s in %s (%s)" % (addr, mn, fn, obj))
        return 1
    print("%s: %d HI/LO instructions, all in %d functions of the %d allowed objects"
          % (label, len(ok), len({r[1] for r in ok}), len(args.allow)))
    return 0


# ── self-test ────────────────────────────────────────────────────────────────

MAP_FIXTURE = """\
Discarded input sections

 .text.gone     0x00000000       0x10 build/t/core/a.o

Linker script and memory map

.text           0x00001000      0x200
 .text.f        0x00001000       0x40 build/t/core/a.o
 .text.a_rather_long_function_name
                0x00001040       0x40 build/t/third_party/c2fx/src/c2fx_lpc.o
                0x00001040                c2fx_lpc
 .text.g        0x00001080       0x20 /lib/libgcc.a(_muldi3.o)
"""

DIS_FIXTURE = """\
00001000 <f>:
    1000:\t6c03      \tmov      \tr0, r0
    1002:\tc4018c20 \tmult      \tr0, r0, r1
    1006:\tc4018c40 \tmulsh      \tr0, r1
00001040 <c2fx_lpc>:
    1040:\tc4018c40 \tmuls      \tr0, r1
    1044:\tc4009c21 \tmfhi      \tr1
    1048:\tc4009c80 \tmflo      \tr0
00001080 <g>:
    1080:\tc4018c50 \tmulsa      \tr2, r3
"""


def self_test():
    ok_all = True

    def expect(name, cond):
        nonlocal ok_all
        print("%s %s" % ("ok" if cond else "FAIL", name))
        ok_all &= bool(cond)

    secs = map_sections(MAP_FIXTURE.splitlines())
    expect("map: discarded sections are skipped", all(s[0] for s in secs) and len(secs) == 3)
    expect("map: a name on its own line", (0x1040, 0x40, "build/t/third_party/c2fx/src/c2fx_lpc.o") in secs)
    expect("map: an archive member", any(s[2].endswith("(_muldi3.o)") for s in secs))
    insns = hilo_insns(DIS_FIXTURE.splitlines())
    expect("disassembly: mult and mulsh are base instructions", [i[2] for i in insns] == ["muls", "mfhi", "mflo",
                                                                                          "mulsa"])
    expect("unknown DSP multiply forms count", is_hilo("mula.s32.hs") and is_hilo("vmulsha") and not is_hilo("mov"))
    ok, bad = classify(insns, secs, ["build/t/third_party/c2fx/src/c2fx_lpc.o"])
    expect("allowed object passes", len(ok) == 3 and all(r[1] == "c2fx_lpc" for r in ok))
    expect("an instruction outside fails with its object", len(bad) == 1 and bad[0][3].endswith("(_muldi3.o)"))
    ok, bad = classify(insns, secs, [])
    expect("nothing allowed: every one fails", len(bad) == 4 and not ok)
    ok, bad = classify([(0x5000, "h", "mfhi")], secs, ["build/t/core/a.o"])
    expect("an address in no section fails", len(bad) == 1 and bad[0][3] == "?")
    base = bytes.fromhex("41 21 00 00 00 63 73 6b 79 00 01 18 00 00 00 04 63 6b 38 30 33 00 05 63 6b 38 30 33 73 00"
                         "06 ce d0 02".replace(" ", ""))
    dsp = with_dsp(base)
    expect("attributes: the DSP bits set in ISA_FLAGS", dsp == base[:-3] + uleb_bytes(0x18A84E))
    expect("attributes: an -mdsp object's flags are kept", with_dsp(dsp) == dsp)
    print("hilo check self-test: %s" % ("passed" if ok_all else "FAILED"))
    return 0 if ok_all else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("elf", nargs="?", help="the linked image")
    ap.add_argument("--map", help="its link map (-Wl,-Map)")
    ap.add_argument("--allow", action="append", default=[], help="an object allowed to use HI/LO (repeat)")
    ap.add_argument("--objdump", default="csky-elf-objdump")
    ap.add_argument("--objcopy", default="csky-elf-objcopy")
    ap.add_argument("--self-test", action="store_true", help="check the parsers on a fixture")
    args = ap.parse_args()
    if args.self_test:
        return self_test()
    if not args.elf or not args.map:
        ap.error("an ELF and --map are required (or --self-test)")
    return check(args)


if __name__ == "__main__":
    sys.exit(main())
