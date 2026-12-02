#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
#
# The rfoundry-usrp-bridge package (README.md): Architecture all, for AllStarLink 3 on Debian 12 (arm64 on a Raspberry
# Pi, amd64 elsewhere). Needs dpkg-deb only.
#
#   tools/usrp-bridge/build-deb.sh [OUTDIR]       writes OUTDIR/rfoundry-usrp-bridge_<version>_all.deb (default build)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
TOP=$(cd "$HERE/../.." && pwd)
OUT=${1:-$TOP/build}
# 0~git<commit date>.<hash>: sorts by commit date, below any 1.0 a release might take
VERSION="0~git$(git -C "$TOP" log -1 --format=%cd --date=format:%Y%m%d%H%M).$(git -C "$TOP" rev-parse --short=8 HEAD)"
ROOT=$OUT/rfoundry-usrp-bridge-deb
LIB=$ROOT/usr/lib/rfoundry-usrp-bridge
DOC=$ROOT/usr/share/doc/rfoundry-usrp-bridge
rm -rf "$ROOT"
umask 022
mkdir -p "$ROOT/DEBIAN" "$LIB" "$ROOT/lib/systemd/system" "$ROOT/etc/default" "$DOC"
sed "s/@VERSION@/$VERSION/" "$HERE/debian/control" > "$ROOT/DEBIAN/control"
cp "$HERE/debian/conffiles" "$ROOT/DEBIAN/"
install -m 755 "$HERE/debian/postinst" "$HERE/debian/prerm" "$HERE/debian/postrm" "$ROOT/DEBIAN/"
install -m 755 "$HERE/usrp_adpcm_bridge.py" "$TOP/tools/rfoundry_ppp.sh" "$LIB/"
install -m 644 "$HERE/rfoundry-ppp@.service" "$HERE/usrp-adpcm-bridge.service" "$ROOT/lib/systemd/system/"
install -m 644 "$HERE/usrp-adpcm-bridge.default" "$ROOT/etc/default/usrp-adpcm-bridge"
install -m 644 "$HERE/README.md" "$DOC/"
printf 'Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/\nUpstream-Name: RadioFoundry\nSource: https://github.com/RadioFoundry/RadioFoundry\n\nFiles: *\nCopyright: 2026 The RadioFoundry Authors\nLicense: MIT\n' > "$DOC/copyright"
sed -n '/^MIT License/,$p' "$TOP/LICENSE" | sed 's/^$/./; s/^/ /' >> "$DOC/copyright"
# A native package's changelog: this build's version and commit
printf 'rfoundry-usrp-bridge (%s) unstable; urgency=low\n\n  * Built from RadioFoundry %s.\n\n -- The RadioFoundry Authors <noreply@radiofoundry.org>  %s\n' \
	"$VERSION" "$(git -C "$TOP" rev-parse --short=8 HEAD)" "$(git -C "$TOP" log -1 --format=%cD)" | gzip -9n > "$DOC/changelog.gz"
chmod 644 "$DOC/changelog.gz"
DEB=$OUT/rfoundry-usrp-bridge_${VERSION}_all.deb
dpkg-deb --root-owner-group -Zxz --build "$ROOT" "$DEB" > /dev/null
rm -rf "$ROOT"
echo "$DEB"
