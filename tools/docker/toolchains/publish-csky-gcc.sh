#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
#
# Publishes this host's architecture's C-SKY image: builds it (build-csky-gcc.sh), checks that it builds every csky
# board's firmware byte for byte as the pinned image does (csky-firmware-sums.sh), and pushes it (push.sh) as
# REPO:TAG-amd64 or REPO:TAG-arm64. Run it once on an x86_64 host and once on an arm64 host (an Apple silicon Mac is
# one), then join the two under REPO:TAG:
#   tools/docker/toolchains/publish-csky-gcc.sh [--no-check] REPO [TAG]
#   tools/docker/toolchains/publish-csky-gcc.sh ghcr.io/radiofoundry/rfoundry-csky-gcc15 15.2.0-20261205
#   tools/docker/toolchains/multiarch.sh ghcr.io/radiofoundry/rfoundry-csky-gcc15:15.2.0-20261205 \
#       ghcr.io/radiofoundry/rfoundry-csky-gcc15:15.2.0-20261205-amd64 \
#       ghcr.io/radiofoundry/rfoundry-csky-gcc15:15.2.0-20261205-arm64
# and pin what multiarch.sh prints in platform/hrc7000/platform.toml [toolchain] image. TAG defaults to
# <[toolchain] version>-<yyyymmdd>, as the Arm images are tagged (README.md). The csky-image workflow does the same on
# GitHub's runners (docs/dev/ci-runners.md).
#
# --no-check skips comparing with the pinned image and prints the new image's sums instead, for the first image of a
# new [toolchain] version (whose sums differ from the old compiler's); pass those sums as EXPECT=<file> on the second
# host so the two architectures are still checked against each other. SRC=<local image> skips the build and publishes
# that image. EXPECT=<file> takes the expected sums from a file (csky-firmware-sums.sh's output on the same commit)
# instead of building with the pinned image here, which on a host of the other architecture runs under emulation.
# Refuses a REPO:TAG-<arch> that is already in the registry. Uses docker. Log in before and out after
# (docs/dev/ci-runners.md): the script never handles a credential.
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
usage() { sed -n '5,24p' "$0" >&2; exit 2; }
CHECK=1
while [ $# -gt 0 ]; do
	case $1 in
	--no-check) CHECK=0; shift ;;
	-h|--help) sed -n '5,24p' "$0"; exit 0 ;;
	--) shift; break ;;
	-*) usage ;;
	*) break ;;
	esac
done
[ $# -eq 1 ] || [ $# -eq 2 ] || usage
if [ "$CHECK" = 0 ] && [ -n "${EXPECT:-}" ]; then
	echo "publish: can't use --no-check with EXPECT" >&2
	exit 2
fi
GV=$("$ROOT/tools/platform_toolchain.sh" hrc7000 version)
REPO=$1 TAG=${2:-$GV-$(date -u +%Y%m%d)}
case ${REPO%%/*} in *.*|*:*|localhost) ;; *) echo "publish: $REPO has no registry host" >&2; exit 2 ;; esac
case ${REPO##*/} in *:*|*@*) echo "publish: $REPO has a tag; give it as TAG" >&2; exit 2 ;; esac
printf '%s' "$TAG" | grep -Eqx '[A-Za-z0-9][A-Za-z0-9._-]{0,100}' || { echo "publish: $TAG isn't a tag" >&2; exit 2; }
case $(uname -m) in arm64|aarch64) ARCH=arm64 ;; x86_64|amd64) ARCH=amd64 ;; *) echo "publish: no images for $(uname -m)" >&2; exit 3 ;; esac
# The joined tag is REPO:TAG, so this architecture's own needs its name on amd64 too
DEST=$REPO:$TAG-$ARCH
# Only the registry's "not found" means the tag is free: any other answer (no login, no network) stops here
if out=$(docker buildx imagetools inspect "$DEST" 2>&1); then
	echo "publish: $DEST is already in the registry; pick another TAG" >&2
	exit 1
fi
case $out in
*": not found"*) ;;
*) echo "publish: can't tell whether $DEST is in the registry: $out" >&2; exit 1 ;;
esac

if [ -n "${SRC:-}" ]; then
	docker image inspect "$SRC" > /dev/null 2>&1 || { echo "publish: no image $SRC here" >&2; exit 1; }
else
	# build-csky-gcc.sh's own name for it when TAG is the default
	SRC=rfoundry/csky-gcc${GV%%.*}:$TAG$([ "$ARCH" = amd64 ] || echo "-$ARCH")
	RFOUNDRY_ENGINE=docker TAG=$SRC "$HERE/build-csky-gcc.sh"
fi
a=$(docker image inspect -f '{{.Architecture}}' "$SRC")
[ "$a" = "$ARCH" ] || { echo "publish: $SRC is $a, this host $ARCH" >&2; exit 1; }

SUMS=$(mktemp)
trap 'rm -f "$SUMS" "$SUMS.pin"' EXIT
"$HERE/csky-firmware-sums.sh" "$SRC" > "$SUMS"
[ -s "$SUMS" ] || { echo "publish: no sums for $SRC" >&2; exit 1; }
if [ "$CHECK" = 1 ]; then
	if [ -n "${EXPECT:-}" ]; then
		cp "$EXPECT" "$SUMS.pin"
	else
		"$HERE/csky-firmware-sums.sh" "$("$ROOT/tools/platform_toolchain.sh" hrc7000 image)" > "$SUMS.pin"
	fi
	[ -s "$SUMS.pin" ] || { echo "publish: no sums for the pinned image" >&2; exit 1; }
	if ! diff -u "$SUMS.pin" "$SUMS" >&2; then
		echo "publish: $SRC builds other firmware than the pinned image (- pinned, + $SRC); not pushed" >&2
		exit 1
	fi
	echo "publish: $SRC builds the same firmware as the pinned image ($(wc -l < "$SUMS" | tr -d ' ') images)"
else
	echo "publish: $SRC firmware sums (pinned image check skipped):"
	cat "$SUMS"
fi
RFOUNDRY_ENGINE=docker "$HERE/push.sh" "$SRC" "$REPO" "$TAG-$ARCH"
echo "publish: $DEST"
