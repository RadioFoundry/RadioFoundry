#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Build the firmware's CJK glyph table from an outline font that permits it.

The radio draws one byte a character from its fixed-cell Latin fonts (core/ui/font.h). A CJK catalog needs a second
face: a square 1-bit bitmap per ideograph, looked up by code point, with its own advance width. This tool rasterizes
the characters a catalog uses into a 16x16 cell - the height of the 8x16 Latin font, so CJK and Latin share a line -
and writes the C tables the firmware links (core/ui/cjk_font_data.c, plus cjk_font_names.c for a build without the
data flash face) plus a PNG preview.

    tools/cjkfont.py --font NotoSansSC[wght].ttf --weight 500 \
        --font-name "Noto Sans SC 2.004" \
        --copyright "2014-2021 Adobe (http://www.adobe.com/), with Reserved Font Name 'Source'" \
        --license LICENSES/OFL-1.1.txt --spdx OFL-1.1 \
        --po core/ui/lang/zh.po --chars-file tools/cjk_names_zh.txt \
        --out-c core/ui/cjk_font_data.c --out-c-names core/ui/cjk_font_names.c --out-png /tmp/cjk.png
    tools/cjkfont.py ... --text "确认 取消 信道" --out-c /tmp/cjk.c
    tools/cjkfont.py ... --gb2312-level1 --out-bin /tmp/cjkfont.bin

--out-bin writes the flash face image instead (or as well): the dense image CONFIG_CJK_FONT_FLASH reads from the
data flash (core/ui/cjk_font.h) - a 32-byte header, then one slot per code point of U+4E00..U+9FFF, 32 bytes each,
a slot the set doesn't have all zero. Build it with --gb2312-level1 to fill the 3,755 common ideographs, so a user's
Chinese channel names all draw; deliver it with TFTP cjkfont.bin (docs/spec/tftp.md 5.3). Characters outside that
block are skipped with a warning: the area is sized for the Unified Ideographs block and nothing else.

--chars-file adds characters from a UTF-8 file (one name per line, # comments ignored) to the catalog's characters.
It is for user text the catalogs do not contain, such as Chinese channel names. --out-c-names separates them into a
second table: --out-c keeps the catalog's characters alone, and --out-c-names gets the name list's characters the
catalog lacks, guarded so only a build without the data flash face compiles it (CONFIG_CJK_FONT_FLASH). A board with
the face reads channel and zone name characters there instead, and the firmware carries only the catalog's ~17 KB
instead of ~27 KB. The cell is 16x16 pixels because smaller is not readable: at 12x12 an outline font loses the
strokes of all but the simplest characters (a hand-tuned 12x12 bitmap font would do it, but none with a license that
suits this project).

A glyph is drawn at the left baseline of the font's em square, and that square - not the glyph's own ink - is what
becomes the cell. Every character of a CJK font is laid out in the em square, so this keeps a punctuation mark (, .
and 、) at the bottom left where the font puts it, and leaves an outline that reaches the edge of the square intact.

What it writes is data derived from the font, so the font's license must allow embedding bitmaps; an SIL Open Font
License font (Noto Sans SC, Source Han Sans) does, and its notice and full license text go at the top of the generated
file. Do not run this on a vendor font that forbids it.

The generated header carries the font file's SHA-256 and the version in --font-name, so a new string with a new
character is regenerated from the same font and not from memory (docs/dev/translating.md, "The CJK glyph table").
"""
import argparse
import hashlib
import os
import re
import struct
import sys
import zlib

# Pillow is only needed to render glyphs (main), not to read the tables the checks inspect. Import it where it is
# used so this module imports without Pillow installed: CI's checks job and the rfoundry OS jobs don't install it.
CELL = 16				# pixels square; the height of the 8x16 Latin font
BITS_PER_ROW = CELL
ROW_BYTES = (BITS_PER_ROW + 7) // 8
GLYPH_BYTES = CELL * ROW_BYTES

# The flash face image (--out-bin, core/ui/cjk_font.h): the Unified Ideographs block, dense, one slot per code
# point, so the radio indexes a glyph without a search. The board areas are sized for exactly this span.
BIN_MAGIC = 0x314B4A43			# "CJK1" little-endian
BIN_VERSION = 1
BIN_HEADER = 32
BIN_START = 0x4E00
BIN_COUNT = 0x9FFF - BIN_START + 1

# A full-width ideograph: a CJK font's layout box for it is its em square, which is the cell every glyph is drawn in
EM_REF = "\u56fd"			# 国


# A variable font needs its weight picked: the default instance is too thin at 12-16 px, where a stroke is one pixel
def load_font(path, size, weight, index):
    from PIL import ImageFont
    f = ImageFont.truetype(path, size, index=index)
    if weight:
        try:
            f.set_variation_by_axes([weight])
        except (OSError, ValueError):
            print("cjkfont: %s has no weight axis; using its default" % path, file=sys.stderr)
    return f


# The glyph bytes of font.h: the Latin fonts draw them (one byte each), so the CJK face does not need them
MACRO_CHARS = "\u2026\u00b7\u2192\u00b0\u2912\u2913"


# From a catalog: every character a msgstr holds that is not ASCII, which is what the Latin fonts cannot draw
def chars_from_po(path):
    with open(path, encoding="utf-8") as f:
        text = f.read()
    out = set()
    for m in re.finditer(r'^msgstr "((?:[^"\\]|\\.)*)"$', text, re.M):
        s = m.group(1).replace('\\"', '"').replace("\\n", "\n").replace("\\\\", "\\")
        out.update(ch for ch in s if ord(ch) > 0x7E and ch not in MACRO_CHARS)
    return out


# From a reviewed name list: every character outside ASCII and the Latin font's macro characters. Lines starting with
# # are comments, so a list can explain where its names came from.
def chars_from_file(path):
    out = set()
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            out.update(ch for ch in line if ord(ch) > 0x7E and ch not in MACRO_CHARS)
    return out


def gb2312_level1():
    """The 3755 common ideographs (GB2312 level 1, rows 16-55): what a user's Chinese channel names are drawn from."""
    chars = set()
    for hb in range(0xB0, 0xD8):
        for lb in range(0xA1, 0xFF):
            if hb == 0xD7 and lb > 0xF9:
                break
            try:
                chars.add(bytes([hb, lb]).decode("gb2312"))
            except UnicodeDecodeError:
                pass
    return chars


def codepoint_ok(cp):
    # The BMP only: a catalog's UTF-8 never carries a surrogate, and every CJK block is below U+10000
    return 0 < cp <= 0xFFFF and not 0xD800 <= cp <= 0xDFFF


def em_box(font, size):
    """The em square on the drawing canvas in pixels, relative to the left baseline every glyph is drawn at."""
    x0, y0, x1, y1 = font.getbbox(EM_REF, anchor="ls")
    side = max(x1 - x0, y1 - y0, size)
    cx, cy = (x0 + x1) / 2.0, (y0 + y1) / 2.0
    left, top = round(cx - side / 2.0), round(cy - side / 2.0)
    return left, top, left + side, top + side


def rasterize(font, ch, window, threshold):
    """One character as a CELL x CELL 1-bit image, drawn on the font's em square and shrunk to the cell."""
    from PIL import Image, ImageDraw
    x0, y0, x1, y1 = window
    side = x1 - x0
    pad = side				# room around the square for an outline that reaches past it
    im = Image.new("L", (2 * pad + side, 2 * pad + side), 0)
    ImageDraw.Draw(im).text((pad, pad), ch, font=font, fill=255, anchor="ls")
    ink = im.crop((pad + x0, pad + y0, pad + x1, pad + y1))
    cell = ink.resize((CELL, CELL), Image.LANCZOS)
    return cell.point(lambda v: 255 if v >= threshold else 0)


def to_rows(cell):
    rows = []
    for y in range(CELL):
        row = bytearray(ROW_BYTES)
        for x in range(CELL):
            if cell.getpixel((x, y)):
                row[x >> 3] |= 0x80 >> (x & 7)
        rows.append(bytes(row))
    return rows


def c_bytes(ch):
    """The character's UTF-8 bytes, as the comment that marks its glyph in the generated table."""
    return "".join("\\x%02X" % b for b in ch.encode("utf-8"))


def write_preview(glyphs, path, zoom=3, gap=3):
    from PIL import Image, ImageDraw
    cols = 16
    step = CELL * zoom + gap
    nrows = (len(glyphs) + cols - 1) // cols
    sheet = Image.new("L", (cols * step + gap, nrows * step + gap), 0)
    d = ImageDraw.Draw(sheet)
    for i, rows in enumerate(glyphs):
        x0 = gap + (i % cols) * step
        y0 = gap + (i // cols) * step
        for y, row in enumerate(rows):
            for x in range(CELL):
                if row[x >> 3] & (0x80 >> (x & 7)):
                    d.rectangle([x0 + x * zoom, y0 + y * zoom, x0 + x * zoom + zoom - 1,
                                 y0 + y * zoom + zoom - 1], fill=255)
    sheet.save(path)


def license_lines(path):
    """The font's license text, without a copyright line of its own: --copyright names the holder of this data."""
    with open(path, encoding="utf-8") as f:
        lines = f.read().strip().splitlines()
    while lines and (lines[0].startswith("Copyright") or not lines[0].strip()):
        lines.pop(0)
    return lines


def write_bin(glyphs, path):
    """The flash face image: the 32-byte header (cjk_font_flash_hdr_t, little-endian), then one slot per code point."""
    slots = [b"\x00" * GLYPH_BYTES] * BIN_COUNT
    skipped = 0
    for cp, _, rows in glyphs:
        if cp < BIN_START or cp >= BIN_START + BIN_COUNT:
            skipped += 1
            continue
        slots[cp - BIN_START] = b"".join(rows)
    if skipped:
        print("cjkfont: %d glyph(s) outside U+4E00-U+9FFF are not in the flash image" % skipped, file=sys.stderr)
    body = b"".join(slots)
    hdr = struct.pack("<IHHHHII", BIN_MAGIC, BIN_START, BIN_COUNT, GLYPH_BYTES, BIN_VERSION,
                      zlib.crc32(body) & 0xFFFFFFFF, 0)
    with open(path, "wb") as f:
        f.write(hdr + b"\x00" * (BIN_HEADER - len(hdr)) + body)
    filled = sum(1 for s in slots if s != b"\x00" * GLYPH_BYTES)
    print("cjkfont: flash image %s: U+%04X..U+%04X, %d slots (%d with a glyph), %d bytes"
          % (path, BIN_START, BIN_START + BIN_COUNT - 1, BIN_COUNT, filled, BIN_HEADER + len(body)))


def write_c(glyphs, path, args, guard, prefix):
    """A C table of glyphs: the font's notice and license, then the code points, the bitmaps and the count."""
    name = args.font_name or os.path.basename(args.font)
    with open(args.font, "rb") as f:
        sha = hashlib.sha256(f.read()).hexdigest()
    license_text = license_lines(args.license)

    with open(path, "w", encoding="utf-8", newline="\n") as f:
        # REUSE-IgnoreStart: a header written into the generated file, not this file's
        f.write("// SPDX-License-Identifier: %s\n" % args.spdx)
        # REUSE-IgnoreEnd
        f.write("// SPDX-FileCopyrightText: %s\n" % args.copyright)
        f.write("//\n")
        f.write("// Generated by tools/cjkfont.py from %s; do not edit.\n" % name)
        f.write("// The font file's SHA-256: %s\n" % sha)
        f.write("//\n")
        f.write("// The font's license covers this data: it is a bitmap of its glyphs, not part of RadioFoundry's\n")
        f.write("// MIT-licensed code. Regenerate it, never hand-edit it (docs/dev/translating.md).\n")
        f.write("// %d glyphs of %dx%d pixels, %d bytes each, sorted by code point (core/ui/cjk_font.h)\n"
                % (len(glyphs), CELL, CELL, GLYPH_BYTES))
        if prefix != "cjk_font":
            f.write("// Channel and zone name characters: a board with the data flash face (CONFIG_CJK_FONT_FLASH)\n")
            f.write("// reads them from there and does not build this table\n")
        f.write("//\n// License of the font data:\n//\n")
        f.write("//   Copyright %s\n" % args.copyright)
        for line in license_text:
            f.write(("//   %s" % line).rstrip() + "\n")
        f.write("\n")
        f.write('#include "cjk_font.h"\n\n')
        f.write("#if %s\n" % guard)
        f.write("const uint16_t %s_cp[] = {\n" % prefix)
        for i, (cp, _, _) in enumerate(glyphs):
            f.write("\t0x%04X,%s" % (cp, "\n" if i % 8 == 7 or i == len(glyphs) - 1 else " "))
        f.write("};\n\n")
        f.write("const uint8_t %s_bits[] = {\n" % prefix)
        for cp, ch, rows in glyphs:
            f.write("\t/* U+%04X \"%s\" */\n" % (cp, c_bytes(ch)))
            for row in rows:
                f.write("\t" + ", ".join("0x%02X" % b for b in row) + ",\n")
        f.write("};\n\n")
        f.write("const uint16_t %s_count = %d;\n" % (prefix, len(glyphs)))
        f.write("#endif\n")
    print("cjkfont: %s: %d glyphs of %dx%d, %d bytes of bitmap, %d bytes of code points"
          % (path, len(glyphs), CELL, CELL, len(glyphs) * GLYPH_BYTES, len(glyphs) * 2))


def main():
    ap = argparse.ArgumentParser(description="Build the firmware's CJK glyph tables (docs/dev/translating.md)")
    ap.add_argument("--font", required=True, help="an outline font whose license allows embedding bitmaps")
    ap.add_argument("--font-index", type=int, default=0, help="a face inside a .ttc (default 0)")
    ap.add_argument("--weight", type=int, default=500, help="the variable font's weight axis (0: its default)")
    ap.add_argument("--supersample", type=int, default=2, help="render this much larger, then shrink (default 2)")
    ap.add_argument("--threshold", type=int, default=100, help="coverage that counts as ink, 0-255 (default 100)")
    ap.add_argument("--po", help="take the characters from a gettext catalog's msgstr lines")
    ap.add_argument("--text", help="take the characters from this text instead")
    ap.add_argument("--chars-file", help="also take the characters from a UTF-8 name list (# comments ignored)")
    ap.add_argument("--gb2312-level1", action="store_true",
                    help="also the 3755 common ideographs (GB2312 level 1), so Chinese channel names draw")
    ap.add_argument("--font-name", default="", help="the font and its version, for the generated file's notice")
    ap.add_argument("--copyright", help="the font's copyright line (SPDX-FileCopyrightText; --out-c needs it)")
    ap.add_argument("--license", help="the font's license text, carried in the generated C file (--out-c needs it)")
    ap.add_argument("--spdx", help="the font data's SPDX license identifier, e.g. OFL-1.1 (--out-c needs it)")
    ap.add_argument("--out-c", help="the C file to write (the built-in table)")
    ap.add_argument("--out-c-names", metavar="PATH",
                    help="a second C table with the --chars-file characters the catalog lacks, built only without the "
                         "data flash face (CONFIG_CJK_FONT_FLASH)")
    ap.add_argument("--out-bin", help="the flash face image to write (CONFIG_CJK_FONT_FLASH, core/ui/cjk_font.h)")
    ap.add_argument("--out-png", help="a preview image to write")
    args = ap.parse_args()

    if not args.out_c and not args.out_c_names and not args.out_bin:
        ap.error("give --out-c, --out-c-names or --out-bin")
    if args.out_c or args.out_c_names:
        # A C file carries the font's notice and license; the flash image carries neither
        for a in ("copyright", "license", "spdx"):
            if not getattr(args, a):
                ap.error("a C table needs --%s" % a)
    if args.out_c and not args.po and not args.text:
        ap.error("--out-c takes the catalog's characters: give --po or --text")
    if args.out_c_names and not args.chars_file:
        ap.error("--out-c-names takes its characters from --chars-file")
    if args.out_c_names and not (args.po or args.text):
        ap.error("--out-c-names splits the catalog's characters from --chars-file: give --po or --text")
    if not (args.po or args.text or args.chars_file or args.gb2312_level1):
        ap.error("give --po, --text, --chars-file or --gb2312-level1")
    base = chars_from_po(args.po) if args.po else set(args.text or "")
    extra = chars_from_file(args.chars_file) if args.chars_file else set()
    if args.out_c_names:
        # The names a board without the face still needs, minus the catalog's own: the catalog table stays small
        catalog_chars = set(base)
        names_chars = set(extra) - catalog_chars
        chars = base | extra
    else:
        catalog_chars = base | extra
        names_chars = set()
        chars = set(catalog_chars)
    if args.gb2312_level1:
        chars |= gb2312_level1()
        if not args.out_c_names:
            catalog_chars |= gb2312_level1()
    chars = sorted(ch for ch in chars if codepoint_ok(ord(ch)) and not ch.isspace())
    if not chars:
        ap.error("no characters to build")

    font = load_font(args.font, CELL * args.supersample, args.weight, args.font_index)
    window = em_box(font, CELL * args.supersample)
    glyphs, missing = [], []
    for ch in chars:
        rows = to_rows(rasterize(font, ch, window, args.threshold))
        if not any(any(row) for row in rows):
            missing.append(ch)
            continue
        glyphs.append((ord(ch), ch, rows))
    if missing:
        print("cjkfont: %d character(s) the font does not draw: %s" % (len(missing), "".join(missing)), file=sys.stderr)
    if not glyphs:
        ap.error("every character came out blank")

    if args.out_png:
        write_preview([rows for _, _, rows in glyphs], args.out_png)
    if args.out_bin:
        write_bin(glyphs, args.out_bin)

    if args.out_c or args.out_c_names:
        if args.out_c_names:
            catalog_cps = set(ord(ch) for ch in catalog_chars)
            names_cps = set(ord(ch) for ch in names_chars)
        if args.out_c:
            picked = [g for g in glyphs if args.out_c_names is None or g[0] in catalog_cps]
            write_c(picked, args.out_c, args, "CONFIG_LANG_ZH", "cjk_font")
        if args.out_c_names:
            picked = [g for g in glyphs if g[0] in names_cps]
            if not picked:
                ap.error("--out-c-names: the name list adds no character the catalog lacks")
            write_c(picked, args.out_c_names, args, "CONFIG_CJK_GLYPHS && !CONFIG_CJK_FONT_FLASH",
                    "cjk_font_names")


if __name__ == "__main__":
    main()
