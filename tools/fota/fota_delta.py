#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""FOTA deltas (docs/spec/fota.md 6): a patch that turns the image running on the radio into a new one, applied on the
radio by core/fota/fota_delta.c.

  fota_delta.py make old.bin new.bin patch.rfod      write a patch
  fota_delta.py apply old.bin patch.rfod new.bin     apply one (the reference applier, for checks)

The raw stream is records of three varints (add, extra, seek): seek moves the old position, add bytes are old bytes
plus differences (mod 256), so code that only moved, with its addresses shifted, becomes mostly zeros; extra bytes are
new. The differences are taken from a prediction, not the old bytes: the patch carries the add map (where each add's old
bytes went), and calls and branches (Thumb-2 BL, B.W) and pointers into the old image in an add are predicted moved by it. The
differences go sparse, as pairs of a zero run and a literal run, so unchanged and moved code cost a few bytes. The
map follows the header, then the stream in LZ4 blocks of BLOCK raw bytes, each a u16 length and the block."""
import argparse
import bisect
import hashlib
import os
import struct
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
# stub/ only for this import: left on sys.path, it would let a later plain "import stubtool" find a tool its caller
# meant to load from its own checkout
_STUB = os.path.join(HERE, "..", "..", "stub")
sys.path.insert(0, _STUB)
try:
    import stubtool  # noqa: E402  (LZ4 block encoder and decoder)
finally:
    sys.path.remove(_STUB)

MAGIC = 0x444F4652  # "RFOD"
FORMAT = 1  # the delta format's version
HDR = struct.Struct("<IHHIIII32s32sII")  # the header before its CRC
HDR_SIZE = HDR.size + 4
BLOCK = 1024
K = 8  # bytes per index key
WAYS = 8  # old places kept per key
SLACK = 64  # bytes an extension runs on without improving


class DeltaError(Exception):
    pass


def _index(old):
    idx = {}
    for i in range(0, len(old) - K + 1):
        key = old[i:i + K]
        lst = idx.get(key)
        if lst is None:
            idx[key] = [i]
        elif len(lst) < WAYS:
            lst.append(i)
    return idx


def _exact(old, new, op, np_):
    n = 0
    lim = min(len(old) - op, len(new) - np_)
    while n + 32 <= lim and old[op + n:op + n + 32] == new[np_ + n:np_ + n + 32]:
        n += 32
    while n < lim and old[op + n] == new[np_ + n]:
        n += 1
    return n


def _extend(old, new, op, np_):
    """Length from (op, np_) that keeps the most of 2 x matches - length: runs on through scattered changes"""
    lim = min(len(old) - op, len(new) - np_)
    s = best = best_len = i = 0
    while i < lim:
        if old[op + i] == new[np_ + i]:
            s += 1
        i += 1
        if 2 * s - i > 2 * best - best_len:
            best, best_len = s, i
        elif i - best_len > SLACK:
            break
    return best_len


def diff(old, new):
    """Segments: ("add", old_offset, length) or ("extra", bytes)"""
    idx = _index(old)
    segs = []
    extra_from = 0
    i = 0
    disp = 0  # old - new offset of the last match: code that only moved continues there
    n = len(new)
    while i + K <= n:
        best_op = best_len = -1
        guess = i + disp
        if 0 <= guess <= len(old) - K and old[guess:guess + K] == new[i:i + K]:
            best_op, best_len = guess, _exact(old, new, guess, i)
        if best_len < 64:
            for op in idx.get(new[i:i + K], ()):
                ln = _exact(old, new, op, i)
                if ln > best_len:
                    best_op, best_len = op, ln
        if best_len < K + 4:
            i += 1
            continue
        ln = _extend(old, new, best_op, i)
        if extra_from < i:
            segs.append(("extra", new[extra_from:i]))
        segs.append(("add", best_op, ln))
        disp = best_op - i
        i += ln
        extra_from = i
    if extra_from < n:
        segs.append(("extra", new[extra_from:]))
    return segs


def varint(n):
    """Unsigned LEB128"""
    o = bytearray()
    while n >= 0x80:
        o.append(n & 0x7F | 0x80)
        n >>= 7
    o.append(n)
    return o


def zigzag(s):
    return 2 * s if s >= 0 else -2 * s - 1


def sparse(d):
    """Differences as pairs (zero run, literal run, literals); a literal run ends at 4 zeros or the end"""
    o = bytearray()
    i, n = 0, len(d)
    while i < n:
        z = i
        while z < n and d[z] == 0:
            z += 1
        j = d.find(b"\0\0\0\0", z)
        j = n if j < 0 else j
        o += varint(z - i) + varint(j - z) + d[z:j]
        i = j
    return o


MAP = struct.Struct("<III")  # old offset, new offset, length of one add
APP_HDR = struct.Struct("<IHHI")  # core/fota/fota_format.h: magic, version, size, app_start
APP_HDR_OFFSET = 0x400
APP_MAGIC = 0x48414652


def image_base(img):
    """The image's link address from its app header, 0 without one"""
    if len(img) >= APP_HDR_OFFSET + APP_HDR.size:
        f = APP_HDR.unpack_from(img, APP_HDR_OFFSET)
        if f[0] == APP_MAGIC:
            return f[3]
    return 0


class Map:
    """The add map: an old image address to the new one"""

    def __init__(self, entries, base):
        self.e = entries
        self.keys = [x[0] for x in entries]
        self.base = base

    def new_addr(self, a):
        o = a - self.base
        k = bisect.bisect_right(self.keys, o) - 1
        if k >= 0 and o < self.e[k][0] + self.e[k][2]:
            return self.base + self.e[k][1] + o - self.e[k][0]
        return None


def _bl_off(h1, h2):
    s = h1 >> 10 & 1
    i1 = 1 ^ (h2 >> 13 & 1) ^ s
    i2 = 1 ^ (h2 >> 11 & 1) ^ s
    off = s << 24 | i1 << 23 | i2 << 22 | (h1 & 0x3FF) << 12 | (h2 & 0x7FF) << 1
    return off - (1 << 25) if s else off


def _bl_enc(h2, off):
    off &= (1 << 25) - 1
    s = off >> 24
    j1 = 1 ^ (off >> 23 & 1) ^ s
    j2 = 1 ^ (off >> 22 & 1) ^ s
    return 0xF000 | s << 10 | (off >> 12 & 0x3FF), (h2 & 0xD000) | j1 << 13 | j2 << 11 | (off >> 1 & 0x7FF)


def predict(old, m, op, np_, ln):
    """The new bytes of one add (old offset op, new offset np_, ln bytes) as the map predicts them: the old bytes, with
    each BL's and B.W's target and each aligned pointer into the old image moved where the map says"""
    p = bytearray(old[op:op + ln])
    base, old_end = m.base, m.base + len(old)
    j = op & 1
    while j + 4 <= ln:
        o = op + j
        h1, h2 = old[o] | old[o + 1] << 8, old[o + 2] | old[o + 3] << 8
        if h1 & 0xF800 == 0xF000 and h2 & 0x9000 == 0x9000:  # BL, B.W
            t = m.new_addr(base + o + 4 + _bl_off(h1, h2))
            if t is not None:
                off = t - (base + np_ + j + 4)
                if -(1 << 24) <= off < 1 << 24:
                    p[j:j + 4] = struct.pack("<HH", *_bl_enc(h2, off))
            j += 4
            continue
        if o & 3 == 0:
            w = h1 | h2 << 16
            t = m.new_addr(w & ~1) if base <= w < old_end else None
            if t is not None:
                p[j:j + 4] = struct.pack("<I", t | (w & 1))
                j += 4
                continue
        j += 2
    return p


def make(old, new, block=BLOCK, base=None):
    segs = diff(old, new)
    base = image_base(old) if base is None else base
    entries = []
    np_ = 0
    for sg in segs:
        if sg[0] == "add":
            entries.append((sg[1], np_, sg[2]))
            np_ += sg[2]
        else:
            np_ += len(sg[1])
    entries.sort()
    m = Map(entries, base)
    raw = bytearray()
    old_pos = 0
    new_pos = 0
    k = 0
    while k < len(segs):
        add_off, add_len = old_pos, 0
        if segs[k][0] == "add":
            _, add_off, add_len = segs[k]
            k += 1
        extra = bytearray()
        while k < len(segs) and segs[k][0] == "extra":
            extra += segs[k][1]
            k += 1
        raw += varint(add_len) + varint(len(extra)) + varint(zigzag(add_off - old_pos))
        old_pos = add_off
        pr = predict(old, m, old_pos, new_pos, add_len)
        raw += sparse(bytes((new[new_pos + j] - pr[j]) & 0xFF for j in range(add_len)))
        old_pos += add_len
        new_pos += add_len
        raw += extra
        new_pos += len(extra)
    assert new_pos == len(new)
    body = bytearray()
    for at in range(0, len(raw), block):
        c = bytes(stubtool.lz4_encode(bytes(raw[at:at + block])))
        if len(c) > 0xFFFF:
            raise DeltaError("block does not compress into 64 KB")
        body += struct.pack("<H", len(c)) + c
    hdr = HDR.pack(MAGIC, FORMAT, HDR_SIZE, len(old), len(new), block, len(raw), hashlib.sha256(old).digest(),
                   hashlib.sha256(new).digest(), base, len(entries))
    mp = b"".join(MAP.pack(*e) for e in entries)
    return hdr + struct.pack("<I", zlib.crc32(hdr)) + mp + bytes(body)


def header(patch):
    if len(patch) < HDR_SIZE:
        raise DeltaError("short patch")
    f = HDR.unpack_from(patch)
    if f[0] != MAGIC or f[1] != FORMAT or f[2] != HDR_SIZE:
        raise DeltaError("not an RFOD v1 patch")
    if zlib.crc32(patch[:HDR.size]) != struct.unpack_from("<I", patch, HDR.size)[0]:
        raise DeltaError("header CRC")
    return {"old_len": f[3], "new_len": f[4], "block": f[5], "raw_len": f[6], "old_sha": f[7], "new_sha": f[8],
            "base": f[9], "map_n": f[10]}


def apply(old, patch):
    h = header(patch)
    if h["old_len"] > len(old) or hashlib.sha256(old[:h["old_len"]]).digest() != h["old_sha"]:
        raise DeltaError("patch is for another image")
    at = HDR_SIZE + MAP.size * h["map_n"]
    if at > len(patch):
        raise DeltaError("short map")
    m = Map([MAP.unpack_from(patch, HDR_SIZE + MAP.size * k) for k in range(h["map_n"])], h["base"])
    raw = bytearray()
    while len(raw) < h["raw_len"]:
        (cl,) = struct.unpack_from("<H", patch, at)
        at += 2
        raw += stubtool.lz4_block(patch[at:at + cl], min(h["block"], h["raw_len"] - len(raw)))
        at += cl
    if at != len(patch):
        raise DeltaError("bytes after the stream")
    new = bytearray()
    op = 0
    rp = [0]

    def vint():
        v = sh = 0
        while True:
            if rp[0] >= len(raw) or sh > 28:
                raise DeltaError("bad varint")
            b = raw[rp[0]]
            rp[0] += 1
            v |= (b & 0x7F) << sh
            sh += 7
            if not b & 0x80:
                return v

    while rp[0] < len(raw):
        add, extra, z = vint(), vint(), vint()
        op += z >> 1 if not z & 1 else -(z >> 1) - 1
        if op < 0 or add > len(old) - op:
            raise DeltaError("record outside the old image")
        end = op + add
        pr = predict(old, m, op, len(new), add)
        while op < end:
            zr = vint()
            if zr > end - op:
                raise DeltaError("zero run past the add")
            new += pr[op + add - end:op + add - end + zr]
            op += zr
            lit = vint()
            if lit > end - op or rp[0] + lit > len(raw):
                raise DeltaError("literal run past the add")
            new += bytes((pr[op + add - end + j] + raw[rp[0] + j]) & 0xFF for j in range(lit))
            rp[0] += lit
            op += lit
        if rp[0] + extra > len(raw):
            raise DeltaError("extra past the stream")
        new += raw[rp[0]:rp[0] + extra]
        rp[0] += extra
    if len(new) != h["new_len"] or hashlib.sha256(new).digest() != h["new_sha"]:
        raise DeltaError("result does not match")
    return bytes(new)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    m = sub.add_parser("make")
    m.add_argument("old")
    m.add_argument("new")
    m.add_argument("patch")
    a = sub.add_parser("apply")
    a.add_argument("old")
    a.add_argument("patch")
    a.add_argument("new")
    args = ap.parse_args(argv)
    if args.cmd == "make":
        old, new = open(args.old, "rb").read(), open(args.new, "rb").read()
        p = make(old, new)
        open(args.patch, "wb").write(p)
        print(f"{args.patch}: {len(p)} bytes for a {len(new)}-byte image ({100 * len(p) / max(1, len(new)):.1f} %)")
    else:
        new = apply(open(args.old, "rb").read(), open(args.patch, "rb").read())
        open(args.new, "wb").write(new)
    return 0


if __name__ == "__main__":
    sys.exit(main())
