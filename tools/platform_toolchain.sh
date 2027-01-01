#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
#
# Prints one value of a platform's [toolchain] table (platform/<platform>/platform.toml), for the shell scripts that
# install or run a toolchain. They can run before any Python 3.11 is there, so this reads the file with awk: a value
# is a quoted string on a "key = value" line of that table.
#
#   tools/platform_toolchain.sh stm32f4 version        15.2.rel1
#   tools/platform_toolchain.sh stm32f4 check CC       a note when CC isn't the pinned GCC, else nothing (the Makefile
#                                                      prints it: an image built with another GCC can differ from CI's
#                                                      and may not fit, issue #2526). Major and minor count: Arm's
#                                                      15.2.rel1 reports 15.2.1
set -eu
[ $# -eq 2 ] || { [ $# -eq 3 ] && [ "$2" = check ]; } || { echo "usage: $0 PLATFORM KEY, or $0 PLATFORM check CC" >&2; exit 2; }
f="$(cd "$(dirname "$0")/.." && pwd)/platform/$1/platform.toml"
[ -f "$f" ] || { echo "platform_toolchain: no $f" >&2; exit 1; }
if [ "$2" = check ]; then
	pin=$("$0" "$1" version) || exit 0
	got=$("$3" -dumpfullversion 2>/dev/null || "$3" -dumpversion 2>/dev/null) || exit 0	# no compiler: the build says so
	[ -n "$got" ] || exit 0
	want=$(echo "$pin" | cut -d. -f1-2)
	have=$(echo "$got" | cut -d. -f1-2)
	[ "$have" = "$want" ] || echo "$3 is GCC $got, not the pinned $pin (platform/$1/platform.toml): the image can differ" \
		"from CI's and may not fit. The pinned toolchain: docs/dev/building.md"
	exit 0
fi
v=$(awk -v k="$2" '/^\[/ { t = ($0 == "[toolchain]") } t && $1 == k && $2 == "=" { v = $3; gsub(/"/, "", v); print v; exit }' "$f")
[ -n "$v" ] || { echo "platform_toolchain: $f has no [toolchain] $2" >&2; exit 1; }
echo "$v"
