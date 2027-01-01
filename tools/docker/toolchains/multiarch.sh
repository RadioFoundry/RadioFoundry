#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
#
# Joins images of one toolchain, one per architecture and already in the registry, under one multi-platform tag. A
# host then pulls the image for its own architecture: an arm64 Mac runs its arm64 image natively instead of the amd64
# one under emulation ("The requested image's platform (linux/amd64) does not match the detected host platform").
# The sources' manifests are referenced, not rebuilt or copied: a host pulls exactly the image its source tag named.
#   tools/docker/toolchains/multiarch.sh TARGET SOURCE...
#   tools/docker/toolchains/multiarch.sh ghcr.io/radiofoundry/rfoundry-csky-gcc15:15.2.0-20261205 \
#       ghcr.io/radiofoundry/rfoundry-csky-gcc15:15.2.0-20261205-amd64 \
#       ghcr.io/radiofoundry/rfoundry-csky-gcc15:15.2.0-20261205-arm64
# Each SOURCE is one platform (as push.sh publishes them), no two the same. Prints
# TARGET@<digest>, the value for a platform's [toolchain] image. Needs docker buildx. Log in before and out after
# (docs/dev/ci-runners.md): the script never handles a credential.
set -eu
[ $# -ge 3 ] || { sed -n '5,15p' "$0"; exit 2; }
TARGET=$1; shift
case ${TARGET%%/*} in *.*|*:*|localhost) ;; *) echo "multiarch: $TARGET has no registry host" >&2; exit 2 ;; esac
docker buildx version > /dev/null 2>&1 || { echo "multiarch: needs docker buildx" >&2; exit 3; }

# The platforms of an image in the registry, one per line; an index's attestation entries (unknown/unknown) left out
platforms() {
	case $(docker buildx imagetools inspect --format '{{.Manifest.MediaType}}' "$1") in
	*index*|*manifest.list*)
		docker buildx imagetools inspect \
			--format '{{range .Manifest.Manifests}}{{.Platform.OS}}/{{.Platform.Architecture}}{{"\n"}}{{end}}' "$1" |
			grep -v '^unknown/' ;;
	*) docker buildx imagetools inspect --format '{{.Image.OS}}/{{.Image.Architecture}}{{"\n"}}' "$1" ;;
	esac
}

seen=""
for s in "$@"; do
	p=$(platforms "$s") || { echo "multiarch: can't read $s from its registry" >&2; exit 1; }
	[ "$(echo "$p" | wc -l)" -eq 1 ] || { echo "multiarch: $s is more than one platform: $(echo "$p" | tr '\n' ' ')" >&2; exit 1; }
	case " $seen " in *" $p "*) echo "multiarch: two sources are $p" >&2; exit 1 ;; esac
	seen="$seen $p"
	echo "multiarch: $s is $p"
done
docker buildx imagetools create -t "$TARGET" "$@"
got=$(platforms "$TARGET" | sort | tr '\n' ' ')
want=$(echo "${seen# }" | tr ' ' '\n' | sort | tr '\n' ' ')
[ "$got" = "$want" ] || { echo "multiarch: $TARGET is $got, not $want" >&2; exit 1; }
echo "$TARGET@$(docker buildx imagetools inspect --format '{{.Manifest.Digest}}' "$TARGET")"
