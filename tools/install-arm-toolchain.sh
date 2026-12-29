#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
#
# Installs the pinned Arm GNU Toolchain (Linux x86_64) into ~/opt, where the Makefile looks first, trimmed to what the
# boards use: the multilibs the CPUFLAGS of the platforms on this toolchain select (platform/*/platform.mk), C and LTO
# only, no documentation, no debugger. About 215 MB a multilib instead of 1 GB, which matters on a runner whose job
# containers share a small disk. Without one of those multilibs the linker takes the default ARMv4T libraries and
# refuses the link, so a runner's tree that lacks one is replaced, and a pinned image that lacks one is an error.
#
#   tools/install-arm-toolchain.sh             (CI: docs/dev/ci.md): platform/stm32f4/platform.toml [toolchain]
#   ARM_GCC_VERSION=... ARM_GCC_SHA256=... tools/install-arm-toolchain.sh
#   FULL=1 tools/install-arm-toolchain.sh      every multilib and tool, as Arm ships it
#
# Does nothing when ~/opt/arm-gnu-toolchain-<version>-x86_64-arm-none-eabi/bin/arm-none-eabi-gcc already runs (the
# runner has it). Otherwise, with docker, it copies the same trimmed tree out of the image [toolchain] image pins by
# digest (tools/docker/toolchains/build-arm-ci.sh; ARM_GCC_IMAGE overrides it, empty skips it): Arm's download site
# has been down for hours at a time. Failing that it downloads Arm's archive to $RUNNER_TEMP (or /tmp) and checks the
# SHA-256 before extracting.
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TCV="$ROOT/tools/platform_toolchain.sh"
VER=${ARM_GCC_VERSION:-$("$TCV" stm32f4 version)}
SHA=${ARM_GCC_SHA256:-$("$TCV" stm32f4 sha256)}
NAME="arm-gnu-toolchain-${VER}-x86_64-arm-none-eabi"
DEST="$HOME/opt"
TC="$DEST/$NAME"

# The CPUFLAGS of every platform whose [toolchain] id is this one's, one line each, then those in ARM_EXTRA_CPUFLAGS
# (sets separated by ";": build-arm-ci.sh names platforms not in this tree yet)
cpu_flags() {
	for t in "$ROOT"/platform/*/platform.toml; do
		p=$(basename "$(dirname "$t")")
		[ "$("$TCV" "$p" id 2>/dev/null)" = arm ] || continue
		sed -n 's/^CPUFLAGS *:*= *//p' "$ROOT/platform/$p/platform.mk"
	done
	[ -z "${ARM_EXTRA_CPUFLAGS:-}" ] || printf '%s\n' "$ARM_EXTRA_CPUFLAGS" | tr ';' '\n'
}
# The multilib directories those flags select (thumb/v7e-m+fp/hard), one line each
multilibs() {
	cpu_flags | while read -r f; do
		# shellcheck disable=SC2086
		"$TC/bin/arm-none-eabi-gcc" $f -print-multi-directory
	done | sort -u
}
# True when the tree runs and holds the C library of every multilib the platforms select
tree_complete() {
	"$TC/bin/arm-none-eabi-gcc" --version > /dev/null 2>&1 || return 1
	[ "${FULL:-0}" = 1 ] && return 0
	for m in $(multilibs); do
		[ "$m" != . ] && [ -f "$TC/arm-none-eabi/lib/$m/libc.a" ] || { echo "install-arm-toolchain: $TC has no $m" >&2; return 1; }
	done
}

if tree_complete; then
	echo "install-arm-toolchain: $TC already there"
	"$TC/bin/arm-none-eabi-gcc" --version | head -1
	exit 0
fi
IMG=${ARM_GCC_IMAGE-$("$TCV" stm32f4 image 2>/dev/null || true)}
if [ "${FULL:-0}" != 1 ] && [ -n "$IMG" ] && command -v docker > /dev/null 2>&1; then
	copied=0
	if docker pull -q "$IMG" > /dev/null && c=$(docker create "$IMG" /none); then
		rm -rf "$TC"
		mkdir -p "$DEST"
		docker cp "$c:/opt/$NAME" "$DEST/" && copied=1
		docker rm "$c" > /dev/null || true
	fi
	if [ "$copied" = 1 ] && tree_complete; then
		echo "install-arm-toolchain: $TC from $IMG"
		"$TC/bin/arm-none-eabi-gcc" --version | head -1
		exit 0
	fi
	# An image that lacks a platform's multilib is out of date, and every user of the pin (CI, the build service)
	# gets the same incomplete tree: rebuild it rather than download around it here
	if [ "$copied" = 1 ] && "$TC/bin/arm-none-eabi-gcc" --version > /dev/null 2>&1; then
		echo "install-arm-toolchain: $IMG lacks a multilib a platform selects: rebuild it with" \
			"tools/docker/toolchains/build-arm-ci.sh and pin the new digest in every Arm platform.toml" >&2
		exit 1
	fi
	echo "install-arm-toolchain: no $NAME from $IMG, downloading it" >&2
fi
rm -rf "$TC"
TMP=${RUNNER_TEMP:-/tmp}
f="$TMP/$NAME.tar.xz"
curl -fsSL --retry 3 -o "$f" "https://developer.arm.com/-/media/Files/downloads/gnu/${VER}/binrel/$NAME.tar.xz"
echo "$SHA  $f" | sha256sum -c -
mkdir -p "$DEST"
if [ "${FULL:-0}" = 1 ]; then
	tar -xJf "$f" -C "$DEST"
else
	# Two passes, so the disk never holds more than the trimmed tree: everything but the multilibs and what CI never
	# runs (C++ and Fortran front ends, gdb, the manuals), then, once the compiler can say which ones the platforms
	# select, those multilibs alone
	tar -xJf "$f" -C "$DEST" --wildcards \
		--exclude="$NAME/share" --exclude="$NAME/bin/*gdb*" \
		--exclude="$NAME/libexec/gcc/arm-none-eabi/*/cc1plus" --exclude="$NAME/libexec/gcc/arm-none-eabi/*/f951" \
		--exclude="$NAME/arm-none-eabi/lib/arm" --exclude="$NAME/lib/gcc/arm-none-eabi/*/arm" \
		--exclude="$NAME/arm-none-eabi/lib/thumb" --exclude="$NAME/lib/gcc/arm-none-eabi/*/thumb"
	want=""
	for m in $(multilibs); do
		d=${m%/*}		# thumb/v7e-m+fp: the hard and soft float ABIs share it
		want="$want $NAME/arm-none-eabi/lib/$d $NAME/lib/gcc/arm-none-eabi/*/$d"
	done
	# shellcheck disable=SC2086
	tar -xJf "$f" -C "$DEST" --wildcards $want
fi
rm -f "$f"
"$TC/bin/arm-none-eabi-gcc" --version | head -1
tree_complete
du -sh "$TC"
