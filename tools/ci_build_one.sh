#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
#
# One firmware configuration for tools/ci.sh (step 3): build it, run its checks, and write what ci.sh prints about it.
#
#   tools/ci_build_one.sh OUT BOARD NAME [make variables...]
#
# ci.sh runs many of these as the targets of one `make -j` (a `+` recipe, so the make below shares that make's job
# slots: no -j here). The result goes to OUT/BOARD-NAME.result, one line per thing ci.sh prints, in order:
#
#   raw TEXT                       printed as is (the first lines of the compiler's complaint, the stack check's offenders)
#   ok TEXT, bad TEXT, warn TEXT,  ci.sh's ok, bad, warn and skip
#   skip TEXT
#   size BYTES FREE PCT            the size report's row (FREE and PCT are ? when the linker's line couldn't be read)
#   failed                         the size report's "build failed" row
#
# ci.sh prints them in plan order, adds the delta against the board's default, and fails on a bad. This script exits 0
# whenever it got to write the result: a configuration that fails must not stop the others.
# A tree that built clean is removed once its image is copied out (RFOUNDRY_CI_PRUNE=0 keeps it).
set -u
OUT=$1; b=$2; name=$3; shift 3
dir="$OUT/$b-$name"
log="$dir.log"
res="$dir.result"
rm -f "$res"
: > "$res.tmp"
clean=1

say() { printf '%s\n' "$*" >> "$res.tmp"; }
bad() { say "bad $*"; clean=0; }
# the result appears whole or not at all: ci.sh waits for the file
finish() { mv "$res.tmp" "$res"; exit 0; }

# "205744" "B" / "880" "KB" / "1" "MB" (the linker's --print-memory-usage units) to bytes; empty when unknown
tobytes() {
	case "$2" in
	B) echo "$1" ;;
	KB) echo $(($1 * 1024)) ;;
	MB) echo $(($1 * 1048576)) ;;
	*) echo "" ;;
	esac
}

target=$(make -s BOARD="$b" BUILD="$dir" "$@" print-vars VARS=TARGET | sed 's/^TARGET=//')	# build options name it
rm -f "$target.elf"		# always relink: the size report reads the linker's memory-usage lines
if ! make BOARD="$b" BUILD="$dir" "$@" > "$log" 2>&1; then
	grep -E 'error|undefined' "$log" | head -10 | sed 's/^/raw /' >> "$res.tmp"
	bad "$b $name: build failed ($*; see $log)"
	say failed
	finish
fi
if grep -qi 'warning:' "$log"; then
	grep -i 'warning:' "$log" | sort -u | head -10 | sed 's/^/raw /' >> "$res.tmp"
	bad "$b $name: warnings ($*; see $log)"
fi
# the static stack check (docs/dev/stack-check.md) on the default and the maximal configuration
if [ "$name" = default ] || [ "$name" = maximal ]; then
	if make -s BOARD="$b" BUILD="$dir" "$@" stack-check > "$dir.stack.log" 2>&1; then
		say "ok $b $name: $(grep -E '^stack check .*: every task fits' "$dir.stack.log" | sed 's/^stack check [^:]*: //')"
	else
		grep -E '^  [^ ]+ +(OVER|\?) ' "$dir.stack.log" | sed 's/^/raw /' >> "$res.tmp"
		bad "$b $name: stack check (see $dir.stack.log)"
	fi
fi
# double and libm in a release image: a warning, not a failure (docs/spec/gotchas.md 13.12)
if [ "$name" = default ] || [ "$name" = maximal ]; then
	cross=$(make -s BOARD="$b" BUILD="$dir" "$@" print-vars VARS=CROSS | sed 's/^CROSS=//')
	soft=$("${cross}nm" "$target.elf" 2>/dev/null | awk '$2 ~ /^[TtWw]$/ { print $3 }' |
		grep -E '^(__aeabi_(d[a-z]+|[iu]?l?2d|f2d|d2[a-z]+)|__(add|sub|mul|div|extendsf|truncdf|float[a-z]*|fix[a-z]*)df[0-9]?|(sin|cos|tan|asin|acos|atan2?|sqrt|pow|exp|log|log10|floor|ceil|fmod|round|hypot)f?)$' |
		sort -u | tr '\n' ' ')
	if [ -n "$soft" ]; then say "warn $b $name: links double or libm code: $soft(docs/spec/gotchas.md 13.12)"; fi
fi
bin=$target.bin
bytes=$(wc -c < "$bin" | tr -d ' ')
# --print-memory-usage: "FLASH:  123024 B  336 KB  35.76%" (the app region, codec sectors excluded)
set -- $(grep -E '^ *FLASH:' "$log" | head -1)
used=$(tobytes "${2:-}" "${3:-}"); size=$(tobytes "${4:-}" "${5:-}")
if [ -n "$size" ] && [ "$used" -le "$size" ] 2>/dev/null; then
	free=$((size - used))
	pct=$(awk "BEGIN { printf \"%.1f\", 100 * $used / $size }")
else
	free="?"; pct="?"
	# the app region's fit: the linker fails on an overflow; this catches a log it couldn't be read from
	[ -n "$size" ] && [ -n "$used" ] && bad "$b $name: $used bytes used in a $size byte app region"
fi
say "size $bytes $free $pct"
# the RAM ratchet (docs/dev/ram.md): the default build's static RAM against the board's recorded figure. The figures
# hold for the pinned toolchain (platform.toml [toolchain] version, major.minor against the compiler's)
if [ "$name" = default ]; then
	reg_py=$(tools/rfoundry_python.sh 2> "$dir.python.log") || reg_py=""
	reg() { [ -n "$reg_py" ] && $reg_py tools/boards.py "$@"; }
	limit=$(reg get "$b" ci.ram_static 2>/dev/null) || limit=""
	pin=$(reg platform "$(reg get "$b" platform 2>/dev/null)" toolchain.version 2>/dev/null) || pin=""
	cc=$(make -s BOARD="$b" print-cc 2>/dev/null)
	have=$("$cc" -dumpfullversion 2>/dev/null) || have=""
	if [ -z "$reg_py" ]; then
		say "skip $b $name: static RAM not checked: the board registry can't be read ($(cat "$dir.python.log"))"
	elif [ "$(echo "$have" | cut -d. -f1-2)" != "$(echo "$pin" | cut -d. -f1-2)" ]; then
		say "skip $b $name: static RAM not checked: $(basename "$cc") ${have:-?}, the recorded figure is for ${pin:-?} ($(python3 tools/ram_report.py --check 0 "$target.map" | sed 's/, .*//'))"
	elif [ -z "$limit" ]; then
		bad "$b $name: no recorded static RAM (boards/$b/board.toml [ci] ram_static, docs/dev/ram.md): $(python3 tools/ram_report.py --check 0 "$target.map")"
	elif ! ram=$(python3 tools/ram_report.py --check "$limit" "$target.map" 2>&1); then
		bad "$b $name: $ram (docs/dev/ram.md)"
	else
		case "$ram" in
		*"lower it"*) say "warn $b $name: $ram (boards/$b/board.toml [ci] ram_static)" ;;
		*) say "ok $b $name: $ram" ;;
		esac
	fi
	rm -f "$dir.python.log"
fi
# a tree that failed (warnings, stack check, RAM) stays for debugging
if [ "${RFOUNDRY_CI_PRUNE:-1}" != 0 ] && [ "$clean" = 1 ]; then
	cp "$bin" "$dir.bin" && rm -rf "$dir"
fi
finish
