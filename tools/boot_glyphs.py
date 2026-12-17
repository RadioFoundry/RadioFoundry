#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# The BL2's screens' icons (boot/boot_gfx.h BOOT_SCREEN_*), drawn here as text, a character a pixel, and its
# font. Writes boot/boot_glyphs.inc: each icon as a run-length image (its colors, then runs of one color across the
# rows, boot_gfx.c); the radio's 5x8 font (core/ui/fonts/spleen_5x8.inc) for ASCII 0x20-0x7E, the text a host sends,
# repacked a byte a column (bit 0 the top row), no index: half the size, for the stage's sector.
#   tools/boot_glyphs.py            write boot/boot_glyphs.inc
#   tools/boot_glyphs.py --check    fail when the file differs from what this script writes (ci.sh)
#   tools/boot_glyphs.py --png F [WxH]    a preview of every screen as the stage draws it (160x128 unless given)
import os
import re
import sys

W, H = 48, 32
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
OUT = os.path.join(ROOT, "boot", "boot_glyphs.inc")
FONT = os.path.join(ROOT, "core", "ui", "fonts", "spleen_5x8.inc")

# The colors the icons are drawn in, by the character that stands for each ('.' is black). The palette is the
# project's: the logo's cream radio with its amber screen and dark brown, its orange and dark orange, and a few more
COLORS = {
	".": (0, 0, 0), "c": (255, 243, 220), "a": (255, 179, 71), "b": (59, 23, 9), "o": (242, 96, 31),
	"d": (203, 74, 24), "p": (255, 217, 168), "y": (255, 230, 90), "g": (150, 150, 160), "r": (255, 72, 72),
	"e": (110, 230, 110),
}
RUN_MAX = 32		# a run's length fits 5 bits (1-32)
PALETTE_MAX = 8		# an icon's colors fit 3 bits

# In BOOT_SCREEN_* order, from 1. Each: its rows, a character a pixel (COLORS)
GLYPHS = [
	("no_app", (
		".....................................gggggggg...",
		".....................................gggggggg...",
		"....cc...............................gg....gg...",
		"....cc...............................gg....gg...",
		"....cc...............................gggggggg...",
		"....cc...............................gggggggg...",
		"....cc...............................gggggggg...",
		"....cc..............................oooooooooo..",
		"....cc.....cc......................oooooooooooo.",
		"....cc.....cc......................oooooooooooo.",
		"..cccccccccccc.....................oooooooooooo.",
		".cccccccccccccc....................oooooooooooo.",
		"ccbbbbbbbbbbbbcc...................oooooooooooo.",
		"ccbaaaaaaaaaabcc...................oooooooooooo.",
		"ccbababaabababcc...................oooooooooooo.",
		"ccbaabaaaabaabcc...................oooooooooooo.",
		"ccbababaabababcc..............c....oooooooooooo.",
		"ccbaaaaaaaaaabcc..............cc...oooooooooooo.",
		"ccbaaabbbbaaabcc..............ccc..oooooooooooo.",
		"ccbbbbbbbbbbbbcc...cc..cc..cc.cccc..oooooooooo..",
		"cccccccccccccccc...cc..cc..cc.cccc.....oooo.....",
		"cccccccccccccccc..............ccc......oooo.....",
		"cccbbbbbbbbbbccc..............cc.......oooo.....",
		"cccccccccccccccc..............c........oooo.....",
		"cccbbbbbbbbbbccc.......................oooo.....",
		"cccccccccccccccc.......................oooo.....",
		"cccbbbbbbbbbbccc.......................oooo.....",
		"cccccccccccccccc.......................oooo.....",
		"cccccccbbccccccc.......................oooo.....",
		"cccccccbbccccccc.......................oooo.....",
		".cccccccccccccc........................oooo.....",
		"..cccccccccccc.........................oooo.....",
	)),
	("battery_empty", (
		"................................................",
		"................................................",
		"....cc.............................p............",
		"....cc............................p.............",
		"....cc...........................p.....p........",
		"....cc................................p.........",
		"....cc...............................p..........",
		"....cc..........................................",
		"....cc.....cc...................................",
		"....cc.....cc...................................",
		"..cccccccccccc.......cccccccccccccccccccccccc...",
		".cccccccccccccc.....cccccccccccccccccccccccccc..",
		"ccbbbbbbbbbbbbcc....cc......................cc..",
		"ccbaaaaaaaaaabcc....cc.rrr..................cc..",
		"ccbaaaaaaaaaabcc....cc.rrr..................cccc",
		"ccbabbbaabbbabcc....cc.rrr..................cccc",
		"ccbaaaaaaaaaabcc....cc.rrr..................cccc",
		"ccbaaaabbaaaabcc....cc.rrr..................cccc",
		"ccbaaabaabaaabcc....cc.rrr..................cccc",
		"ccbbbbbbbbbbbbcc....cc.rrr..................cccc",
		"cccccccccccccccc....cc.rrr..................cc..",
		"cccccccccccccccc....cc......................cc..",
		"cccbbbbbbbbbbccc....cccccccccccccccccccccccccc..",
		"cccccccccccccccc.....cccccccccccccccccccccccc...",
		"cccbbbbbbbbbbccc................................",
		"cccccccccccccccc................................",
		"cccbbbbbbbbbbccc................................",
		"cccccccccccccccc................................",
		"cccccccbbccccccc................................",
		"cccccccbbccccccc................................",
		".cccccccccccccc.................................",
		"..cccccccccccc..................................",
	)),
	("charging", (
		"................................................",
		"................................................",
		"................................................",
		"................................................",
		"................................................",
		"................................................",
		"......cccccccccccccccccccccccccccccccccc........",
		".....cccccccccccccccccccccccccccccccccccc.......",
		".....cc................................cc.......",
		".....cc................................cc.......",
		".....cc................................cc.......",
		".....cc.................yyyy...........cc.......",
		".....cc................yyyy............ccccc....",
		".....cc...............yyyy.............ccccc....",
		".....cc..............yyyy..............ccccc....",
		".....cc.............yyyyyyy............ccccc....",
		".....cc............yyyyyyy.............ccccc....",
		".....cc...............yyy..............ccccc....",
		".....cc..............yyy...............ccccc....",
		".....cc.............yyy................ccccc....",
		".....cc............yy..................cc.......",
		".....cc...........yy...................cc.......",
		".....cc................................cc.......",
		".....cc................................cc.......",
		".....cccccccccccccccccccccccccccccccccccc.......",
		"......cccccccccccccccccccccccccccccccccc........",
		"................................................",
		"................................................",
		"................................................",
		"................................................",
		"................................................",
		"................................................",
	)),
	("factory", (
		"...........ppp..ppp.............................",
		"......p..pppppppppp.............................",
		".....ppp.ppppp.ppp..............cc..............",
		"......p...ppp...................cc............y.",
		"....dddd........................cc............y.",
		"....dddd........................cc..........yyyy",
		"....dddd................y.......cc............y.",
		"....dddd........................cc............y.",
		"....dddd........................cc.....cc.......",
		"....dddd........................cc.....cc.......",
		"....ddddd.......d.......d.....cccccccccccc......",
		"....ddddd......dd......dd....cccccccccccccc.....",
		"....ddddd....dddd....dddd...ccbbbbbbbbbbbbcc....",
		"....ddddd...ddddd...ddddd...ccbaaaaaaaaaabcc....",
		"...dddddd..dddddd..dddddd...ccbaabaaaabaabcc....",
		".dddddddddddddddddddddddd...ccbababaabababcc....",
		"ddddddddddddddddddddddddd...ccbaaaaaaaaaabcc....",
		"ddddddddddddddddddddddddd...ccbaaabbbbaaabcc....",
		"ddddddddddddddddddddddddd...ccbaaaaaaaaaabcc....",
		"ddddddddddddddddddddddddd...ccbbbbbbbbbbbbcc....",
		"dddyyyydddyyyyddddddddddd...cccccccccccccccc....",
		"dddyyyydddyyyyddddddddddd...cccccccccccccccc....",
		"dddyyyydddyyyyddd.......d...cccbbbbbbbbbbccc....",
		"dddyyyydddyyyyddd.......d...cccccccccccccccc....",
		"ddddddddddddddddd.......d...cccbbbbbbbbbbccc....",
		"ddddddddddddddddd.......d...cccccccccccccccc....",
		"ddddddddddddddddd.......d...cccbbbbbbbbbbccc....",
		"ddddddddddddddddd.......d...cccccccccccccccc....",
		"ddddddddddddddddd.......d...cccccccbbccccccc....",
		"ddddddddddddddddd.......d...cccccccbbccccccc....",
		"ddddddddddddddddd.......d....cccccccccccccc.....",
		"ddddddddddddddddd.gggggggggggggggggggggggggggggg",
	)),
]


def check():
	for name, rows in GLYPHS:
		if len(rows) != H or any(len(r) != W or set(r) - set(COLORS) for r in rows):
			sys.exit("%s: %d rows of %d characters from COLORS" % (name, H, W))


def rgb565(c):
	return (c[0] >> 3) << 11 | (c[1] >> 2) << 5 | c[2] >> 3


def image(rows):
	"""boot_gfx.h's run-length image: the color count, the colors (RGB565, little endian), width, height, then a byte a
	run, the color's index in its top 3 bits and the length less one below, read across the rows"""
	order = sorted(set("".join(rows)), key=lambda ch: (ch != ".", list(COLORS).index(ch)))
	if len(order) > PALETTE_MAX:
		sys.exit("an icon with %d colors: at most %d" % (len(order), PALETTE_MAX))
	out = [len(order)]
	for ch in order:
		v = rgb565(COLORS[ch])
		out += [v & 0xFF, v >> 8]
	out += [W, H]
	px, i = "".join(rows), 0
	while i < len(px):
		n = 1
		while i + n < len(px) and px[i + n] == px[i] and n < RUN_MAX:
			n += 1
		out.append(order.index(px[i]) << 5 | (n - 1))
		i += n
	return out


def font_cols():
	text = open(FONT).read()
	body = lambda name: re.search(r"%s\[\] = \{(.*?)\};" % name, text, re.S).group(1)
	strip = lambda b: re.sub(r"//[^\n]*", "", b)
	bits = [int(v, 16) for v in re.findall(r"0x([0-9A-Fa-f]+)", strip(body("spleen_5x8_bits")))]
	index = [int(v) for v in re.findall(r"\d+", strip(body("spleen_5x8_index")))]
	out = []
	for c in range(95):
		g = index[c]
		top, rows = bits[g], bits[g + 1]
		cols = [0] * 5
		for r in range(rows):
			b = bits[g + 2 + r]
			for x in range(5):
				if b & (0x80 >> x):
					cols[x] |= 1 << (top + r)
		out.append(cols)
	return out


# The icons a board without a battery leaves out
BATTERY_GLYPHS = ("battery_empty", "charging")


def render():
	s = ["// SPDX-License-Identifier: MIT\n// Copyright (c) 2026 The RadioFoundry Authors\n",
	     "// Generated by tools/boot_glyphs.py from the icons drawn there. Do not edit.\n\n",
	     "// The icons, BOOT_SCREEN_* from 1, as run-length images (boot_gfx.c), back to back\n",
	     "// The battery's icons only with BOOT_BATTERY (a board without a battery: board.mk BOOT_NO_BATTERY)\n",
	     "static const uint8_t boot_glyphs[] = {\n"]
	for name, rows in GLYPHS:
		b = image(rows)
		if name in BATTERY_GLYPHS:
			s.append("#if BOOT_BATTERY\n")
		s.append("\t// %s\n" % name)
		for i in range(0, len(b), 16):
			s.append("\t" + ",".join("0x%02X" % v for v in b[i:i + 16]) + ",\n")
		if name in BATTERY_GLYPHS:
			s.append("#endif\n")
	s.append("};\n\n// Where each starts in boot_glyphs, and the end; a left-out icon is empty\n")
	for cond, battery in (("#if BOOT_BATTERY", True), ("#else", False)):
		at, n = [], 0
		for name, rows in GLYPHS:
			at.append(n)
			n += len(image(rows)) if battery or name not in BATTERY_GLYPHS else 0
		at.append(n)
		s.append("%s\nstatic const uint16_t boot_glyph_at[] = { %s };\n" % (cond, ", ".join(str(v) for v in at)))
	s.append("#endif\n\n")
	s.append("// ASCII 0x20-0x7E from the radio's 5x8 font (spleen 5x8, BSD-2-Clause, Frederic Cambus: core/ui/fonts)\n")
	s.append("#define BOOT_FONT_W\t5\n#define BOOT_FONT_H\t8\n")
	s.append("static const uint8_t boot_font[95][BOOT_FONT_W] = {\n")
	cols = font_cols()
	for i in range(0, 95, 8):
		s.append("\t" + " ".join("{%s}," % ",".join("0x%02X" % v for v in c) for c in cols[i:i + 8]) + "\n")
	s.append("};\n")
	return "".join(s)


# The preview's screens: an icon, the lines on it (the stage's or a host's TEXT) and the bar's percent (None: hidden)
PREVIEW = [
	("no_app", (), None),
	("battery_empty", (), None),
	("charging", ("Charging 62%",), 62),
	("factory", ("Updating",), 50),
	("factory", ("Restoring",), 30),
	("factory", ("Waiting for PC",), None),
	("factory", ("Update failed", "Sector 12 of 64"), None),
]


def png(path, pw=160, ph=128):
	"""PREVIEW on a pw x ph panel in boot_gfx.c's layout, side by side, a small panel at twice the size"""
	from PIL import Image
	s = max(1, min(pw // (W + 8), ph // 60))	# boot_gfx.c layout(): the icon's scale, then the text's
	t = max(1, s - 1)
	while t > 1 and H * s + 43 * t > ph:
		t -= 1
	line_y, line_h, bar_h, margin = H * s + 6 * t, 10 * t, 11 * t, 16 * t
	bar_y = line_y + 2 * line_h + 6 * t
	top = (ph - (bar_y + bar_h)) // 2
	cols = font_cols()
	names = [g for g, _ in GLYPHS]
	scr = Image.new("RGB", (len(PREVIEW) * (pw + 4), ph), (40, 40, 40))
	for i, (icon, lines, pct) in enumerate(PREVIEW):
		x0 = i * (pw + 4)
		scr.paste((0, 0, 0), (x0, 0, x0 + pw, ph))
		b = image(GLYPHS[names.index(icon)][1])
		n = b[0]
		pal = [b[1 + 2 * k] | b[2 + 2 * k] << 8 for k in range(n)]
		px = []
		for r in b[3 + 2 * n:]:
			v = pal[r >> 5]
			px += [((v >> 11) << 3, ((v >> 5) & 63) << 2, (v & 31) << 3)] * ((r & 31) + 1)
		ix, iy = x0 + (pw - s * W) // 2, top
		for k, c in enumerate(px):
			x, y = k % W, k // W
			scr.paste(c, (ix + s * x, iy + s * y, ix + s * x + s, iy + s * y + s))
		for li, line in enumerate(lines):
			u = max([k for k in range(1, t + 1) if 5 * k * len(line) <= pw] or [1])
			tx, ty = x0 + (pw - 5 * u * len(line)) // 2, top + line_y + li * line_h
			for j, ch in enumerate(line):
				for cx, col in enumerate(cols[ord(ch) - 0x20]):
					for fy in range(8):
						if col >> fy & 1:
							scr.paste((255, 255, 255), (tx + (5 * j + cx) * u, ty + fy * u,
												  tx + (5 * j + cx + 1) * u, ty + (fy + 1) * u))
		if pct is not None:
			bx, by, bw = x0 + margin, top + bar_y, pw - 2 * margin
			scr.paste((255, 255, 255), (bx, by, bx + bw, by + bar_h))
			scr.paste((0, 0, 0), (bx + t, by + t, bx + bw - t, by + bar_h - t))
			scr.paste((0, 252, 0), (bx + 2 * t, by + 2 * t, bx + 2 * t + (bw - 4 * t) * pct // 100, by + bar_h - 2 * t))
	if pw <= 160:
		scr = scr.resize((scr.width * 2, scr.height * 2), Image.NEAREST)
	scr.save(path)


def main():
	check()
	text = render()
	if "--png" in sys.argv:
		at = sys.argv.index("--png")
		size = sys.argv[at + 2] if len(sys.argv) > at + 2 else "160x128"
		png(sys.argv[at + 1], *(int(v) for v in size.split("x")))
	elif "--check" in sys.argv:
		if not os.path.exists(OUT) or open(OUT).read() != text:
			sys.exit("boot/boot_glyphs.inc is out of date: tools/boot_glyphs.py")
	else:
		open(OUT, "w").write(text)


if __name__ == "__main__":
	main()
