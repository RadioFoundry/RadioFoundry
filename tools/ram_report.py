#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Static RAM of a build, from the GNU ld map file (docs/dev/ram.md).

  tools/ram_report.py MAP [--top N | --all]   by section, directory, object and symbol
  tools/ram_report.py --diff A.map B.map      what changed from A to B, largest first
  tools/ram_report.py --check BYTES MAP       fail (exit 1) when the build uses more static RAM than BYTES; BYTES 0
                                              prints the figure to record
  tools/ram_report.py --regions MAP           the bytes in each memory region, on one line: "RAM 1200, CCMRAM 300"
  tools/ram_report.py --self-test

Static RAM is every byte the linker places in a writable memory region: data, bss, reserved stacks, code that runs
from RAM and memory kept across a reset. Per object and per symbol figures need a map of an LTO=0 build (the build
uses -fdata-sections); the totals are right for any build.
"""
import argparse
import collections
import re
import sys

# Sections the linker script stretches to whatever is left of a region (the STM32F4 RTOS heap in CCM): counting them
# would hide growth of the rest of the region
STRETCHED = {".ccmheap"}

FILL = "(alignment fill)"
SCRIPT = "(linker script)"	# bytes the linker script reserves, with no input section behind them: stacks

# one piece of an output section: its size, the symbol, the object file it came from, the output section
Item = collections.namedtuple("Item", "size sym obj section")

HEX = r"0x([0-9a-fA-F]+)"
RE_REGION = re.compile(r"^(\S+)\s+%s\s+%s(?:\s+(\S+))?\s*$" % (HEX, HEX))
RE_OUTPUT = re.compile(r"^([^\s*]\S*)(?:\s+%s\s+%s.*)?$" % (HEX, HEX))
RE_PLACED = re.compile(r"^\s+%s\s+%s(?:\s.*)?$" % (HEX, HEX))
RE_INPUT = re.compile(r"^ ([^\s*]\S*)(?:\s+%s\s+%s\s+(.+))?$" % (HEX, HEX))
RE_INPUT_REST = re.compile(r"^\s+%s\s+%s\s+(.+)$" % (HEX, HEX))
RE_FILL = re.compile(r"^ \*fill\*\s+%s\s+%s" % (HEX, HEX))
# ". = (. + SIZE)" in a section with inputs: the fill ld writes after it is a reservation (an interrupt stack), not padding
RE_RESERVE = re.compile(r"^\s+%s\s+\. = \(?\. \+ " % HEX)
# -fdata-sections and -ffunction-sections name an input section after its variable or function (code that runs from
# RAM keeps its .text. name)
RE_SYMBOL_PREFIX = re.compile(r"^\.(?:s?bss|s?data|text|rodata)(?:\.rel(?:\.ro)?(?:\.local)?)?\.")
# an LTO partition: ld names it after a temporary file whose random prefix differs in every build
RE_LTRANS = re.compile(r"^cc\w+\.(ltrans\d+\.ltrans\.o)$")
LTO = "(LTO partitions)"
RE_SOURCE_DIR = re.compile(r"(?:^|/)((?:boards|boot|config|core|drivers|hal|platform|third_party)/.*)$")


class MapError(Exception):
	pass


def object_name(path):
	"""An object's path without the build directory, so two builds in different places compare."""
	path = path.strip()
	if path.endswith(")"):	# a library member: libc_nano.a(lib_a-impure.o)
		return path.rsplit("/", 1)[-1]
	m = RE_SOURCE_DIR.search(path)
	if m:
		return m.group(1)
	base = path.rsplit("/", 1)[-1]
	m = RE_LTRANS.match(base)
	return m.group(1) if m else base


def symbol_name(section):
	"""-fdata-sections names a variable's input section after it (-ffunction-sections a function's); an explicit
	section keeps its own name."""
	m = RE_SYMBOL_PREFIX.match(section)
	return section[m.end():] if m else "(%s)" % section


def parse(text):
	"""(sections, items, regions): {output section: size} for those in writable memory, what fills them, and
	{memory region: bytes}."""
	lines = text.splitlines()
	try:
		config = lines.index("Memory Configuration")
		start = lines.index("Linker script and memory map")
	except ValueError:
		raise MapError("not a GNU ld map file")
	writable = []
	for line in lines[config + 1:start]:
		m = RE_REGION.match(line)
		if m and m.group(1) != "*default*" and "w" in (m.group(4) or ""):
			writable.append((int(m.group(2), 16), int(m.group(3), 16), m.group(1)))
	if not writable:
		raise MapError("no writable memory region in the map")

	def region(addr):
		return next((name for origin, length, name in writable if origin <= addr < origin + length), None)

	sections = collections.OrderedDict()
	regions = collections.OrderedDict((name, 0) for _, _, name in writable)
	items = []
	current = None	# the output section being read, when it is one we count
	reserve = False	# the last line was ". = (. + SIZE)"
	i = start + 1
	while i < len(lines):
		line = lines[i]
		i += 1
		if line and not line[0].isspace():
			current = None
			m = RE_OUTPUT.match(line)
			if not m:
				continue
			name, addr, size = m.group(1), m.group(2), m.group(3)
			if addr is None and i < len(lines):	# a long name: address and size are on the next line
				rest = RE_PLACED.match(lines[i])
				if rest:
					addr, size = rest.group(1), rest.group(2)
					i += 1
			if addr is not None and name not in STRETCHED and int(size, 16) and region(int(addr, 16)):
				current = name
				regions[region(int(addr, 16))] += int(size, 16)
				sections[name] = int(size, 16)
			continue
		if current is None:
			continue
		after_reserve, reserve = reserve, bool(RE_RESERVE.match(line))
		m = RE_FILL.match(line)
		if m:
			what = SCRIPT if after_reserve else FILL
			items.append(Item(int(m.group(2), 16), what, what, current))
			continue
		m = RE_INPUT.match(line)
		if not m:
			continue
		name, size, obj = m.group(1), m.group(3), m.group(4)
		if size is None:
			rest = RE_INPUT_REST.match(lines[i]) if i < len(lines) else None
			if not rest:
				continue
			size, obj = rest.group(2), rest.group(3)
			i += 1
		if int(size, 16):
			items.append(Item(int(size, 16), symbol_name(name), object_name(obj), current))

	for name, size in sections.items():
		# a section with no input at all is a reservation (the main stack): ld writes some of it as fill
		if all(it.obj in (FILL, SCRIPT) for it in items if it.section == name):
			items = [it for it in items if it.section != name]
		rest = size - sum(it.size for it in items if it.section == name)
		if rest < 0:
			raise MapError("%s: its parts are %d B larger than the section" % (name, -rest))
		if rest:
			items.append(Item(rest, SCRIPT, SCRIPT, name))
	return sections, items, regions


def load(path):
	try:
		with open(path, encoding="utf-8", errors="replace") as f:
			return parse(f.read())
	except (OSError, MapError) as e:
		raise SystemExit("ram_report: %s: %s" % (path, e))


def directory(obj):
	"""core/ui, boards/<name>, third_party/<name>; libraries and the linker's own bytes under their own names."""
	if obj.startswith("("):
		return obj
	if ".ltrans." in obj:
		return LTO
	if ".a(" in obj:
		return "(libraries)"
	parts = obj.split("/")
	return "/".join(parts[:-1][:2]) or "(toolchain)"


def totals(items, key):
	sums = collections.Counter()
	for it in items:
		sums[key(it)] += it.size
	return sums


def by_size(sums):
	return sorted(sums.items(), key=lambda kv: (-abs(kv[1]), str(kv[0])))


def warn_lto(items):
	if any(".ltrans." in it.obj for it in items):
		print("ram_report: warning: an LTO build, so objects and symbols are not attributed to their sources; "
		      "use an LTO=0 build (make ram-report)", file=sys.stderr)


def report(path, top):
	sections, items, _ = load(path)
	warn_lto(items)
	print("static RAM: %d B (%s)" % (sum(sections.values()), path))
	print("\nby section")
	for name, size in sections.items():
		print("%8d  %s" % (size, name))
	plain = [s for s in (".data", ".bss") if s in sections]
	if plain:
		print("%8d  %s together" % (sum(sections[s] for s in plain), " + ".join(plain)))
	for title, key in (("directory", lambda it: directory(it.obj)), ("object", lambda it: it.obj)):
		print("\nby %s" % title)
		for name, size in by_size(totals(items, key)):
			print("%8d  %s" % (size, name))
	symbols = by_size(totals(items, lambda it: (it.sym, it.obj, it.section)))
	shown = symbols if top is None else symbols[:top]
	print("\nby symbol (%d of %d)" % (len(shown), len(symbols)))
	for (sym, obj, section), size in shown:
		print("%8d  %-18s %-36s %s" % (size, section, sym, obj if obj != sym else ""))


def symbol_key(it):
	# GCC numbers a function's static locals (t.22), and the numbers move between builds
	return (re.sub(r"(\.\d+)+$", "", it.sym), it.obj)


def changes(before, after, key):
	old, new = totals(before, key), totals(after, key)
	return [(k, old[k], new[k]) for k, _ in by_size({k: new[k] - old[k] for k in set(old) | set(new)})
		if old[k] != new[k]]


def diff(path_a, path_b):
	sections_a, a, _ = load(path_a)
	sections_b, b, _ = load(path_b)
	warn_lto(a + b)
	total_a, total_b = sum(sections_a.values()), sum(sections_b.values())
	print("static RAM: %d -> %d B (%+d)" % (total_a, total_b, total_b - total_a))
	names = list(sections_a) + [s for s in sections_b if s not in sections_a]
	for title, rows in (
			("section", [(s, sections_a.get(s, 0), sections_b.get(s, 0)) for s in names
				     if sections_a.get(s, 0) != sections_b.get(s, 0)]),
			("directory", changes(a, b, lambda it: directory(it.obj))),
			("object", changes(a, b, lambda it: it.obj)),
			("symbol", changes(a, b, symbol_key))):
		if not rows:
			continue
		print("\nby %s (change, before, after)" % title)
		for name, old, new in sorted(rows, key=lambda r: (-abs(r[2] - r[1]), str(r[0]))):
			if isinstance(name, tuple):
				sym, obj = name
				name = sym if obj == sym else "%-36s %s" % (sym, obj)
			print("%+8d %8d %8d  %s" % (new - old, old, new, name))


# The recorded figure is the build's static RAM rounded up to a step, so a change of a few bytes needs no new figure
RATCHET_STEP = 512


def ratchet_figure(used):
	"""The figure to record for a build that uses this much static RAM."""
	return -(-used // RATCHET_STEP) * RATCHET_STEP


def verdict(used, limit):
	"""The CI ratchet: (exit status, message). 1: over the figure; 0 with "lower it": a whole step or more under."""
	if used > limit:
		return 1, "static RAM %d B, %d B over the recorded %d B" % (used, used - limit, limit)
	if ratchet_figure(used) < limit:
		return 0, "static RAM %d B, %d B under the recorded %d B: lower it to %d" % (
			used, limit - used, limit, ratchet_figure(used))
	return 0, "static RAM %d B, within the recorded %d B" % (used, limit)


def check(limit, path):
	sections, _, _ = load(path)
	used = sum(sections.values())
	if not limit:
		print("static RAM %d B, record %d" % (used, ratchet_figure(used)))
		return 1
	status, message = verdict(used, limit)
	print(message)
	return status


FIXTURE = """
Discarded input sections

 .bss.gone      0x00000000       0x40 build/x/core/ui/a.o

Memory Configuration

Name             Origin             Length             Attributes
FLASH            0x08000000         0x00010000         xr
RAM              0x20000000         0x00001000         xrw
CCMRAM           0x10000000         0x00001000         rw
*default*        0x00000000         0xffffffff

Linker script and memory map

.text           0x08000000       0x20
 .text.main     0x08000000       0x20 build/x/core/app/main.o

.data           0x20000000       0x10 load address 0x08000020
 *(.data*)
 .data.table    0x20000000        0xc build/x/core/ui/a.o
                0x20000000                table
 *fill*         0x2000000c        0x4

.bss            0x20000010      0x130 load address 0x08000030
 .bss.t.22      0x20000010       0x20 build/x/core/ui/a.o
 .bss.a_name_long_enough_to_wrap
                0x20000030      0x100 build/ci/b-default/third_party/os/heap.o
 .bss           0x20000130        0x0 /opt/gcc/lib/crti.o
 COMMON         0x20000130       0x10 /opt/gcc/lib/libc_nano.a(lib_a-impure.o)

.ram_lo         0x20000a00      0x110
 .ram_lo        0x20000a00        0xc build/x/core/net/tcp.o
                0x20000a10                . = ALIGN (0x8)
 *fill*         0x20000a0c        0x4
                0x20000a10                __irq_stack_bottom = .
                0x20000b10                . = (. + _Irq_Stack_Size)
 *fill*         0x20000a10      0x100
                0x20000b10                __irq_stack_top = .

.ramfunc        0x20000c00       0x48
 .text.isr_fast
                0x20000c00       0x40 build/x/drivers/modem/m.o
 .ramfunc       0x20000c40        0x8 /tmp/cc1Ab2Cd.ltrans3.ltrans.o

._user_heap_stack
                0x20000140      0x808 load address 0x08000030
                0x20000140                . = ALIGN (0x8)
 *fill*         0x20000140        0x8
                0x20000948                . = (. + 0x800)

.ccmbss         0x10000000       0x40
 .ccmbss        0x10000000       0x40 build/x/boards/b/state.o

.ccmheap        0x10000040      0xfc0
                0x10000040                _sccmheap = .

.debug_info     0x00000000      0x500
 .debug_info    0x00000000      0x500 build/x/core/ui/a.o
"""


def self_test():
	failures = []

	def expect(what, got, want):
		if got == want:
			print("ok %s" % what)
		else:
			failures.append(what)
			print("FAIL %s: %r, expected %r" % (what, got, want))

	sections, items, regions = parse(FIXTURE)
	expect("writable sections only, no stretched heap", list(sections),
	       [".data", ".bss", ".ram_lo", ".ramfunc", "._user_heap_stack", ".ccmbss"])
	expect("the parts add up to the sections", sum(i.size for i in items), sum(sections.values()))
	expect("the regions add up to the sections", (dict(regions), sum(regions.values())),
	       ({"RAM": sum(sections.values()) - 0x40, "CCMRAM": 0x40}, sum(sections.values())))
	sizes = totals(items, lambda it: (it.sym, it.obj))
	expect("a static local", sizes[("t.22", "core/ui/a.o")], 0x20)
	expect("a wrapped input line, a build/ci path", sizes[("a_name_long_enough_to_wrap", "third_party/os/heap.o")],
	       0x100)
	expect("a library member", sizes[("(COMMON)", "libc_nano.a(lib_a-impure.o)")], 0x10)
	expect("an explicit section", sizes[("(.ccmbss)", "boards/b/state.o")], 0x40)
	expect("the linker script's reservations, an interrupt stack among inputs", sizes[(SCRIPT, SCRIPT)], 0x808 + 0x100)
	expect("fill", sizes[(FILL, FILL)], 0x4 + 0x4)
	expect("a function that runs from RAM", sizes[("isr_fast", "drivers/modem/m.o")], 0x40)
	expect("an LTO partition without its temporary name", sizes[("(.ramfunc)", "ltrans3.ltrans.o")], 0x8)
	expect("directories", sorted(totals(items, lambda it: directory(it.obj))),
	       [LTO, FILL, "(libraries)", SCRIPT, "boards/b", "core/net", "core/ui", "drivers/modem",
		"third_party/os"])
	grown = parse(FIXTURE.replace(".bss.t.22      0x20000010       0x20", ".bss.t.7       0x20000010       0x30")
		      .replace(".bss            0x20000010      0x130", ".bss            0x20000010      0x140"))[1]
	expect("a diff, static local numbers ignored", changes(items, grown, symbol_key),
	       [(("t", "core/ui/a.o"), 0x20, 0x30)])
	expect("ratchet: within the step", verdict(1000, 1024)[0], 0)
	expect("ratchet: at the figure", "lower" in verdict(1024, 1024)[1], False)
	expect("ratchet: over by a byte", verdict(1025, 1024)[0], 1)
	expect("ratchet: a whole step under", verdict(512, 1024)[1].endswith("lower it to 512"), True)
	expect("ratchet: figure for 513 B", ratchet_figure(513), 1024)
	try:
		parse("nothing")
		expect("a file that is no map", "accepted", "refused")
	except MapError:
		expect("a file that is no map", "refused", "refused")
	return 1 if failures else 0


def main():
	p = argparse.ArgumentParser(description="Static RAM of a build, from its linker map (docs/dev/ram.md).")
	mode = p.add_mutually_exclusive_group()
	mode.add_argument("--diff", nargs=2, metavar=("A", "B"), help="two map files: what changed from A to B")
	mode.add_argument("--check", type=int, metavar="BYTES", help="fail when the build uses more than this")
	mode.add_argument("--regions", action="store_true", help="the bytes in each memory region, on one line")
	mode.add_argument("--self-test", action="store_true")
	p.add_argument("map", nargs="?")
	p.add_argument("--top", type=int, default=40, help="symbols to list (default %(default)s)")
	p.add_argument("--all", action="store_true", help="list every symbol")
	args = p.parse_args()
	if args.self_test:
		return self_test()
	if args.diff:
		diff(*args.diff)
		return 0
	if not args.map:
		p.error("a map file is needed")
	if args.regions:
		print(", ".join("%s %d" % r for r in load(args.map)[2].items()))
		return 0
	if args.check is not None:
		return check(args.check, args.map)
	report(args.map, None if args.all else args.top)
	return 0


if __name__ == "__main__":
	try:
		sys.exit(main())
	except BrokenPipeError:	# piped into head
		sys.exit(0)
