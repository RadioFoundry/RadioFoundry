#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""
dstartool: D-STAR DV on the bench, written apart from core/dstar on tools/dstar_ref.py (the reference header coding
and frame packing), so a bench run checks the firmware against a second implementation of the JARL D-STAR standard
(chapter 4.1, chapter 6, appendices 1 and 2).

    dstartool.py gen OUT.dibits --my CALL [--suffix S] [--ur CQCQCQ] [--rpt1 R] [--rpt2 R] [--repeater] [--msg TEXT]
                     [--frames 63] [--preamble 640] [--late] [--invert] [--voice-file F] [--disc OUT.raw [--rate HZ]]
    dstartool.py decode IN [--unpacked | --records | --disc --rate HZ --full HZ] [--json]
    dstartool.py --self-test

gen writes one transmission as the bench's symbols: the 1010 preamble, the frame sync, the coded header, voice frames
(the standard's silence frame, or 9-byte frames from --voice-file) each with its data frame (the resync pattern every
21st, else slow data: the message in even superframes, the header again in odd ones), and the end pattern in the last
frame's data place. One bit a symbol, packed four a byte with the first in bits 7-6: a 1 is dibit 01 (the positive
outer level), a 0 is dibit 11 (the negative one), so `fsk4_bench.py tx --baud 4800 --dev 1200` sends it with a 1 as
+1200 Hz. --late leaves the frame sync and the header out (a late entry: the header comes from the slow data only),
--invert flips every bit (a receiver with the other polarity). --disc also writes the GMSK signal (BT 0.5) as a
discriminator would give it: int16 samples, 8000 Hz at full scale.

decode reads a transmission back: packed dibits (as `fsk4_bench.py rx --out` writes them; the sign of a symbol is its
bit), one symbol a byte with --unpacked, the bench receiver's records with --records, or with --disc a raw
discriminator capture (`fsk4_bench.py disc`: int16 LE, --rate samples a second, --full Hz at full scale), which also
gives the deviation of a run of equal bits and the carrier's offset. It prints the header (from the coded header, or
from the slow data), the message, the frames counted, how the transmission ended and the polarity found (-1: every
bit inverted). Exit code 0 when a transmission was found, else 1.

Pure Python, no radio and no bench needed.
"""
import argparse
import array
import json
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import dstar_ref as R  # noqa: E402

BAUD = 4800
DEV_HZ = 1200               # the deviation of a long run of one value (modulation index 0.5)
BT = 0.5
PREAMBLE = 640              # bits of 1010 ahead of the frame sync, as the firmware sends (dstar_engine.h)
SUPERFRAME = 21
VOICE_BITS, DATA_BITS = 72, 24
FRAME_BITS = VOICE_BITS + DATA_BITS
HEADER_BITS = 660
SILENCE = bytes.fromhex("9E8D3288261A3F61E8")     # the standard's voice frame for a lost packet (6.6)
FILLER = b"\x66" * 6        # a slow data block with nothing in it
FLAG1_DATA, FLAG1_REPEATER = 0x80, 0x40
DISC_FULL_HZ = 8000.0       # gen --disc: Hz at int16 full scale
VECTORS = os.path.join(ROOT, "tests", "vectors", "dstar.txt")


# --- transmit ---

def slow_blocks(sf, header, msg):
    """The ten 6-byte slow data blocks of superframe sf: the message in even superframes when there is one, else the
    header again (nine blocks)"""
    if msg and sf % 2 == 0:
        blocks = R.slow_blocks_message(msg)
    else:
        blocks = R.slow_blocks_header(header)
    return blocks + [FILLER] * (10 - len(blocks))


def gen_bits(my, suffix="", ur="CQCQCQ", rpt1="DIRECT", rpt2="DIRECT", msg="", frames=63, preamble=PREAMBLE,
             late=False, invert=False, repeater=False, voice=None):
    """One transmission's bits in air order. voice: a list of 9-byte frames (repeated as needed), None: silence.
    late: no frame sync and no coded header, only `preamble` bits of 1010 and the frames. frames 0 with a header:
    the end pattern follows the header"""
    header = R.header_bytes((FLAG1_REPEATER if repeater else 0, 0, 0), rpt2, rpt1, ur, my, suffix)
    bits = [(preamble - i) % 2 == 0 and 1 or 0 for i in range(preamble)]     # ends on a 0
    if not late:
        bits += R.FRAME_SYNC + R.encode_header(header)
    for f in range(frames):
        v = voice[f % len(voice)] if voice else SILENCE
        bits += R.bits_of(v)
        if f == frames - 1:
            break               # the last frame: the end pattern in its data place
        sf, n = divmod(f, SUPERFRAME)
        if n == 0:
            bits += R.RESYNC    # not scrambled
        else:
            block = slow_blocks(sf, header, msg)[(n - 1) // 2]
            bits += R.data_frame(block[3:] if (n - 1) % 2 else block[:3])
    bits += R.END
    return [b ^ 1 for b in bits] if invert else bits


def pack_dibits(bits):
    """Bits as the bench's symbols, four a byte, the first in bits 7-6: 1 -> 01 (+3), 0 -> 11 (-3)"""
    out = bytearray((len(bits) + 3) // 4)
    for i, b in enumerate(bits):
        out[i >> 2] |= (1 if b else 3) << (6 - 2 * (i & 3))
    for i in range(len(bits), 4 * len(out)):        # pad with the alternation carried on
        out[i >> 2] |= (1 if (i - len(bits)) % 2 == 0 else 3) << (6 - 2 * (i & 3))
    return bytes(out)


def unpack_dibits(data, n=None):
    """Packed symbols to bits: the two positive levels are a 1"""
    n = 4 * len(data) if n is None else n
    return [0 if (data[i >> 2] >> (6 - 2 * (i & 3))) & 2 else 1 for i in range(n)]


def modulate(bits, rate=48000.0, baud=BAUD, dev_hz=DEV_HZ, cfo_hz=0.0, lead_bits=8):
    """The GMSK signal's instantaneous frequency in Hz, one value a sample: NRZ through the Gaussian filter of
    BT 0.5, a 1 as +dev_hz. lead_bits of carrier alone before and after"""
    sps = rate / baud
    n = int((len(bits) + 2 * lead_bits) * sps)
    nrz = [0.0] * n
    for i in range(n):
        k = int(i / sps) - lead_bits
        if 0 <= k < len(bits):
            nrz[i] = 1.0 if bits[k] else -1.0
    sigma = math.sqrt(math.log(2)) / (2 * math.pi * BT) * sps      # in samples
    half = int(3 * sigma) + 1
    taps = [math.exp(-0.5 * (j / sigma) ** 2) for j in range(-half, half + 1)]
    norm = sum(taps)
    taps = [t / norm for t in taps]
    pad = [0.0] * half + nrz + [0.0] * half
    return [cfo_hz + dev_hz * sum(t * pad[i + j] for j, t in enumerate(taps)) for i in range(n)]


def to_int16(hz, full_hz=DISC_FULL_HZ):
    return array.array("h", (max(-32767, min(32767, int(round(x * 32767.0 / full_hz)))) for x in hz))


# --- receive: the discriminator's samples to bits ---

def demodulate(samples, rate, full_hz, baud=BAUD):
    """A discriminator capture (int16 samples, full_hz at full scale) to hard bits. Returns (bits, info): the longest
    stretch that looks like a keyed 4800 bit/s signal is sliced with a clock that follows its bit transitions; info
    has dev_hz (the deviation in the middle of runs of three equal bits or more), cfo_hz (the carrier's offset, the
    middle between the two levels) and keyed_s"""
    sps = rate / float(baud)
    scale = full_hz / 32768.0
    n = len(samples)
    info = {"dev_hz": None, "cfo_hz": None, "keyed_s": 0.0, "samples": n, "rate": rate}
    if n < int(200 * sps):
        return [], info
    # Keyed: 50 ms blocks whose spread about their own mean is that of a 1200 Hz deviation (noise without a carrier
    # is several kHz, a squelched receiver or a bare carrier near none)
    blk = int(rate * 0.05)
    keyed = []
    for at in range(0, n - blk + 1, blk):
        seg = samples[at:at + blk]
        m = sum(seg) / blk
        rms = math.sqrt(sum((x - m) ** 2 for x in seg) / blk) * scale
        keyed.append(0.3 * DEV_HZ <= rms <= 2.2 * DEV_HZ)
    best, run = (0, 0), None
    for i, k in enumerate(keyed + [False]):
        if k and run is None:
            run = i
        elif not k and run is not None:
            if i - run > best[1] - best[0]:
                best = (run, i)
            run = None
    if best[1] - best[0] < 2:
        return [], info
    a, b = max(0, (best[0] - 1) * blk), min(n, (best[1] + 1) * blk)
    info["keyed_s"] = (best[1] - best[0]) * 0.05
    dc = sum(samples[best[0] * blk:best[1] * blk]) / float((best[1] - best[0]) * blk)
    info["cfo_hz"] = round(dc * scale, 1)
    # A half-bit boxcar, by running sums
    h = max(1, int(round(sps / 4)))
    acc = [0.0] * (b - a + 1)
    for i in range(a, b):
        acc[i - a + 1] = acc[i - a] + (samples[i] - dc)

    def y(pos):
        i = int(round(pos)) - a
        lo, hi = max(0, i - h), min(b - a, i + h + 1)
        return (acc[hi] - acc[lo]) / (hi - lo) if hi > lo else 0.0

    vals, inside = [], []
    t = a + sps
    prev = 0.0
    while t < b - sps:
        c = y(t)
        if (c >= 0) != (prev >= 0):
            # A transition: the value at the bit boundary leans toward the bit the clock is late or early into
            mid = y(t - sps / 2)
            amp = (abs(c) + abs(prev)) / 2 or 1.0
            e = max(-1.0, min(1.0, mid / amp)) * (1.0 if c >= 0 else -1.0)
            t -= 0.08 * sps * e
        vals.append(c)
        inside.append((best[0] + 1) * blk <= t < (best[1] - 1) * blk)
        prev = c
        t += sps
    bits = [1 if v >= 0 else 0 for v in vals]
    # The two levels a run of equal bits settles at: half their distance is the deviation, their middle the carrier
    # (the mean above leans toward whichever bit the voice frames hold more of)
    level = []
    for want in (1, 0):
        mids = sorted(vals[i] for i in range(1, len(vals) - 1)
                      if inside[i] and bits[i - 1] == bits[i] == bits[i + 1] == want)
        level.append(mids[len(mids) // 2] if mids else None)
    if None not in level:
        info["dev_hz"] = round((level[0] - level[1]) / 2 * scale, 1)
        info["cfo_hz"] = round((dc + (level[0] + level[1]) / 2) * scale, 1)
    return bits, info


# --- receive: bits to headers, frames and messages ---

def viterbi(coded):
    """The rate 1/2, K = 3 code of the header decoded from hard bits: (the data bits with the two tail bits cut, the
    coded bits that differed from the path chosen)"""
    INF = 1 << 30
    metric = [0, INF, INF, INF]         # state = (d1, d2): the two bits before
    paths = []
    for k in range(len(coded) // 2):
        g1, g2 = coded[2 * k], coded[2 * k + 1]
        new, back = [INF] * 4, [0] * 4
        for s in range(4):
            if metric[s] >= INF:
                continue
            d1, d2 = s >> 1, s & 1
            for u in (0, 1):
                m = metric[s] + ((u ^ d1 ^ d2) != g1) + ((u ^ d2) != g2)
                ns = (u << 1) | d1
                if m < new[ns]:
                    new[ns], back[ns] = m, s
        metric = new
        paths.append(back)
    s = 0 if metric[0] < INF else metric.index(min(metric))      # the tail bits end in state 0
    errs = metric[s]
    out = []
    for back in reversed(paths):
        out.append(s >> 1)
        s = back[s]
    out.reverse()
    return out[:-2], errs


def text(b):
    return "".join(chr(c) if 0x20 <= c < 0x7F else "?" for c in b).rstrip()


def header_fields(h):
    """The 41 header bytes as a dict; crc_ok says whether the FCS checks"""
    c = R.crc_ccitt(h[:39])
    return {"flags": h[:3].hex(), "rpt2": text(h[3:11]), "rpt1": text(h[11:19]), "ur_raw": h[19:27].decode("latin-1"),
            "ur": text(h[19:27]), "my": text(h[27:35]), "suffix": text(h[35:39]),
            "repeater": bool(h[0] & FLAG1_REPEATER), "data": bool(h[0] & FLAG1_DATA),
            "crc_ok": h[39] == (c & 0xFF) and h[40] == (c >> 8)}


def decode_header(air):
    """660 air bits to (the header's fields, corrected bits)"""
    data, errs = viterbi(R.deinterleave(R.scramble(air)))
    return header_fields(R.bytes_of(data[:328])), errs


def mismatches(bits, at, pat):
    return sum(1 for i, p in enumerate(pat) if bits[at + i] != p)


ALT16 = [1, 0] * 8
SYNC_ERRS, RESYNC_ERRS, RESYNC_LATE_ERRS, END_ERRS = 1, 3, 1, 5


def scan(bits):
    """The transmissions in bits (one polarity): a list of dicts"""
    out = []
    n = len(bits)
    i = 16
    while i + 15 + 48 <= n:
        tx = None
        if mismatches(bits, i, R.FRAME_SYNC) <= SYNC_ERRS and mismatches(bits, i - 16, ALT16[:15] + [0]) <= 2 and \
                i + 15 + HEADER_BITS <= n:
            h, errs = decode_header(bits[i + 15:i + 15 + HEADER_BITS])
            if h["crc_ok"]:
                tx = {"late": False, "header": h, "hdr_corrected": errs, "at": i}
                start = i + 15 + HEADER_BITS
        if tx is None and i >= VOICE_BITS and i + DATA_BITS <= n and \
                mismatches(bits, i, R.RESYNC) <= RESYNC_LATE_ERRS:
            # A late entry is taken once a second resync pattern (or the end) confirms it
            nxt = i + SUPERFRAME * FRAME_BITS
            if (nxt + DATA_BITS <= n and mismatches(bits, nxt, R.RESYNC) <= RESYNC_ERRS) or any(
                    i + k * FRAME_BITS + 48 <= n and mismatches(bits, i + k * FRAME_BITS, R.END) <= END_ERRS
                    for k in range(1, SUPERFRAME)):
                tx = {"late": True, "header": None, "hdr_corrected": None, "at": i - VOICE_BITS}
                start = i - VOICE_BITS
        if tx is None:
            i += 1
            continue
        tx.update({"frames": 0, "resyncs": 0, "sync_misses": 0, "message": None, "slow_header": None,
                   "slow_headers": 0, "end": "cut"})
        msg, have, hdr, hdr_ok, half, missed = bytearray(b" " * 20), 0, bytearray(), True, None, 0
        s = start
        if s + 48 <= n and mismatches(bits, s, R.END) <= END_ERRS:      # no voice at all: the end follows the header
            tx["end"] = "pattern"
            s += 48
        else:
            f = 0
            while s + VOICE_BITS + 48 <= n:
                tx["frames"] += 1
                d = s + VOICE_BITS
                if mismatches(bits, d, R.END) <= END_ERRS:
                    tx["end"] = "pattern"
                    s = d + 48
                    break
                if f % SUPERFRAME == 0:
                    if mismatches(bits, d, R.RESYNC) <= RESYNC_ERRS:
                        tx["resyncs"] += 1
                        missed = 0
                    else:
                        tx["sync_misses"] += 1
                        missed += 1
                        if missed >= 2:
                            tx["end"] = "lost"
                            s += FRAME_BITS
                            break
                    hdr, hdr_ok, half = bytearray(), True, None
                else:
                    three = R.bytes_of(R.scramble(bits[d:d + DATA_BITS]))
                    if (f % SUPERFRAME - 1) % 2 == 0:
                        half = three
                    elif half is not None:
                        blk, half = half + three, None
                        kind, k = blk[0] & 0xF0, blk[0] & 0x0F
                        if kind == 0x40 and k < 4:
                            msg[5 * k:5 * k + 5] = blk[1:]
                            have |= 1 << k
                            if have == 0x0F:
                                tx["message"] = text(msg)
                        elif kind == 0x50 and 1 <= k <= 5 and hdr_ok:
                            hdr += blk[1:1 + k]
                            if len(hdr) == R.HEADER_BYTES:
                                sh = header_fields(bytes(hdr))
                                if sh["crc_ok"]:
                                    tx["slow_header"] = sh
                                    tx["slow_headers"] += 1
                                hdr_ok = False
                            elif len(hdr) > R.HEADER_BYTES:
                                hdr_ok = False
                f += 1
                s += FRAME_BITS
        out.append(tx)
        i = max(s, i + 1)
    return out


def decode_bits(bits):
    """Decode hard bits in either polarity. Returns {"polarity": 1 or -1 or 0, "transmissions": [...]}: the
    polarity that gave the most (0: nothing found)"""
    best = {"polarity": 0, "transmissions": []}
    score = 0
    for pol in (1, -1):
        txs = scan(bits if pol == 1 else [b ^ 1 for b in bits])
        sc = sum(t["frames"] + (1000 if t["header"] else 0) + 1 for t in txs)
        if sc > score:
            best, score = {"polarity": pol, "transmissions": txs}, sc
    best["bits"] = len(bits)
    return best


def decode_disc(raw, rate, full_hz):
    """A raw discriminator capture (int16 LE bytes or an array of samples) decoded: decode_bits' result with the
    demodulator's dev_hz, cfo_hz and keyed_s"""
    if isinstance(raw, (bytes, bytearray)):
        a = array.array("h")
        a.frombytes(bytes(raw[:len(raw) // 2 * 2]))
        if sys.byteorder == "big":
            a.byteswap()
        raw = a
    bits, info = demodulate(raw, float(rate), float(full_hz))
    out = decode_bits(bits)
    out.update(info)
    return out


def decode_file(path, unpacked=False, records=False):
    if records:
        import tempfile
        import nxdntool         # the records' form is the bench's, not the mode's
        with tempfile.TemporaryDirectory() as tmp:
            return decode_file(nxdntool.records_to_syms(path, tmp), unpacked=True)
    with open(path, "rb") as f:
        data = f.read()
    return decode_bits([0 if d & 2 else 1 for d in data] if unpacked else unpack_dibits(data))


def heard(tx):
    """The header a transmission gave: the coded header's, else the slow data's; None when neither came"""
    return tx["header"] or tx["slow_header"]


def show(res, as_json):
    if as_json:
        print(json.dumps(res))
        return
    for t in res["transmissions"]:
        h = heard(t)
        if h:
            print("header%s: MY %s/%s UR %s RPT1 %s RPT2 %s flags %s%s" % (
                " (slow data)" if t["header"] is None else "", h["my"], h["suffix"], h["ur"], h["rpt1"], h["rpt2"],
                h["flags"], "" if t["hdr_corrected"] is None else ", %d bits corrected" % t["hdr_corrected"]))
        else:
            print("no header (late entry)")
        if t["message"] is not None:
            print("message: %s" % t["message"])
        print("frames %d, resyncs %d (missed %d), end: %s" % (t["frames"], t["resyncs"], t["sync_misses"], t["end"]))
    print("polarity %+d, %d bits" % (res["polarity"], res["bits"]) +
          ("" if res.get("dev_hz") is None else ", deviation %.0f Hz, carrier offset %.0f Hz" % (
              res["dev_hz"], res["cfo_hz"])))


def gen(path, my, **kw):
    """gen_bits' transmission into path as packed dibits; returns {"bits", "frames"}"""
    bits = gen_bits(my, **kw)
    with open(path, "wb") as f:
        f.write(pack_dibits(bits))
    return {"ev": "gen", "bits": len(bits), "frames": kw.get("frames", 63)}


# --- self-test ---

def self_test():
    bad = []

    def check(cond, what):
        print(("ok   " if cond else "FAIL ") + what)
        if not cond:
            bad.append(what)

    # The reference's vectors (tests/vectors/dstar.txt, which the firmware's host test reads too)
    vec = {}
    with open(VECTORS) as f:
        for line in f:
            if line.strip() and not line.startswith("#"):
                k, *rest = line.split()
                vec.setdefault(k, []).append(rest)
    ok = True
    for hx, air in vec["header"]:
        want = bytes.fromhex(hx)
        h, errs = decode_header(R.bits_of(bytes.fromhex(air))[:HEADER_BITS])
        ok = ok and h == header_fields(want) and h["crc_ok"] and errs == 0
    check(ok and len(vec["header"]) >= 4, "vectors: every coded header decodes to its bytes, nothing corrected")
    hx, air = vec["header"][1]
    noisy = R.bits_of(bytes.fromhex(air))[:HEADER_BITS]
    for at in (3, 100, 101, 350, 600):
        noisy[at] ^= 1
    h, errs = decode_header(noisy)
    check(h == header_fields(bytes.fromhex(hx)) and errs == 5, "vectors: a header with 5 bit errors is corrected")
    fs, rs, end = (R.bits_of(bytes.fromhex(x)) for x in vec["sync"][0])
    check(fs[:15] == R.FRAME_SYNC and rs == R.RESYNC and end == R.END, "vectors: the three patterns")
    v = R.VECTORS[1]
    msg = vec["slowmsg"][0][0].replace("_", " ")
    bits = gen_bits(v[4], v[5], v[3], v[2], v[1], msg, frames=63, repeater=True)
    at = PREAMBLE + 15
    check(bits[at:at + HEADER_BITS] == R.bits_of(bytes.fromhex(vec["header"][1][1]))[:HEADER_BITS],
          "generator: the coded header is the vector's")
    f1 = at + HEADER_BITS + FRAME_BITS + VOICE_BITS      # frame 1's data: the message's first half block
    check(bits[at + HEADER_BITS + VOICE_BITS:at + HEADER_BITS + FRAME_BITS] == R.RESYNC and
          R.bytes_of(R.scramble(bits[f1:f1 + 24])) == bytes.fromhex(vec["slowmsg"][0][1])[:3],
          "generator: frame 0 carries the resync pattern, frame 1 the message's first block")
    blocks = [bytes.fromhex(x) for x in vec["slowhdr"][0][1:]]
    check(slow_blocks(1, bytes.fromhex(vec["slowhdr"][0][0]), msg)[:9] == blocks, "generator: the header's slow blocks")
    check(bits[-48:] == R.END and len(bits) == PREAMBLE + 15 + HEADER_BITS + 63 * FRAME_BITS - DATA_BITS + 48,
          "generator: the end pattern in the last frame's data place")

    def one(res):
        return res["transmissions"][0] if len(res["transmissions"]) == 1 else None

    # Bits -> dibits -> bits
    res = decode_bits(unpack_dibits(pack_dibits(bits), len(bits)))
    t = one(res)
    check(t is not None and res["polarity"] == 1 and not t["late"] and t["header"]["my"] == v[4].rstrip() and
          t["header"]["suffix"] == v[5] and t["header"]["ur"] == v[3] and t["header"]["rpt1"] == v[2] and
          t["header"]["rpt2"] == v[1] and t["header"]["repeater"] and t["hdr_corrected"] == 0 and
          t["frames"] == 63 and t["resyncs"] == 3 and t["sync_misses"] == 0 and t["message"] == msg and
          t["slow_header"] == t["header"] and t["end"] == "pattern", "loopback: header, 63 frames, message, end")
    # What the radio sends after the end pattern (48 bits of 1100, DSTAR_END_PAD_BITS) and noise behind it: one
    # transmission, ended by its pattern
    res = decode_bits(bits + [1, 1, 0, 0] * 12 + [(i * 7 % 5) < 2 for i in range(400)])
    t = one(res)
    check(t is not None and t["frames"] == 63 and t["end"] == "pattern", "loopback: padding after the end pattern")
    res = decode_bits(gen_bits("N0CALL", "TEST", msg="late", frames=63, preamble=64, late=True))
    t = one(res)
    check(t is not None and t["late"] and t["header"] is None and t["slow_header"] is not None and
          t["slow_header"]["my"] == "N0CALL" and t["slow_header"]["ur"] == "CQCQCQ" and t["message"] == "late" and
          t["frames"] == 63 and t["end"] == "pattern", "loopback: a late entry gets its header from the slow data")
    res = decode_bits(gen_bits("N0CALL", frames=30, invert=True))
    t = one(res)
    check(t is not None and res["polarity"] == -1 and t["header"]["my"] == "N0CALL" and t["frames"] == 30,
          "loopback: inverted bits decode with polarity -1")
    res = decode_bits(gen_bits("N0CALL", ur="       E", frames=0))
    t = one(res)
    check(t is not None and t["frames"] == 0 and t["end"] == "pattern" and t["header"]["ur_raw"] == "       E",
          "loopback: a header alone, UR with a command letter in the eighth place")
    cut = gen_bits("N0CALL", frames=50)[:-(48 + 10 * FRAME_BITS)]
    t = one(decode_bits(cut + [0] * 4000))
    check(t is not None and t["end"] == "lost" and t["frames"] >= 39, "loopback: a transmission cut off ends as lost")
    check(decode_bits([(i * 7919 >> 3) & 1 for i in range(20000)])["transmissions"] == [], "noise gives nothing")

    # Through the GMSK modulator and the discriminator decoder: on rate, and with the transmitter's bit clock and
    # carrier off, noise added (a fixed sequence, so the test repeats)
    bits = gen_bits("N0CALL", "RF", msg="Hello from RFoundry!", frames=42, preamble=256)
    seed = [12345]

    def noise():
        seed[0] = (seed[0] * 1103515245 + 12345) & 0x7FFFFFFF
        return (seed[0] / 0x7FFFFFFF - 0.5) * 2

    for what, rate, baud, cfo, nz, inv in (("clean", 48000.0, BAUD, 0.0, 0.0, False),
                                           ("clock +100 ppm, carrier +400 Hz, noise", 48000.0, BAUD * 1.0001, 400.0,
                                            500.0, False),
                                           ("inverted, 44.1 kS/s", 44100.0, BAUD, -250.0, 200.0, True)):
        hz = modulate([b ^ 1 for b in bits] if inv else bits, rate, baud, DEV_HZ, cfo)
        silence = [0.0] * int(rate * 0.2)
        raw = to_int16(silence + [x + nz * noise() for x in hz] + silence)
        res = decode_disc(raw.tobytes() if sys.byteorder == "little" else raw, rate, DISC_FULL_HZ)
        t = one(res)
        check(t is not None and res["polarity"] == (-1 if inv else 1) and t["header"] is not None and
              t["header"]["my"] == "N0CALL" and t["header"]["suffix"] == "RF" and t["frames"] == 42 and
              t["sync_misses"] == 0 and t["message"] == "Hello from RFoundry!" and t["end"] == "pattern" and
              abs(res["dev_hz"] - DEV_HZ) < 60 and abs(res["cfo_hz"] - cfo) < 60,
              "GMSK loopback (%s): header, frames, message, end; deviation %s Hz, offset %s Hz" % (
                  what, res.get("dev_hz"), res.get("cfo_hz")))
    print("dstartool self-test: %s" % ("ok" if not bad else "FAILED"))
    return 0 if not bad else 1


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if argv == ["--self-test"]:
        return self_test()
    ap = argparse.ArgumentParser(description="D-STAR DV on the bench: a generator and a decoder")
    sub = ap.add_subparsers(dest="cmd", required=True)
    g = sub.add_parser("gen")
    g.add_argument("path")
    g.add_argument("--my", required=True, help="the callsign sent as MY")
    g.add_argument("--suffix", default="")
    g.add_argument("--ur", default="CQCQCQ")
    g.add_argument("--rpt1", default="DIRECT")
    g.add_argument("--rpt2", default="DIRECT")
    g.add_argument("--repeater", action="store_true", help="flag 1 says via a repeater")
    g.add_argument("--msg", default="", help="the slow data message, 20 characters at most")
    g.add_argument("--frames", type=int, default=63)
    g.add_argument("--preamble", type=int, default=PREAMBLE, help="bits of 1010 first")
    g.add_argument("--late", action="store_true", help="no frame sync and no coded header")
    g.add_argument("--invert", action="store_true", help="every bit flipped")
    g.add_argument("--voice-file", help="the voice frames from this file, 9 bytes each (the silence frame without)")
    g.add_argument("--disc", metavar="OUT.raw", help="also the GMSK signal as discriminator samples (int16 LE)")
    g.add_argument("--rate", type=float, default=48000.0, help="--disc: samples a second")
    d = sub.add_parser("decode")
    d.add_argument("path")
    k = d.add_mutually_exclusive_group()
    k.add_argument("--unpacked", action="store_true")
    k.add_argument("--records", action="store_true")
    k.add_argument("--disc", action="store_true", help="a raw discriminator capture; needs --rate and --full")
    d.add_argument("--rate", type=float)
    d.add_argument("--full", type=float, help="--disc: Hz at int16 full scale")
    d.add_argument("--json", action="store_true")
    a = ap.parse_args(argv)
    if a.cmd == "gen":
        voice = None
        if a.voice_file:
            with open(a.voice_file, "rb") as f:
                data = f.read()
            if not data or len(data) % 9:
                sys.exit(f"dstartool: {a.voice_file}: not a file of 9-byte voice frames")
            voice = [data[i:i + 9] for i in range(0, len(data), 9)]
        kw = dict(suffix=a.suffix, ur=a.ur, rpt1=a.rpt1, rpt2=a.rpt2, msg=a.msg, frames=a.frames,
                  preamble=a.preamble, late=a.late, invert=a.invert, repeater=a.repeater, voice=voice)
        print(json.dumps(gen(a.path, a.my.upper(), **kw)))
        if a.disc:
            raw = to_int16(modulate(gen_bits(a.my.upper(), **kw), a.rate))
            if sys.byteorder == "big":
                raw.byteswap()
            with open(a.disc, "wb") as f:
                f.write(raw.tobytes())
        return 0
    if a.disc:
        if not a.rate or not a.full:
            sys.exit("dstartool: decode --disc needs --rate and --full")
        with open(a.path, "rb") as f:
            res = decode_disc(f.read(), a.rate, a.full)
    else:
        res = decode_file(a.path, a.unpacked, a.records)
    show(res, a.json)
    return 0 if res["transmissions"] else 1


if __name__ == "__main__":
    sys.exit(main())
