#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
#
# Builds every board on the csky toolchain in a C-SKY image (../csky-toolchain/run.sh) and prints the SHA-256 of each
# firmware image, one "<sum>  <board>/<file>" line per .bin, sorted. Two images that build the same code print the
# same lines: publish-csky-gcc.sh compares a new image's sums with the pinned image's before pushing it.
#   tools/docker/toolchains/csky-firmware-sums.sh IMAGE > sums.txt
# What the firmware says about its own build (version, dirty flag, release, source, time) is fixed, so a commit or an
# edit to the docs between two runs, a dirty tree or a build an hour later prints the same sums: they change only with
# the code and the compiler. The trees go to build/csky-sums/, removed afterwards. Exit status 3 when Docker or the
# image isn't there (run.sh's), 1 when a build fails.
set -eu
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
[ $# -eq 1 ] || { sed -n '5,11p' "$0"; exit 2; }
IMG=$1
cd "$ROOT"
BOARDS=$(python3 tools/boards.py list --toolchain csky)
[ -n "$BOARDS" ] || { echo "firmware-sums: no board on the csky toolchain" >&2; exit 1; }
OUT=build/csky-sums/$$
mkdir -p "$OUT"
trap 'rm -rf "$ROOT/$OUT"; rmdir "$ROOT/build/csky-sums" 2>/dev/null || true' EXIT
# the stamps: the Makefile's "Firmware version" and "Where the build came from"; 1767225600 is 2026-01-01
for b in $BOARDS; do
	echo "firmware-sums: $b in $IMG" >&2
	rc=0
	RFOUNDRY_CSKY_IMAGE=$IMG tools/docker/csky-toolchain/run.sh make BOARD="$b" BUILD="$OUT/$b" \
		GITVERSION=00000000 GITDIRTY= RELEASE= RFOUNDRY_GIT_TIME=1767225600 BUILD_SOURCE=local BUILD_SOURCE_REPO=none \
		> "$OUT.$b.log" 2>&1 || rc=$?
	if [ "$rc" != 0 ]; then
		tail -20 "$OUT.$b.log" >&2
		rm -f "$OUT.$b.log"
		exit "$([ "$rc" = 3 ] && echo 3 || echo 1)"
	fi
	rm -f "$OUT.$b.log"
done
(cd "$OUT" && for f in */*.bin; do
	s=$(sha256sum "$f" 2>/dev/null || shasum -a 256 "$f")
	echo "${s%% *}  $f"
done) | sort -k2
