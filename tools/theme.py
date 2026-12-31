#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Fit a theme to a build's display sizes and write it as a pack (docs/spec/theme.md 6).

    tools/theme.py --theme themes/default/theme.toml --board boards/dm1701 --out build/dm1701/gen [--cfg FONT_XL=1 ...]
    tools/theme.py --theme themes/default/theme.toml --sim tests/host/sim/ui_sim.c --out tests/host/build/gen

Writes theme_cfg.h (the registry's numbers as C names) and theme_pack.c (the pack as a const byte array), each only when
its text changed, so an unchanged theme rebuilds nothing. Fitting is arithmetic on character cells: fonts are
monospace, so a text's width is its length times the cell width, and nothing is rendered.
"""
import argparse
import os
import re
import struct
import sys
import tomllib
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
REGISTRY = os.path.join(ROOT, "core", "ui", "theme", "registry.toml")
FORMAT = 1

# Font cells by number (theme.c ui_cell_font): (width, height)
CELLS = {0: (5, 8), 1: (6, 12), 2: (8, 16), 3: (12, 24), 4: (16, 32), 5: (9, 18)}
CELL_NAMES = {"5x8": 0, "6x12": 1, "8x16": 2, "12x24": 3, "9x18": 5}
K = dict(stack=0, row=1, one_of=2, text=3, rule=4, meter=5, bar=6, list=7)
OVERFLOW = dict(fit=0, drop=2, wrap=3)
GAPS = ["none", "tx", "lead", "s", "m", "l", "cell", "half"]
ALIGN = dict(start=0, center=1, end=2)
CONTAINERS = ("stack", "row", "one_of")
# The states a fit one-of is measured in: idle, a call heard, a call sent (run-time conditions true in each)
STATES = [set(), {"rx_call", "gauge"}, {"tx", "tx_call", "gauge"}]


def fail(msg):
	sys.exit(f"theme.py: {msg}")


class Panel:
	"""One table's display: the safe area's size, mono or color, and the text scale: a wide language's (its small text
	16 px) or the larger text setting's (9x18 for lists and labels on the 240 px class)."""

	def __init__(self, name, w, h, mono, wide, bigfont, cfg):
		self.name, self.w, self.h, self.mono, self.wide, self.bigfont = name, w, h, mono, wide, bigfont
		xl = cfg.get("FONT_XL", "1") != "0"
		largest = 4 if xl else 3
		# The theme's display class (its [[ui]]): the fonts of lists, titles, dialogs, the strip and hints, and Home's
		# roles from them (#1424's: the talk line large on the 240 px class)
		cls = next((c for c in cfg["ui"] if w >= c["min"][0] and h >= c["min"][1]), None)
		if cls is None:
			fail(f"{name}: no [[ui]] class for {w}x{h}")
		font = lambda k: largest if cls[k] == "largest" else CELL_NAMES[cls[k]]
		big = w >= 220 and h >= 200
		tiny, small, medium, large = font("tiny"), font("small"), font("title"), font("big")
		if bigfont and "larger" in cls:
			tiny, small = CELL_NAMES[cls["larger"]["tiny"]], CELL_NAMES[cls["larger"]["small"]]
		if wide and CELLS[small][1] < 16 and w >= 150:
			small = 2	# a CJK character is 16 px tall
		if wide and CELLS[small][1] >= 16 > CELLS[tiny][1]:
			tiny = small
		gap = cls["row_gap"]
		gap = gap if isinstance(gap, int) else next((g for least, g in gap if h >= least), 0)
		self.ui = [tiny, medium, large, gap]	# the rest of the UI's: tiny, title and big fonts, the list row gap
		self.strip_h = CELLS[small][1] + 1
		self.hint_y = h - CELLS[small][1]
		# how far a two-knob radio's volume bars (two rows of the 5x8 font at the foot, ui_draw_volume_bar) reach
		# above the hint row: a rule "vol" keeps a screen's text clear of them. Boards with the second knob only, and
		# every color display in the simulator, which tries them all (no mono radio has two knobs)
		self.vol = max(0, self.hint_y - (h - 2 * (CELLS[0][1] + 1))) if cfg.get("VOLUME_B", "1") == "1" and not mono else 0
		detail = medium if self.hint_y - self.strip_h >= 8 * CELLS[medium][1] else small
		talk = large if big else medium
		self.roles = [largest, large, medium, detail, small, talk, small, small]
		self.lead = 2 if h >= 240 or (h >= 150 and h > w) else 1 if h >= 176 else 0
		s = 6 if h >= 300 else 4 if h >= 240 else 3 if h >= 150 and h > w else 1 if h >= 100 else 0
		self.s = s
		self.shrink_to_width()
		self.gauge = self.gauge_of(self.roles)
		detail = self.roles[3]
		self.gaps = [0, 0, self.lead, s, 2 * s, 3 * s, CELLS[detail][0], CELLS[self.roles[4]][0] // 2]
		self.section0 = 0 if mono or h < 150 else 2	# the least gap between sections
		# Home's flags, set by Fitter.settle from the theme's own measure
		self.zone = self.act = True
		self.picks = {}	# each fit one-of's chosen form on Home, by its condition (the host tests')

	def gauge_of(self, roles):
		"""The gauge rows' role (theme role "gauge"): detail where the time line, "0:12 of 3:00 ", leaves the bar half
		the width, else small"""
		return 3 if self.w - 13 * CELLS[roles[3]][0] >= self.w // 2 else 4

	# Worst-case text by role, in characters: the name line (a callsign or a typical name at the large role, a
	# longer one a step down at a time), a talk line to its split after the number ("> TG 16776415"), "No calls
	# heard yet" in the details role
	CHARS = {1: 8, 2: 12, 3: 18, 4: 21}

	def shrink_to_width(self):
		"""A role the display class makes too wide for its text steps down first, and none stays taller than the one
		above it; medium stays below large where the display has the height for both"""
		down = {4: 3, 3: 2, 2: 1, 1: 0, 5: 1}
		for r in (1, 2, 3):
			while self.CHARS[r] * CELLS[self.roles[r]][0] > self.w and CELLS[self.roles[r]][1] > CELLS[self.roles[4]][1]:
				self.roles[r] = down[self.roles[r]]
			while r > 1 and (CELLS[self.roles[r]][1] > CELLS[self.roles[r - 1]][1] or
					(r == 2 and self.h >= 100 and CELLS[self.roles[2]][1] >= CELLS[self.roles[1]][1])):
				self.roles[r] = down[self.roles[r]]
		self.roles[5] = self.roles[2]
		self.base = list(self.roles)

	def set_roles(self, roles):
		self.roles = roles
		self.roles[5] = self.roles[2]
		self.gaps[6], self.gaps[7] = CELLS[self.roles[3]][0], CELLS[self.roles[4]][0] // 2

	def cell(self, role):
		return CELLS[self.roles[min(role, 7)]]

	def flags(self):
		return {"mono": self.mono, "color": not self.mono, "short": self.h < 150, "tall": self.h >= 150, "portrait": self.h > self.w,
			"big": self.w >= 220 and self.h >= 200, "narrow": self.w < 150, "zone": self.zone, "zone_num": self.zone and not self.w < 150,
			"act": self.act}


def shortest(text):
	"""A sample's shortest form: each alternates group (TEXT_ALT_OPEN ... TEXT_ALT_CLOSE, core/ui/font.h) at its
	shortest alternative, as gfx_text_fit would draw it where the room is tight"""
	return re.sub("\x1d([^\x1e]*)\x1e", lambda m: min(m.group(1).split("\x1f"), key=len), text)


def wrap_lines(text, chars):
	"""Greedy word wrap by character count, as ui_wrap_line does: the line count."""
	if not text:
		return 0
	n, line = 1, 0
	for word in text.split(" "):
		if line == 0:
			line = len(word)
		elif line + 1 + len(word) <= chars:
			line += 1 + len(word)
		else:
			n += 1
			line = len(word)
	return n


def pack(rec):
	"""A record as stored (theme.c unpack): its first byte, a mask of which of the other seven are not 0, then those"""
	m = sum(1 << (j - 1) for j in range(1, 8) if rec[j])
	return bytes([rec[0], m]) + bytes(x for x in rec[1:] if x)


class Fitter:
	def __init__(self, reg, theme, panel):
		self.reg, self.theme, self.p = reg, theme, panel
		self.fields = reg["field"]

	def cond(self, s):
		"""A run-time condition: a predicate's bit + 1, | 0x80 negated."""
		if not s:
			return 0
		neg = s.startswith("!")
		name = s.lstrip("!")
		if name not in self.reg["pred"]:
			fail(f"unknown predicate {name}")
		return (self.reg["pred"][name] + 1) | (0x80 if neg else 0)

	def panel_ok(self, item):
		"""Build-time conditions: the panel's class (short, tall, mono, ...) or a flag this fit computed."""
		for key in ("panel", "panel2"):
			v = item.get(key)
			if v is None:
				continue
			neg = v.startswith("!")
			name = v.lstrip("!")
			val = self.p.flags().get(name)
			if val is None:
				fail(f"unknown panel condition {name}")
			if bool(val) == neg:
				return False
		return True

	def sample(self, item, k=1):
		if "text" in item:
			f = self.fields.get(item["text"])
			if f is None:
				fail(f"unknown field {item['text']}")
			s = f.get("samples", ["", "", ""])
			t = s[min(k, len(s) - 1)].split("\x1c")	# the break mark: a tail part has what follows it
			if len(t) > 1 and len(shortest(t[0] + " " + t[1])) * self.p.cell(self.role(item))[0] <= self.p.w:
				t = [t[0] + " " + t[1]]	# the whole fits one line: the field's first form, no tail
			return (t[1] if len(t) > 1 else "") if item.get("part") == "tail" else t[0]
		return ""

	def role(self, item):
		r = item.get("role", "small")
		# an alias the fitting decides per display: the gauge rows' cell
		return self.p.gauge if r == "gauge" else self.reg["role"][r]

	def height(self, item, k=1):
		"""An item's height in the typical case (sample k), for spreading the spare room."""
		p = self.p
		if "rule" in item:
			return 0 if item["rule"] == "section" else self.rule_h(item)
		if "list" in item:
			return p.cell(self.role(item))[1]
		if "row" in item:
			return max([p.cell(self.role(c))[1] for c in item["row"] if self.panel_ok(c)] or [0])
		if "stack" in item or "one_of" in item:
			kids = [c for c in item.get("stack", item.get("one_of", [])) if self.panel_ok(c)]
			if "one_of" in item:
				kids = kids[:1]
			else:	# of two children under opposite conditions ("tx", "!tx") only one shows
				whens = {c.get("when") for c in kids}
				kids = [c for c in kids if not (c.get("when", "").startswith("!") and c["when"][1:] in whens)]
			return sum(self.height(c, k) + p.gaps[GAPS.index(c.get("gap", "none"))] for c in kids)
		if "bar" in item:
			return item.get("height") or p.cell(self.role(item))[1] // 2 + 1
		t = self.sample(item, k)
		if not t:
			return 0
		cw, ch = p.cell(self.role(item))
		lines = 1
		if item.get("overflow") == "wrap":
			if item.get("size_first") and wrap_lines(t, p.w // cw) > 1:
				# one line a size down, else its lines at that size (the engine's first choices, theme.c text_font)
				c = p.roles[min(self.role(item), 7)]
				cw, ch = CELLS[2 if c == 5 else max(0, c - 1)]
			lines = max(1, min(item.get("lines", 1), wrap_lines(t, p.w // cw)))
		return lines * (ch + p.lead) - p.lead

	def visible(self, item, on):
		"""Whether an item shows in a state: on, the run-time conditions true in it (the rest false)."""
		if not self.panel_ok(item):
			return False
		for key in ("when", "when2"):
			w = item.get(key)
			if w and (w.lstrip("!") in on) == w.startswith("!"):
				return False
		return True

	def measure(self, items, on, k=2, wrap=False):
		"""A stack's height in a state (visible above): its lines at the worst-case text (sample k), each section
		divider at its least gap; a one-of its first child that shows."""
		p, h = self.p, 0
		kids = [c for c in items if self.visible(c, on) and not c.get("optional")]
		k0 = k
		for c in kids:
			k = 2 if c.get("worst") else k0	# a line kept for the worst case: measured at it
			gap = p.gaps[GAPS.index(c.get("gap", "none"))]
			if "one_of" in c and c.get("fit") and "_pick" not in c:	# not chosen yet: its smallest form, not a fallback
				h += gap + min([self.measure([x], on, k, wrap) for x in c["one_of"] if self.visible(x, on) and
					not x.get("fallback")] or [0])
			elif "one_of" in c:
				alts = [c["one_of"][c["_pick"]]] if c.get("fit") else c["one_of"]
				first = next((x for x in alts if self.visible(x, on)), None)
				h += gap + (self.measure([dict(first, gap=first.get("gap", "none"))], on, k, wrap) if first else 0)
			elif "stack" in c:
				h += gap + self.measure(c["stack"], on, k, wrap)
			elif "row" in c:
				h += gap + max([p.cell(self.role(x))[1] for x in c["row"] if self.visible(x, on) and
					not ({"row", "stack", "one_of", "rule"} & set(x)) and ("text" not in x or self.sample(x, k))] or [0])
			elif "rule" in c:
				h += gap + (p.section0 if c["rule"] == "section" else self.rule_h(c))
			elif c.get("overflow") == "wrap" and not wrap:	# its first line: the engine wraps where there is room
				h += gap + (p.cell(self.role(c))[1] if self.sample(c, k) else 0)
			else:
				h += gap + self.height(c, k)
		return h

	def settle(self, items, avail):
		"""Home's type sizes and flags from the theme's own measure. The name's role (TALKING's too), then the talk
		line's, steps one size up while Home with its zone row and a call line fits every state, the role's
		worst-case text the width (Panel.CHARS) and the talk line stays a size below the name; the gauge rows' text
		small meanwhile. The other roles keep the display class's sizes. Then the flags: the zone row where idle Home
		has the room, a call line above the gauge (act) where a call heard has it. Growth is given back, the talk
		line's first, while a call line doesn't fit"""
		p = self.p
		up = {0: 1, 1: 2, 2: 3, 3: 4, 5: 3}

		def fits(states, wrap=False):	# at the typical text: the engine shrinks and drops lines for the worst
			return all(self.measure(items, on, 1, wrap) <= avail for on in states)

		grown = True
		while grown:
			grown = False
			for r in (1, 2):	# only the name (and TALKING) and the talk line a size below it grow
				c = p.roles[r]
				nxt = list(p.roles)
				nxt[r] = up.get(c, c)
				if (nxt[r] == c or CELLS[nxt[r]][1] > CELLS[nxt[r - 1]][1] or p.CHARS[r] * CELLS[nxt[r]][0] > p.w or
						(r == 2 and p.h >= 100 and CELLS[nxt[2]][1] >= CELLS[nxt[1]][1])):
					continue
				old, oldg = list(p.roles), p.gauge
				p.set_roles(nxt)
				p.zone = p.act = True
				p.gauge = 4
				if fits(STATES, True):	# a call's text on its two lines
					grown = True
				else:
					p.set_roles(old)
				p.gauge = oldg
		p.gauge = p.gauge_of(p.roles)

		def flags():
			p.zone = True
			p.zone = fits(STATES[:1])
			p.act = True
			p.act = fits(STATES[1:2])

		flags()
		while not p.act:
			if p.gauge == 3:	# the gauge row's text first
				p.gauge = 4
				flags()
				continue
			r = next((r for r in (2, 3, 1) if p.roles[r] != p.base[r]), None)
			if r is None:
				break
			nxt = list(p.roles)
			nxt[r] = {4: 3, 3: 2, 2: 1, 1: 0}[nxt[r]]
			p.set_roles(nxt)
			p.gauge = p.gauge_of(p.roles)
			flags()

	def width(self, item, on):
		"""The widest visible row in an item, at its texts' shortest worst case (typical for a text that can shrink)
		and its least widths; a wrapped text and lists (which drop whole) don't count"""
		p = self.p
		if not self.visible(item, on):
			return 0
		kind = next((k for k in CONTAINERS if k in item), None)
		if kind == "row":
			w = 0
			for x in item["row"]:
				if not self.visible(x, on) or "text" not in x or x.get("overflow") == "wrap":
					continue
				t = shortest(self.sample(x, 1 if x.get("shrink") else 2))
				if not t:
					continue
				cw = p.cell(self.role(x))[0]
				m = x.get("min", 0)
				w += max(len(t), len(m) if isinstance(m, str) else m) * cw + p.gaps[GAPS.index(x.get("gap", "none"))]
			return w
		if kind:
			alts = item[kind]
			if kind == "one_of" and item.get("fit"):
				alts = [alts[item.get("_pick", 0)]]
			return max([self.width(x, on) for x in alts] or [0])
		return 0	# a line of its own wraps, shrinks or shortens to its width

	def walk_fit(self, items):
		"""The fit one-ofs this display shows, outer first"""
		for c in items:
			if not self.panel_ok(c):
				continue
			kind = next((k for k in CONTAINERS if k in c), None)
			if kind == "one_of" and c.get("fit"):
				yield c
			if kind:
				yield from self.walk_fit(c[kind])

	def choose(self, screen, avail):
		"""Each one-of marked fit takes the first of its forms that fits in every state it shows in: Home's height to
		the hint and each row's width to the display's"""
		for c in self.walk_fit(screen):
			alts = [x for x in c["one_of"] if self.panel_ok(x)]
			for i, x in enumerate(c["one_of"]):
				if not self.panel_ok(x):
					continue
				c["_pick"] = i
				# the states it shows in: of the three, and idle with its own conditions ("heard", "hwopt", ...)
				own = {w for w in (c.get("when"), c.get("when2"), x.get("when")) if w and not w.startswith("!")}
				states = [on for on in STATES + [own] if self.visible(c, on) and self.visible(x, on)]
				# the form at its worst case (a long caller's name on its two lines), the rest of Home typical; fit =
				# "typical": all at typical text on one line, the engine shrinking or wrapping a longer one where it can
				worst = c["fit"] != "typical"
				c["worst"] = worst
				ok = all(self.measure(screen, on, 1, worst) <= avail and self.width(c, on) <= self.p.w for on in states)
				del c["worst"]
				if ok:
					break
			if not alts:
				fail("a fit one_of with no form for this display")

	def resolved(self, items):
		"""The items with each fit one-of replaced by its chosen form, which takes the one-of's place, gap and
		condition"""
		out = []
		for c in items:
			kind = next((k for k in CONTAINERS if k in c), None)
			if kind == "one_of" and c.get("fit"):
				x = dict(c["one_of"][c.get("_pick", 0)])
				for key in ("gap", "side"):
					if key in c:
						x[key] = c[key]
				if "when" in c:
					x["when" if "when" not in x else "when2"] = c["when"]
				c = x
				kind = next((k for k in CONTAINERS if k in c), None)
			if kind:
				c = dict(c, **{kind: self.resolved(c[kind])})
			out.append(c)
		return out

	def rule_h(self, c):
		def one(r):
			if r == "vol":
				return self.p.vol
			if r == "spread":
				return self.spread
			return r if isinstance(r, int) else self.section if r == "section" else self.p.gaps[GAPS.index(r)]
		r = c["rule"]
		return sum(one(x) for x in r) if isinstance(r, list) else one(r)	# a list: its parts' sum

	def fit(self, screen, inset):
		"""The screen's records for this panel. inset: the pixels left free at the top and bottom of the area between
		the status strip and the hint row"""
		avail = self.p.hint_y - self.p.strip_h - 2 * inset
		self.section = self.spread = 0
		self.p.gaps[1] = 0

		def unpick(items):	# a choice made for another display
			for c in items:
				c.pop("_pick", None)
				for k in CONTAINERS:
					unpick(c.get(k, []))
		unpick(screen)
		if any(c.get("activity") for c in screen):
			self.settle(screen, avail)
		self.choose(screen, avail)
		self.p.picks.update({c["when"]: c.get("_pick", 0) for c in self.walk_fit(screen) if "when" in c})
		# "tx": the room the transmitting state leaves, up to 2 px, under TALKING
		self.p.gaps[1] = max(0, min(2, avail - self.measure(screen, STATES[2])))
		items = [c for c in self.resolved(screen) if self.panel_ok(c)]
		# "spread": the room the screen leaves idle at typical text, a wrapped text on all its lines, shared by its
		# spread rules
		def spreads(items):
			return sum(spreads(c[k]) if k in c else 0 for c in items for k in CONTAINERS) + \
				sum(1 for c in items if c.get("rule") == "spread" and self.panel_ok(c))
		n = spreads(items)
		if n:
			self.spread = max(0, avail - self.measure(items, STATES[0], 1, True)) // n
		used = sum(self.height(c) + self.p.gaps[GAPS.index(c.get("gap", "none"))] for c in items)
		rules = [c for c in items if "rule" in c]
		spare = max(0, avail - used - len(rules) * self.p.section0)
		sect = self.p.section0 + (spare // (len(rules) + 1) if rules else 0)
		sect = min(sect, self.p.h // 12) if not (self.p.mono or self.p.h < 150) else 0
		self.section = sect
		out = bytearray()
		n = self.emit(items, out)
		return bytes(out), n

	def emit(self, items, out, depth=1):
		"""Writes the items' records; returns how many (an extension record counts as one). depth: the containers
		open, the screen's own included; the interpreter has four (theme.c)"""
		items = [c for c in items if self.panel_ok(c)]
		# End children are taken from the far cursor, in the order listed (the first nearest the end): written first
		ends = [c for c in items if c.get("side") == "end"]
		starts = [c for c in items if c.get("side") != "end"]
		n = 0
		for c in ends + starts:
			if c.get("center"):
				# centered in the room left when it is drawn (theme.c): its height and the center alignment
				c = dict(c, height=self.height(c), align="center", _auto_h=True)
			n += self.record(c, out, depth)
		return n

	def lines_of(self, item):
		"""An item's height as (n, role) when it is n lines of one role, nothing else: a text on one line, a row of
		texts (its baseline role's line), a stack of such items without gaps; else None"""
		if "rule" in item or "bar" in item or "meter" in item:
			return None
		if "list" in item:
			return (1, self.role(item))
		if "row" in item:
			kids = [c for c in item["row"] if self.panel_ok(c)]
			if not kids or any(set(c) & {"row", "stack", "one_of", "rule", "bar", "meter"} for c in kids):
				return None
			return (1, self.role({"role": item["baseline"]}) if "baseline" in item else min(self.role(c) for c in kids))
		if "stack" in item or "one_of" in item:
			kids = [c for c in item.get("stack", item.get("one_of", [])) if self.panel_ok(c)]
			if "one_of" in item:
				kids = kids[:1]
			else:
				whens = {c.get("when") for c in kids}
				kids = [c for c in kids if not (c.get("when", "").startswith("!") and c["when"][1:] in whens)]
			parts = [self.lines_of(c) for c in kids]
			if not parts or None in parts or len({r for _, r in parts}) != 1 or any(c.get("gap", "none") != "none" for c in kids):
				return None
			return (sum(n for n, _ in parts), parts[0][1])
		if item.get("overflow") == "wrap" or not self.sample(item, 1):
			return None
		return (1, self.role(item))

	def h_code(self, item, px):
		"""A container's height byte (theme.md 6): n lines of a role (bit 7, n in bits 3-6, the role in bits 0-2), worked
		out from the table's own font so a text scale that only changes fonts shares the screen; else pixels"""
		r = self.lines_of(item)
		if r and 1 <= r[0] <= 15 and r[0] * self.p.cell(r[1])[1] == px:
			return 0x80 | r[0] << 3 | r[1]
		if px >= 0x80:
			fail(f"a height of {px} px: over 127 and not lines of one role")
		return px

	def record(self, c, out, depth):
		p, reg = self.p, self.reg
		kind = next((k for k in K if k in c), None)
		if kind is None:
			fail(f"item without a kind: {c}")
		b = bytearray(8)
		ext = bytearray(8)
		has_ext = False
		prio = 0
		b[0] = K[kind] | (prio << 4) | (0x40 if c.get("side") == "end" else 0) | (0x80 if c.get("fill") else 0)
		b[1] = self.cond(c.get("when"))
		if c.get("when2"):
			ext[3] = self.cond(c["when2"])
			has_ext = True
		b[4] = reg["color"][c.get("color", "line" if kind == "rule" else "fg")]	# a rule: the palette's line gray
		gap = GAPS.index(c.get("gap", "none"))
		b[5] = gap | (ALIGN[c.get("align", "start")] << 3)
		sub = b""
		nsub = 0
		if kind in ("stack", "row", "one_of"):
			kids = bytearray()
			if depth >= 4:
				fail(f"containers nested more than four deep: {c}")
			nsub = self.emit(c[kind], kids, depth + 1)
			sub = bytes(kids)
			if nsub > 255:
				fail("a container with more than 255 records")
			b[3] = nsub
			if kind == "row" or c.get("side") == "end":
				b[7] = self.h_code(c, self.height(c))	# a row, and a stack taken from the end, have a fixed height
			if kind == "row":
				# a row's color byte is its shared baseline, by default its largest role: that role + 1
				roles = [self.role(k) for k in c["row"] if self.panel_ok(k) and not ({"row", "stack", "one_of", "rule"} & set(k))]
				b[4] = (self.role({"role": c["baseline"]}) if "baseline" in c else min(roles)) + 1
			if "height" in c:
				b[7] = self.h_code(c, c["height"]) if c.get("_auto_h") else c["height"]
		elif kind == "text":
			b[2] = self.fields[c["text"]]["id"]
			ov = OVERFLOW[c.get("overflow", "fit")]
			# a medium or details line steps down a size before it is ever cut, unless it says otherwise
			role = self.role(c)
			shrink = c.get("shrink", 1 if role in (self.reg["role"]["medium"], self.reg["role"]["detail"]) else 0)
			if role + shrink > self.reg["role"]["small"]:	# at most as many steps as there are roles down to small
				fail(f"{c['text']}: shrink {shrink} from role {c.get('role', 'small')} passes small")
			b[3] = (role << 5) | (shrink << 3) | ov
			part = {"head": 1, "tail": 2}[c["part"]] if "part" in c else 0
			if c.get("lines", 1) > 1 or c.get("min") or c.get("plate") or part:
				has_ext = True
				ext[0] = c.get("lines", 1)
				m = c.get("min", 0)
				ext[1] = len(m) if isinstance(m, str) else m	# a least width in cells
				# a split text's part and its slot (0-3), which ties a tail to its head
				ext[2] = part | (4 if c.get("plate") else 0) | (c.get("slot", 0) & 3) << 3 | (32 if c.get("size_first") else 0)
		elif kind == "rule":
			b[7] = self.rule_h(c)
			# its line across the middle: always, on a color display ("color"), or (true) where it is 6 px or more on one
			line = c.get("line", True)
			b[2] = 1 if line == "always" or (line == "color" and not p.mono) or (line is True and b[7] >= 6 and not p.mono) else 0
		elif kind in ("meter", "bar"):
			b[2] = self.fields[c[kind]]["id"]
			b[3] = self.role(c) << 5
			# its height when it has a line of its own: half the role's cell, and a pixel above it
			b[7] = c["height"] if c.get("height") else p.cell(self.role(c))[1] // 2 + 1
		elif kind == "list":
			b[2] = reg["list"][c["list"]]
			b[3] = self.role(c) << 5
			b[7] = p.cell(self.role(c))[1]
		if "width" in c:
			b[6] = c["width"]
		if has_ext:
			b[5] |= 0x80
		out += pack(b)
		if has_ext:
			out += pack(ext)
		out += sub	# the subtree count covers extension records too
		return 1 + has_ext + nsub




def expand(theme):
	"""Components (docs/spec/theme.md 3.4): a piece written once and placed where a screen says { use = "name" }. The
	use's side, when and panel go onto each of the component's top-level items, its role onto every text in it; a
	component uses no other component."""
	comps = theme.get("component", {})

	def walk(items, inside):
		out = []
		for c in items:
			if "use" in c:
				if inside:
					fail(f"component {inside} uses another component")
				extra = set(c) - {"use", "side", "when", "panel", "role"}
				if extra:
					fail(f"use = {c['use']}: only side, when, panel and role go with it, not {', '.join(sorted(extra))}")
				comp = comps.get(c["use"])
				if comp is None:
					fail(f"no component {c['use']}")
				def with_role(k):
					k = dict(k)
					if "text" in k:
						k["role"] = c["role"]
					kind = next((x for x in CONTAINERS if x in k), None)
					return dict(k, **{kind: [with_role(x) for x in k[kind]]}) if kind else k
				for k in walk(comp["items"], c["use"]):
					k = with_role(k) if "role" in c else dict(k)
					if "side" in c:
						k["side"] = c["side"]
					if "when" in c:
						if "when2" in k:
							fail(f"component {c['use']}: an item with two conditions of its own")
						k["when" if "when" not in k else "when2"] = c["when"]
					if "panel" in c:
						if "panel2" in k:
							fail(f"component {c['use']}: an item with two panel conditions of its own")
						k["panel" if "panel" not in k else "panel2"] = c["panel"]
					out.append(k)
				continue
			kind = next((k for k in CONTAINERS if k in c), None)
			if kind:
				c = dict(c, **{kind: walk(c[kind], inside)})
			out.append(c)
		return out

	for sc in theme.get("screen", {}).values():
		sc["items"] = walk(sc["items"], None)
	return theme


def build(reg, theme, panels):
	tables = []
	for p in panels:
		screens = []
		for name, num in reg["screen"].items():
			sc = theme.get("screen", {}).get(name)
			if sc is None:
				continue
			f = Fitter(reg, theme, p)
			screens.append((num, *f.fit(sc["items"], sc.get("inset", 1))))
		# a text scale that changes nothing on this panel: the standard table serves it
		same = [q for q, sc2 in tables if (q.w, q.h, q.mono) == (p.w, p.h, p.mono) and q.roles == p.roles and
			q.gaps == p.gaps and q.ui == p.ui and sc2 == screens]
		if not same:
			tables.append((p, screens))
	# Layout: header 24, directory 8 per table, then each table: header 24, screen directory 4 each, records
	out = bytearray(24 + 8 * len(tables))
	dirs = []
	shared = {}
	for p, screens in tables:
		off = len(out)
		hdr = bytearray(24)
		hdr[0:8] = bytes(p.roles)
		hdr[8:16] = bytes(min(255, g) for g in p.gaps)
		hdr[16] = len(screens)
		hdr[17] = p.lead
		hdr[18:22] = bytes(p.ui)
		out += hdr
		sdir_at = len(out)
		out += bytes(4 * len(screens))
		for i, (num, recs, n) in enumerate(screens):
			if n > 255:
				fail(f"screen {num}: more than 255 records")
			if recs not in shared:	# the same records in another table (a text scale that changes only fonts): once
				shared[recs] = len(out)
				out += recs
			struct.pack_into("<BBH", out, sdir_at + 4 * i, num, n, shared[recs])
		dirs.append((p, off))
	if len(out) > 0xFFFF:
		fail("the pack is over 64 KB")
	out[0:4] = b"RFLK"
	out[4] = FORMAT
	out[5] = reg.get("version", 1)
	struct.pack_into("<H", out, 6, len(out))
	out[12] = len(tables)
	out[13] = 0
	out[16:24] = b"default\0"
	for i, (p, off) in enumerate(dirs):
		struct.pack_into("<HHBBH", out, 24 + 8 * i, p.w, p.h, (0x80 if p.wide else 0) | (0x40 if p.bigfont else 0) | (1 if p.mono else 4), 0, off)
	struct.pack_into("<I", out, 8, zlib.crc32(bytes(out[12:])))
	return bytes(out)


def variants(name, w, h, mono, cfg, both=False):
	"""A panel's tables: the standard text, then a wide language's and the larger text where the build has them. A radio
	built with the larger text always draws it on a color panel (ui_layout_init), so it has only that table; the
	simulator (both) draws radios with and without it"""
	wide = cfg.get("LANG_ZH", "0") != "0"
	big = cfg.get("FONT_BIG", "0") != "0" and not mono
	return [Panel(name, w, h, mono, wd, bf, cfg) for wd in ([False, True] if wide else [False])
		for bf in (([False, True] if both else [True]) if big else [False])]


def sim_panels(path, cfg):
	"""The simulator's geometries (tests/host/sim/ui_sim.c sim_geoms): every one gets a table."""
	src = open(path, encoding="utf-8").read()
	body = src[src.index("const sim_geom_t sim_geoms[]"):]
	body = body[:body.index("};")]
	out = []
	for m in re.finditer(r'\{\s*"([^"]+)",\s*(\d+),\s*(\d+),\s*(\d+),\s*(\d+),\s*(\d+)', body):
		name, w, h, bpp, ins, ins_tb = m.group(1), *map(int, m.groups()[1:])
		out += variants(name, w - 2 * ins, h - 2 * ins_tb, bpp == 1, cfg, both=True)
	return out


def board_panels(bdir, cfg):
	"""The board's panels: board.toml's gallery geometry (and `panels` when it has more than one)."""
	with open(os.path.join(bdir, "board.toml"), "rb") as f:
		bt = tomllib.load(f)
	hw = bt.get("hardware", {})
	names = hw.get("panels") or [hw["gallery"]]
	mk = open(os.path.join(bdir, "board.mk"), encoding="utf-8").read()
	m = re.search(r"GFX_FB_BYTES=(\d+)", mk)
	cfg = dict(cfg, VOLUME_B="1" if re.search(r"^BOARD_VOLUME_B\s*:?=\s*y", mk, re.M) else "0")
	out = []
	for name in names:
		g = re.fullmatch(r"(\d+)x(\d+)(?:i(\d+)(?:x(\d+))?|(m))?", name)
		if g is None:
			fail(f"{bdir}: panel {name}")
		w, h = int(g.group(1)), int(g.group(2))
		ins, ins_tb = int(g.group(3) or 0), int(g.group(4) or 0)
		mono = g.group(5) is not None or (m is not None and int(m.group(1)) * 8 == w * h)
		out += variants(name, w - 2 * ins, h - 2 * ins_tb, mono, cfg)
	return out


def write_if_changed(path, text):
	try:
		with open(path, encoding="utf-8") as f:
			if f.read() == text:
				return
	except OSError:
		pass
	os.makedirs(os.path.dirname(path), exist_ok=True)
	with open(path, "w", encoding="utf-8") as f:
		f.write(text)


def cfg_header(reg):
	lines = ["// Generated by tools/theme.py from core/ui/theme/registry.toml: do not edit", "#pragma once", ""]
	for sect, pre in (("screen", "THEME_S_"), ("role", "THEME_R_"), ("color", "THEME_C_"), ("pred", "THEME_P_"),
			  ("list", "THEME_L_"), ("palette", "THEME_PAL_"), ("accent", "THEME_A_")):
		for name, num in reg.get(sect, {}).items():
			lines.append(f"#define {pre}{name.upper()}\t{num}")
	lines.append(f"#define THEME_COLORS\t{len(reg['color'])}")
	lines.append("")
	lines.append("enum {")
	for name, f in sorted(reg["field"].items(), key=lambda kv: kv[1]["id"]):
		lines.append(f"\tTHEME_F_{name.upper()} = {f['id']},")
	lines.append("};")
	return "\n".join(lines) + "\n"


def rgb565(hexc):
	"""#RRGGBB as the radio's 16-bit color, rounded as RGB565() rounds"""
	v = int(hexc.lstrip("#"), 16)
	r, g, b = v >> 16, (v >> 8) & 0xFF, v & 0xFF
	return (r & 0xF8) << 8 | (g & 0xFC) << 3 | b >> 3


def palette_source(reg, theme, cfg):
	"""Each color theme's every token, then the highlight colors' shade and strip warning (theme.md 3.7). A build
	without color settings has only the dark theme and no highlight colors. A theme with no colors (a test's) has no
	tables, and only the interpreter links"""
	color = cfg.get("UI_COLOR", "1") != "0"
	pal = theme.get("palette")
	if pal is None:
		return ""
	toks = sorted(reg["color"], key=reg["color"].get)
	rows = []
	for name, num in sorted(reg["palette"].items(), key=lambda kv: kv[1]):
		if num and not color:
			break
		t = pal.get(name)
		if t is None or set(t) != set(toks):
			sys.exit(f"theme: [palette.{name}] needs exactly the colors {', '.join(toks)}")
		rows.append("\t{ " + ", ".join(f"0x{rgb565(t[k]):04x}" for k in toks) + " },\t// " + name)
	out = (f"const color_t theme_palette[{len(rows)}][{len(toks)}] = {{\n" + "\n".join(rows) + "\n};\n")
	if color:
		acc = theme.get("accent", {})
		arows = []
		for name, num in sorted(reg["accent"].items(), key=lambda kv: kv[1]):
			if len(acc.get(name, ())) != 2:
				sys.exit(f"theme: [accent] {name} needs its shade and its strip warning")
			arows.append("\t{ " + ", ".join(f"0x{rgb565(c):04x}" for c in acc[name]) + " },\t// " + name)
		out += f"const color_t theme_accent[{len(arows)}][2] = {{\n" + "\n".join(arows) + "\n};\n"
	return out


def pack_source(pack, palette):
	rows = [", ".join(f"0x{b:02x}" for b in pack[i:i + 16]) for i in range(0, len(pack), 16)]
	return ("// Generated by tools/theme.py: the theme fitted to this build's displays (docs/spec/theme.md 6)\n"
		f"#define THEME_TABLES {pack[12]}\n"
		f"const uint8_t theme_pack[{len(pack)}] = {{\n\t" + ",\n\t".join(rows) + "\n};\n" + palette)


def panels_source(panels):
	"""For the host tests: what Home has room for on each simulator display (standard text)"""
	rows = [f'\t{{ "{p.name}", {int(p.zone)}, {int(p.picks.get("t3_other") == 0)} }},' for p in panels
		if not p.wide and not p.bigfont]
	return ("// Generated by tools/theme.py --sim: Home's zone row and a second line for another system heard, by display\n"
		"static const struct { const char *name; bool zone, two_sm; } theme_panels[] = {\n" + "\n".join(rows) +
		"\n};\n")


def main():
	ap = argparse.ArgumentParser()
	ap.add_argument("--theme")
	ap.add_argument("--board")
	ap.add_argument("--sim")
	ap.add_argument("--out")
	ap.add_argument("--cfg", nargs="*", default=[])
	a = ap.parse_args()
	with open(REGISTRY, "rb") as f:
		reg = tomllib.load(f)
	cfg = dict(kv.split("=", 1) for kv in a.cfg)
	with open(a.theme, "rb") as f:
		theme = expand(tomllib.load(f))
	cfg["ui"] = theme.get("ui", [])
	panels = sim_panels(a.sim, cfg) if a.sim else board_panels(a.board, cfg)
	pack = build(reg, theme, panels)
	write_if_changed(os.path.join(a.out, "theme_cfg.h"), cfg_header(reg))
	write_if_changed(os.path.join(a.out, "theme_pack.inc"), pack_source(pack, palette_source(reg, theme, cfg)))
	if a.sim:
		write_if_changed(os.path.join(a.out, "theme_panels.inc"), panels_source(panels))


if __name__ == "__main__":
	main()
