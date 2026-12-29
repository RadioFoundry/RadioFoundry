# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Release manifests: one small JSON file per firmware image (docs/dev/release.md "Release artifacts").

    {
      "format": "rfoundry-release/1",
      "board": "dm1701", "board_name": "Baofeng DM-1701",
      "version": "v26.11", "git": "5f034440", "git_full": "5f03444...",
      "image": {"file": "rfoundry-dm1701-v26.11.bin", "size": 220780, "sha256": "..."},
      "ranges": [{"addr": "0x0800C000", "size": 220780}],
      "sectors": [3, 4, 5, 6],
      "codec": {"included": false, "profile": "dm1701-v0206-csv-s11", "sectors": [10, 11],
                "windows": [{"addr": "0x080E3A74", "size": 66076}, {"addr": "0x080D19F0", "size": 73858},
                            {"addr": "0x080FFF80", "size": 128}],
                "keep_supported": true},
      "features": "FM,SUBTONE,DMR,...",
      "toolchain": "arm-none-eabi-gcc 15.2.rel1"
    }

A release image never includes the codec ("included": false); verify() refuses one whose ranges reach into a codec
sector, so "keep the radio's codec" can never be undone by the image itself.

The image is one range, the application at the board's base. (Releases made while the DM-1701's codec code sat in
sectors 7 and 8 carried its read-only data in sector 9 as a second range; they also name the codec profile from before
the codec moved, "dm1701-v0206-csv", so verify() refuses them: docs/spec/codec-placement.md.)
"""
import hashlib
import json
import struct

from . import boards, names

FORMAT = "rfoundry-release/1"
LEGACY_FORMATS = ("odr-release/1",)       # manifests written before the project was renamed: the same layout


class ManifestError(Exception):
    pass


def _hex(a):
    return "0x%08X" % a


def _int(v):
    return int(v, 0) if isinstance(v, str) else int(v)


def image_name(board_id, version, ext="bin"):
    return names.release_name(board_id, version, ext)


def codec_conflicts(board, lo, hi):
    """The codec sectors [lo, hi) must stay out of: all of them on a board that keeps the codec across updates; on one
    that merges it on every flash only the sectors where [lo, hi) would overlap a codec window itself."""
    secs = board.codec_sectors()
    if not board.keep_codec_supported:
        if not any(lo < a + n and hi > a for a, n in board.codec.windows):
            return []
    return [s.index for s in secs if s.overlaps(lo, hi)]


def generate(board, image, version, git_full, features="", toolchain="", file_name=None):
    """The manifest dict for a codec-less raw image linked at board.app_base."""
    lo, hi = board.app_base, board.app_base + len(image)
    if not image:
        raise ManifestError("empty image")
    if hi > board.flash_end:
        raise ManifestError("image ends at 0x%08X, past the end of flash 0x%08X" % (hi, board.flash_end))
    hit = codec_conflicts(board, lo, hi)
    if hit:
        raise ManifestError("the image (0x%08X..0x%08X) reaches into codec sector(s) %s: the linker script must keep "
                            "the application out of them" % (lo, hi, hit))
    rs = [(lo, len(image))]
    whole = image
    secs = sorted({s.index for a, n in rs for s in board.sectors_for(a, a + n)})
    return {
        "format": FORMAT,
        "board": board.id,
        "board_name": board.name,
        "version": version,
        "git": git_full[:8],
        "git_full": git_full,
        "image": {
            "file": file_name or image_name(board.id, version),
            "size": len(whole),
            "sha256": hashlib.sha256(whole).hexdigest(),
        },
        "ranges": [{"addr": _hex(a), "size": n} for a, n in rs],
        "sectors": secs,
        "codec": {
            "included": False,
            "profile": board.codec.id,
            "sectors": [s.index for s in board.codec_sectors()],
            "windows": [{"addr": _hex(a), "size": n} for a, n in board.codec.windows],
            "keep_supported": board.keep_codec_supported,
        },
        "features": features,
        "toolchain": toolchain,
    }


def dumps(manifest):
    return json.dumps(manifest, indent=2, sort_keys=False) + "\n"


def load(path):
    with open(path, "r", encoding="utf-8") as f:
        try:
            return json.load(f)
        except ValueError as e:
            raise ManifestError("%s is not valid JSON: %s" % (path, e))


def ranges(manifest):
    """[(addr, size), ...] as integers."""
    return [(_int(r["addr"]), _int(r["size"])) for r in manifest.get("ranges", [])]


def segments(manifest, image):
    """Cut the image file into (addr, bytes) segments by the manifest's ranges (the file is the ranges' bytes in
    order)."""
    out, pos = [], 0
    for addr, size in ranges(manifest):
        out.append((addr, image[pos:pos + size]))
        pos += size
    return out


APP_NEED_AT = 28               # vector table entries 7 and 8: APP_MARK, then SRAM KB << 16 | flash KB (app_need.h)
APP_MARK = 0x50414652


def check_bl2(board, image):
    """On a board whose install image starts with the BL2, refuse the application alone: at app_base it would overwrite
    the BL2, and the radio would not start. The flash end in its vector table less its length is where it was linked,
    so a build from before the board had a BL2, linked at app_base itself, still passes."""
    if board.bl2 is None or len(image) < APP_NEED_AT + 8:
        return
    mark, need = struct.unpack_from("<II", image, APP_NEED_AT)
    if mark == APP_MARK and board.rom_base + (need & 0xFFFF) * 1024 - len(image) >= board.app_base + board.bl2[0]:
        raise ManifestError("this file is the application alone, without the bootloader the %s starts it with: use the "
                            "install image, rfoundry_%s_install.bin. Nothing was written" % (board.name, board.id))


def check_names(board, image):
    """Refuse an image that names another radio (boards.named_in). One that names none is not judged."""
    named = boards.named_in(image)
    if named and board not in named:
        raise ManifestError("this image is for the %s, not for the %s. Nothing was written"
                            % (" or ".join(b.name for b in named), board.name))


def verify(manifest, image, board_id=None):
    """Check a manifest against its image and (optionally) the board the radio is. Returns the Board. Raises
    ManifestError with a plain explanation."""
    if manifest.get("format") != FORMAT and manifest.get("format") not in LEGACY_FORMATS:
        raise ManifestError("unknown manifest format %r (this rfoundry reads %s; update rfoundry)"
                            % (manifest.get("format"), FORMAT))
    try:
        board = boards.get(manifest.get("board"))
    except KeyError as e:
        raise ManifestError(str(e))
    if board_id is not None and boards.get(board_id).id != board.id:
        raise ManifestError("this image is for the %s, but the radio is a %s: refusing"
                            % (board.name, boards.get(board_id).name))
    img = manifest.get("image") or {}
    if _int(img.get("size", -1)) != len(image):
        raise ManifestError("the image is %d bytes, the manifest says %s" % (len(image), img.get("size")))
    got = hashlib.sha256(image).hexdigest()
    if got != img.get("sha256"):
        raise ManifestError("the image's SHA-256 is %s, the manifest says %s: the download is damaged or the files "
                            "don't belong together" % (got, img.get("sha256")))
    rs = ranges(manifest)
    if not rs or sum(n for _, n in rs) != len(image):
        raise ManifestError("the manifest's ranges don't add up to the image size")
    if len(rs) != 1:
        raise ManifestError("the image lists %d flash ranges; a release image is one, the application (an image from "
                            "before the codec moved: use the rfoundry of its release)" % len(rs))
    if rs[0][0] != board.app_base:
        raise ManifestError("the first range starts at 0x%08X, not at the application base 0x%08X"
                            % (rs[0][0], board.app_base))
    for addr, n in rs:
        if addr < board.app_base or addr + n > board.flash_end:
            raise ManifestError("range 0x%08X+0x%X is outside the application flash" % (addr, n))
        for lo, hi in board.protected:
            if addr < hi and addr + n > lo:
                raise ManifestError("range 0x%08X+0x%X overlaps the bootloader" % (addr, n))
        hit = codec_conflicts(board, addr, addr + n)
        if hit and not (manifest.get("codec") or {}).get("included"):
            raise ManifestError("range 0x%08X+0x%X reaches into codec sector(s) %s" % (addr, n, hit))
    codec = manifest.get("codec") or {}
    if codec.get("profile") and codec["profile"] != board.codec.id:
        raise ManifestError("the image expects codec profile %s; this rfoundry knows %s for the %s (an older release "
                            "needs the rfoundry of its release, a newer one a newer rfoundry)"
                            % (codec["profile"], board.codec.id, board.name))
    check_names(board, image)
    check_bl2(board, image)
    return board


def for_dev_build(board, image, version="dev"):
    """A manifest for a local build without one (rfoundry flash build/dm1701/rfoundry_dm1701.bin --board dm1701). Its
    build_options are the ones the image's board name gives (#941)."""
    m = generate(board, image, version, "0" * 40)
    m["git"] = "unknown"
    m["dev_build"] = True
    opts = board.options_in_image(image)
    if opts:
        m["build_options"] = opts
    return m


def sha256sums_line(path_name, data):
    return "%s  %s\n" % (hashlib.sha256(data).hexdigest(), path_name)
