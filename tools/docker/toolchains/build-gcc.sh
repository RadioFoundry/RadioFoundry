#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
#
# Builds the firmware image for every board (Dockerfile.gcc) from the two toolchain images, for this host's
# architecture: the csky-elf tree as it is, the arm-none-eabi tree trimmed to C and LTO and to the multilibs below.
# Runs on Linux with docker or on an Apple silicon Mac with Apple's container (common.sh). Nothing is rebuilt.
#   tools/docker/toolchains/build-gcc.sh
# Sources: $ARM_IMAGE and $CSKY_IMAGE (default ghcr.io/radiofoundry/rfoundry-{arm,csky}-gcc15:latest, -arm64 on an
# arm64 host), pulled only when missing and named with a registry host. Image: rfoundry/gcc<major>:<yyyymmdd>, with
# -arm64 on an arm64 host (TAG overrides it). Needs about 1.5 GB free in $TMPDIR while it builds.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
. "$HERE/common.sh"
ARM_IMAGE=${ARM_IMAGE:-ghcr.io/radiofoundry/rfoundry-arm-gcc15:latest$SUFFIX}
CSKY_IMAGE=${CSKY_IMAGE:-ghcr.io/radiofoundry/rfoundry-csky-gcc15:latest$SUFFIX}
# Hard-float Cortex-M multilibs (thumb/<dir>/hard): M4 with FPv4-SP, M7 with FPv5-D16, M33 with FPv5-SP. The firmware
# links only the one its -mcpu/-mfpu picks; a new core's CPUFLAGS needs its directory here.
MULTILIBS="v7e-m+fp v7e-m+dp v8-m.main+fp"

for img in "$ARM_IMAGE" "$CSKY_IMAGE"; do
	have_image "$img" && continue
	case "${img%%/*}" in
	*.*|*:*|localhost) "$ENGINE" image pull "$img" > /dev/null || { echo "build-gcc: can't pull $img" >&2; exit 3; } ;;
	*) echo "build-gcc: image $img not here" >&2; exit 3 ;;
	esac
done

CTX=$(mktemp -d)
trap 'rm -rf "$CTX"' EXIT
# shellcheck disable=SC2046
"$ENGINE" run --rm $(run_opts) -v "$CTX:/out" "$CSKY_IMAGE" sh -euc '
	cp -a /opt/toolchain /out/csky && rm -rf /out/csky/share
	cp /toolchain-info.txt /out/info-csky.txt
	csky-elf-gcc -dumpversion > /out/major-csky'
# C and LTO only (no C++, Fortran, gdb or manuals), then every thumb multilib but MULTILIBS and the ARM-mode ones
# shellcheck disable=SC2046,SC2016
"$ENGINE" run --rm $(run_opts) -v "$CTX:/out" -e MULTILIBS="$MULTILIBS" "$ARM_IMAGE" sh -euc '
	cd /opt/toolchain; V=$(ls lib/gcc/arm-none-eabi)
	tar cf - --exclude=./share --exclude="./bin/*gdb*" --exclude="./bin/*g++" --exclude="./bin/*c++" \
		--exclude="./bin/*gfortran" --exclude="./bin/*lto-dump" --exclude="./bin/*gstack*" \
		--exclude="./libexec/gcc/arm-none-eabi/$V/cc1plus" --exclude="./libexec/gcc/arm-none-eabi/$V/f951" \
		--exclude=./arm-none-eabi/include/c++ --exclude=./arm-none-eabi/lib/arm \
		--exclude="./lib/gcc/arm-none-eabi/$V/arm" --exclude="libstdc++*" --exclude="libsupc++*" \
		--exclude="libgfortran*" . | { mkdir /out/arm; tar xf - -C /out/arm; }
	for d in /out/arm/arm-none-eabi/lib/thumb/* /out/arm/lib/gcc/arm-none-eabi/$V/thumb/*; do
		case " $MULTILIBS " in *" ${d##*/} "*) ;; *) rm -rf "$d" ;; esac
	done
	cp /toolchain-info.txt /out/info-arm.txt
	arm-none-eabi-gcc -dumpversion > /out/major-arm'
MA=$(cut -d. -f1 "$CTX/major-arm") MC=$(cut -d. -f1 "$CTX/major-csky")
[ "$MA" = "$MC" ] || { echo "build-gcc: arm-none-eabi is GCC $MA, csky-elf GCC $MC: one major per image" >&2; exit 1; }
TAG=${TAG:-rfoundry/gcc$MA:$(date +%Y%m%d)$SUFFIX}

{
	echo "RadioFoundry firmware build image: GCC $MA for every board. /opt/csky-elf is $CSKY_IMAGE's toolchain"
	echo "without its manuals; /opt/arm-none-eabi is $ARM_IMAGE's, with C and LTO only and the multilibs"
	echo "thumb/{$(echo "$MULTILIBS" | tr ' ' ',')} only. Their own notes:"
	echo
	cat "$CTX/info-csky.txt"
	echo
	cat "$CTX/info-arm.txt"
} > "$CTX/toolchain-info.txt"
rm "$CTX"/info-* "$CTX"/major-*
"$ENGINE" build -t "$TAG" -f "$HERE/Dockerfile.gcc" "$CTX"

# Every multilib still resolves; a tree that lost one would link the default (ARM-mode) libraries instead
# shellcheck disable=SC2016
"$ENGINE" run --rm "$TAG" sh -euc '
	for f in "cortex-m4 fpv4-sp-d16 v7e-m+fp" "cortex-m7 fpv5-d16 v7e-m+dp" "cortex-m33 fpv5-sp-d16 v8-m.main+fp"; do
		set -- $f
		d=$(arm-none-eabi-gcc -mcpu=$1 -mfpu=$2 -mthumb -mfloat-abi=hard -print-multi-directory)
		[ "$d" = "thumb/$3/hard" ] && [ -f "/opt/arm-none-eabi/arm-none-eabi/lib/$d/libc_nano.a" ] ||
			{ echo "build-gcc: $1 resolves to $d" >&2; exit 1; }
	done
	arm-none-eabi-gcc --version | head -1; csky-elf-gcc --version | head -1'
echo "build-gcc: image $TAG"
