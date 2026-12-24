#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""FOTA deltas end to end: tools/fota/fota_delta.py makes patches between pairs of images (code moved, bytes changed,
grown, shrunk, unrelated) and the radio's applier (fotaDeltaSim, core/fota/fota_delta.c) must rebuild the new image
exactly; the reference applier must agree. Code full of calls and pointers, relinked after an insert, must give a
small patch (the add map's prediction), and data that only looks like them must still rebuild exactly. Tiny blocks split every record, varint and run across block boundaries.
Damaged patches (any header byte, truncation, a flipped stream byte) must be refused or rebuild something the final
hash check rejects, never break a flash rule. Usage: fota_delta_check.py ./fotaDeltaSim [OLD NEW]... (real image pairs)"""
import hashlib
import os
import random
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools", "fota"))
import fota_delta  # noqa: E402

SIM = sys.argv[1] if len(sys.argv) > 1 else "./fotaDeltaSim"
IMAGES = sys.argv[2:]
failures = 0


def check(cond, msg):
    global failures
    if not cond:
        failures += 1
        print("FAIL", msg)


def code_like(r, n):
    """Bytes with the repeats of code: a few hundred distinct words, little-endian addresses"""
    words = [r.randrange(1 << 32) for _ in range(300)]
    b = bytearray()
    while len(b) < n:
        b += words[r.randrange(len(words))].to_bytes(4, "little")
        if r.random() < 0.1:
            b += (0x08000000 + r.randrange(1 << 20) * 4).to_bytes(4, "little")
    return bytes(b[:n])


BASE = 0x08000000


def program(r, n, span=None):
    """Items of a Thumb program: halfwords, BL / B.W to an item, pointers to an item, and data that looks like a BL"""
    items = []
    span = span or n
    for _ in range(n):
        k = r.random()
        if k < 0.15:
            items.append(("bl", r.randrange(span)))
        elif k < 0.2:
            items.append(("bw", r.randrange(span)))
        elif k < 0.3:
            items.append(("ptr", r.randrange(span), r.randrange(2)))
        elif k < 0.32:
            items.append(("raw", bytes([r.randrange(256), 0xF0 | r.randrange(8), r.randrange(256), 0xD0 | r.randrange(48)])))
        elif k < 0.34:
            items.append(("raw", (BASE + r.randrange(1 << 20)).to_bytes(4, "little")))  # a word that looks like a pointer
        else:
            h = r.randrange(0x10000)
            items.append(("raw", (h if h & 0xF800 != 0xF000 else h ^ 0x8000).to_bytes(2, "little")))
    return items


def link(items):
    """The image of items at BASE: calls and pointers aimed at their items' addresses"""
    at, pos = 0, []
    for it in items:
        if it[0] == "ptr" and at & 2:
            at += 2  # a NOP pads the pointer to a word
        pos.append(at)
        at += len(it[1]) if it[0] == "raw" else 4
    b = bytearray()
    for it, a in zip(items, pos):
        if len(b) < a:
            b += b"\x00\xbf"
        if it[0] == "raw":
            b += it[1]
        elif it[0] == "ptr":
            b += ((BASE + pos[it[1]]) | it[2]).to_bytes(4, "little")
        else:
            h1, h2 = fota_delta._bl_enc(0xD000 if it[0] == "bl" else 0x9000, pos[it[1]] - a - 4)
            b += h1.to_bytes(2, "little") + h2.to_bytes(2, "little")
    return bytes(b)


def run_sim(old, patch, tmp, blk=None):
    po, pp, pn = (os.path.join(tmp, x) for x in ("old", "patch", "new"))
    open(po, "wb").write(old)
    open(pp, "wb").write(patch)
    if os.path.exists(pn):
        os.remove(pn)
    args = [SIM, po, pp, pn] + ([str(blk)] if blk else [])
    r = subprocess.run(args, capture_output=True, text=True)
    return r.returncode, (open(pn, "rb").read() if r.returncode == 0 else None), r.stderr


def pairs(r):
    old = code_like(r, 200_000)
    moved = bytearray(old)
    moved[50_000:50_000] = code_like(r, 777)  # inserted code: later addresses shift
    for k in range(51_000, len(moved) - 4, 64):
        moved[k] = (moved[k] + 0x10) & 0xFF
    yield "inserted code", old, bytes(moved)
    changed = bytearray(old)
    for _ in range(200):
        changed[r.randrange(len(changed))] = r.randrange(256)
    yield "scattered bytes", old, bytes(changed)
    yield "grown", old, old + code_like(r, 30_000)
    yield "shrunk", old, old[:120_001]
    yield "unrelated", old, code_like(random.Random(99), 90_000)
    yield "same", old, old
    yield "one byte", b"\x01" * 40, b"\x02"
    yield "from nothing", b"", old
    yield "sparse runs", old, bytes(b ^ (1 if k % 7 == 0 or k % 1000 < 3 else 0) for k, b in enumerate(old))


def edited(r, old):
    """old with a few random inserts, deletes and changed bytes"""
    b = bytearray(old)
    for _ in range(r.randrange(1, 12)):
        at = r.randrange(len(b))
        kind = r.randrange(3)
        if kind == 0:
            b[at:at] = code_like(r, r.randrange(1, 400))
        elif kind == 1:
            del b[at:at + r.randrange(1, 400)]
        else:
            for k in range(at, min(len(b), at + r.randrange(1, 40))):
                b[k] = r.randrange(256)
    return bytes(b)


def main():
    r = random.Random(7)
    with tempfile.TemporaryDirectory() as tmp:
        for name, old, new in pairs(r):
            p = fota_delta.make(old, new)
            check(fota_delta.apply(old, p) == new, f"{name}: reference applier")
            code, got, err = run_sim(old, p, tmp)
            check(code == 0 and got == new, f"{name}: radio applier exit {code} {err.strip()}")
            print(f"  {name}: {len(new)} bytes, patch {len(p)}")
        # Random edits, the radio's applier against the reference one
        for k in range(20):
            new = edited(r, old)
            p = fota_delta.make(old, new)
            check(fota_delta.apply(old, p) == new, f"edit {k}: reference applier")
            check(run_sim(old, p, tmp)[:2] == (0, new), f"edit {k}: radio applier")
        # Relinked code: an insert moves every call across it and every pointer above it, the map predicts them
        items = program(r, 20_000)
        old = link(items)
        for ins in (2, 40, 1002):
            n_in = ins // 2

            def moved(it):
                if it[0] == "raw" or it[1] < 10_000:
                    return it
                return (it[0], it[1] + n_in) + it[2:]

            new = link([moved(it) for it in items[:10_000]] + program(r, n_in, len(items)) +
                       [moved(it) for it in items[10_000:]])
            p = fota_delta.make(old, new, base=BASE)
            check(fota_delta.apply(old, p) == new, f"relinked +{ins}: reference applier")
            check(run_sim(old, p, tmp)[:2] == (0, new), f"relinked +{ins}: radio applier")
            check(len(p) < 400 + 2 * ins, f"relinked +{ins}: patch {len(p)} bytes for a {len(new)}-byte image")
            print(f"  relinked +{ins}: {len(new)} bytes, patch {len(p)} (without the map's pointers "
                  f"{len(fota_delta.make(old, new, base=0))})")
            for k in range(6):
                e = edited(r, new)
                for b in (BASE, 0):
                    p = fota_delta.make(old, e, base=b)
                    check(fota_delta.apply(old, p) == e, f"relinked edit {k} base {b:#x}: reference applier")
                    check(run_sim(old, p, tmp)[:2] == (0, e), f"relinked edit {k} base {b:#x}: radio applier")
        # Records, varints and runs cut at every place by tiny blocks
        small = code_like(r, 3000)
        snew = bytearray(small)
        snew[100:100] = b"\x55" * 300  # a long varint
        for k in range(500, 2900, 37):
            snew[k] ^= 0x21
        snew = bytes(snew)
        # and calls and pointers cut by tiny blocks: the prediction reads old flash, not the block
        prog = program(r, 1500)
        lo, ln_ = link(prog), link(prog[:700] + program(r, 5, 1500) + prog[700:])
        for blk in (1, 2, 3, 5, 7, 13, 64, 100):
            for name, o, n, b in (("bytes", small, snew, 0), ("code", lo, ln_, BASE)):
                p = fota_delta.make(o, n, block=blk, base=b)
                check(fota_delta.apply(o, p) == n, f"{name} in {blk}-byte blocks: reference applier")
                code, got, err = run_sim(o, p, tmp)
                check(code == 0 and got == n, f"{name} in {blk}-byte blocks: radio applier exit {code} {err.strip()}")
        # A small block buffer: patches with bigger blocks are refused, matching ones apply
        old = code_like(r, 50_000)
        new = old[:20_000] + code_like(r, 3000) + old[20_000:]
        p = fota_delta.make(old, new, block=512)
        check(run_sim(old, p, tmp, 512)[:2] == (0, new), "512-byte blocks in a 512-byte buffer")
        check(run_sim(old, fota_delta.make(old, new), tmp, 512)[0] == 1, "1 KB blocks refused by a 512-byte buffer")
        for a, b in zip(IMAGES[::2], IMAGES[1::2]):
            io, inew = open(a, "rb").read(), open(b, "rb").read()
            for name, o in ((f"{os.path.basename(a)} to {os.path.basename(b)}", io), (f"nothing to {os.path.basename(b)}", b"")):
                p = fota_delta.make(o, inew)
                check(fota_delta.apply(o, p) == inew, f"{name}: reference applier")
                code, got, err = run_sim(o, p, tmp)
                check(code == 0 and got == inew, f"{name}: radio applier exit {code} {err.strip()}")
                print(f"  {name}: {len(inew)} bytes, patch {len(p)}")
        # Damage: refused, or a result whose hash the transfer's check rejects; never a flash rule break
        p = fota_delta.make(old, new)
        want = hashlib.sha256(new).digest()
        cases = [("truncated", p[:-1]), ("longer", p + b"\0")]
        for k in range(fota_delta.HDR_SIZE):
            q = bytearray(p)
            q[k] ^= 0x40
            cases.append((f"header byte {k}", bytes(q)))
        for _ in range(60):
            q = bytearray(p)
            q[r.randrange(fota_delta.HDR_SIZE, len(q))] ^= 1 << r.randrange(8)
            cases.append(("stream bit", bytes(q)))
        for name, q in cases:
            code, got, err = run_sim(old, q, tmp)
            check(code in (0, 1), f"{name}: exit {code} {err.strip()}")
            if name.startswith("header") or name in ("truncated", "longer"):
                check(code == 1, f"{name}: refused")
            elif code == 0:
                check(hashlib.sha256(got).digest() != want or got == new, f"{name}: hash catches it")
    print(f"fota_delta_check: {failures} failures")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
