#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""
ysftool: YSF DN voice on the bench, through the firmware's own code (core/ysf, core/air, core/fec, built for the
host from tools/bench/ysf: `make -C tools/bench/ysf`, done here when the program is missing or older than its sources).

    ysftool.py decode IN [--unpacked | --records] [--json] [--voice OUT]
    ysftool.py gen OUT.dibits --call N0CALL --dgid 0 --frames 40 [--vw | --vd1 | --pos LAT,LON] [--voice-file F]
    ysftool.py selftest

decode reads symbols through the framer and the call layer and prints the call's start, updates and end, then a
summary: frames, FICH and DCH failures, voice frames. --voice writes the voice frames handed on to OUT: DN's as 9-byte
AMBE+2 frames (.ambe), VW's as 11-byte full-rate frames (.imbe), the form tests/data/voice and the vocoders read; a
capture with both writes the kind OUT's extension names. The input is a dibit file (four symbols a byte, the first in
bits 7-6, as `fsk4_bench.py rx --out` writes it), one symbol a byte with --unpacked, or the bench receiver's records
(`fsk4_bench.py rx --records`) with --records. Exit code 0 when a call was heard, else 1.

gen writes a voice transmission (made-up voice frames, radio ID K7Q2Z): DN, VW with --vw, as the firmware's transmit
path builds them, DN with --pos carrying that position (degrees), or V/D mode 1 with --vd1, which the firmware receives
but never sends, from the frame codec's channels as the standard places them (docs/spec/ysf.md 3.6). With
--voice-file, the voice frames are speech from that file: DN's and V/D mode 1's 9-byte AMBE+2 frames
(tests/data/voice/*.ambe), VW's
11-byte full-rate frames (*.imbe).
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
SPEECH = os.path.join(ROOT, "tests", "data", "voice", "test_transmission.ambe")
SPEECH_VW = os.path.join(ROOT, "tests", "data", "voice", "test_transmission.imbe")
SRC = os.path.join(HERE, "ysf")
BIN = os.path.join(ROOT, "build", "bench", "ysftool")


def build():
    srcs = [os.path.join(SRC, "ysftool.c"), os.path.join(SRC, "Makefile")]
    for d in ("core/ysf", "core/air", "core/fec", "core/dmr/ambe"):
        p = os.path.join(ROOT, d)
        srcs += [os.path.join(p, f) for f in os.listdir(p) if f.endswith((".c", ".h"))]
    if not os.path.exists(BIN) or os.path.getmtime(BIN) < max(os.path.getmtime(s) for s in srcs):
        r = subprocess.run(["make", "-s", "-C", SRC], capture_output=True, text=True)
        if r.returncode:
            sys.exit("ysftool: build failed\n" + r.stderr)
    return BIN


def run(args):
    r = subprocess.run([build()] + [str(a) for a in args], capture_output=True, text=True)
    if r.returncode:
        sys.exit(r.stderr.strip() or "ysftool: failed")
    return [json.loads(line) for line in r.stdout.splitlines() if line.startswith("{")]


def decode(path, unpacked=False, records=False, voice=False):
    """The JSON lines of a decode; records: the bench receiver's records (JSON lines) instead of a symbol file;
    voice: a line for each voice frame handed on ("dn" or "vw", "v" its hex, VW's "errs")"""
    opt = ["--voice"] if voice else []
    if not records:
        return run(["decode", path] + (["--unpacked"] if unpacked else []) + opt)
    import nxdntool         # the records' form is the bench's, not the mode's
    with tempfile.TemporaryDirectory() as tmp:
        return run(["decode", nxdntool.records_to_syms(path, tmp), "--unpacked"] + opt)


def voice(lines):
    """The voice frames of a decode with voice=True: (DN frames, VW frames, VW bit errors), frames as bytes"""
    dn = [bytes.fromhex(x["v"]) for x in lines if x["ev"] == "dn"]
    vw = [x for x in lines if x["ev"] == "vw"]
    return dn, [bytes.fromhex(x["v"]) for x in vw], [x["errs"] for x in vw]


def voice_out(lines, out):
    """The voice frames --voice writes into out: VW's for a .imbe file, DN's for a .ambe one, otherwise the kind with
    more frames. (frames, kind, (the other kind, its frame count) when it had frames, else None)"""
    dn, vw, _ = voice(lines)
    ext = os.path.splitext(out)[1].lower()
    kind = "vw" if ext == ".imbe" else "dn" if ext == ".ambe" else "vw" if len(vw) > len(dn) else "dn"
    other = dn if kind == "vw" else vw
    return (vw if kind == "vw" else dn), kind, (("dn" if kind == "vw" else "vw"), len(other)) if other else None


def summary(lines):
    """(the last call's fields, the stats line), either None when absent"""
    calls = [x for x in lines if x["ev"] in ("call_start", "call_update")]
    stats = next((x for x in lines if x["ev"] == "stats"), None)
    return (calls[-1] if calls else None), stats


def show(lines, as_json):
    for x in lines:
        if as_json:
            print(json.dumps(x))
        elif x["ev"] in ("call_start", "call_update"):
            print("%-11s %s -> %s  DG-ID %02d  radio ID %s%s" % (x["ev"], x["src"] or "?", x["dst"] or "?", x["dgid"],
                                                               x["src_id"] or "?", "  (late)" if x["late"] else ""))
        elif x["ev"] in ("dn", "vw"):
            continue
        elif x["ev"] == "call_end":
            print("call_end")
        elif x["ev"] == "stats":
            c = x["call"]
            print("frames %d, FICH failed %d, DCH failed %d, voice frames %d, FEC bits %d" % (
                c["frames"], c["fich_fail"], c["dch_fail"], x["voice_out"] + x["vw_out"], c["fec_bits"]))


def gen(path, call, dgid, frames, kind="dn", pos=None, voice_file=None):
    """A voice transmission (kind dn, vw or vd1; pos (lat, lon) in degrees, DN only; voice_file: the voice frames
    from that file, DN's 9-byte AMBE+2 frames or VW's 11-byte full-rate ones) into path; its gen line"""
    args = ["gen", path, call, dgid, frames, kind] + (["%.7f" % pos[0], "%.7f" % pos[1]] if pos else []) \
        + (["--voice-file", voice_file] if voice_file else [])
    return next(x for x in run(args) if x["ev"] == "gen")


def selftest():
    bad = []
    for kind, pos, dt in (("dn", None, 2), ("vw", None, 3), ("vd1", None, 0), ("dn", (33.749, -84.388), 2)):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "t.dibits")
            gen(path, "N0CALL", 12, 80, kind, pos)
            call, stats = summary(decode(path))
        out = stats["vw_out"] if kind == "vw" else stats["voice_out"]
        ok = call is not None and call["src"] == "N0CALL" and call["dgid"] == 12 and call["src_id"] == "K7Q2Z" and \
            call["dt"] == dt and out >= 80 and stats["call"]["fich_fail"] == 0 and stats["call"]["fec_bits"] == 0 and \
            stats["vw_bad_pitch"] == 0 and \
            call["pos"] == (pos is not None) and (pos is None or (abs(call["lat"] - pos[0]) < 1e-6 and
                                                                abs(call["lon"] - pos[1]) < 1e-6))
        if not ok:
            bad.append((kind, pos, call, stats))
    # Speech in DN and VW: the file's first frames handed on as sent, none needing a FEC fix
    for kind, src, size in (("dn", SPEECH, 9), ("vw", SPEECH_VW, 11)):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "s.dibits")
            gen(path, "N0CALL", 12, 60, kind, None, src)
            lines = decode(path, voice=True)
            call, stats = summary(lines)
            dn, vw, errs = voice(lines)
            got = vw if kind == "vw" else dn
            sent = open(src, "rb").read()[:60 * size]
            ok = call is not None and len(got) >= 60 and not stats["call"]["fec_bits"] and \
                not stats["call"]["fich_fail"] and b"".join(got[:60]) == sent and not any(errs[:60])
            if not ok:
                bad.append((kind + " speech", call, stats, len(got)))
    print("ysftool selftest: %s" % ("ok" if not bad else "FAILED %r" % bad))
    return 0 if not bad else 1


def main():
    ap = argparse.ArgumentParser(description="YSF DN on the bench through the firmware's own code")
    sub = ap.add_subparsers(dest="cmd", required=True)
    d = sub.add_parser("decode")
    d.add_argument("path")
    d.add_argument("--unpacked", action="store_true")
    d.add_argument("--records", action="store_true")
    d.add_argument("--json", action="store_true")
    d.add_argument("--voice", metavar="OUT", help="the voice frames handed on into OUT (.ambe for DN, .imbe for VW)")
    g = sub.add_parser("gen")
    g.add_argument("path")
    g.add_argument("--call", default="N0CALL")
    g.add_argument("--dgid", type=int, default=0)
    g.add_argument("--frames", type=int, default=40)
    k = g.add_mutually_exclusive_group()
    k.add_argument("--vw", action="store_true", help="VW (voice at full rate)")
    k.add_argument("--vd1", action="store_true", help="V/D mode 1")
    k.add_argument("--pos", metavar="LAT,LON", help="DN carrying this position, degrees (a south latitude as "
                   "--pos=-33.9,151.2)")
    g.add_argument("--voice-file", help="the voice frames from this file: DN's 9-byte AMBE+2 frames (.ambe), VW's "
                   "11-byte full-rate frames (.imbe; tests/data/voice)")
    sub.add_parser("selftest")
    a = ap.parse_args()
    if a.cmd == "selftest":
        return selftest()
    if a.cmd == "gen":
        pos = tuple(float(x) for x in a.pos.split(",")) if a.pos else None
        print(json.dumps(gen(a.path, a.call, a.dgid, a.frames, "vw" if a.vw else "vd1" if a.vd1 else "dn", pos,
                             a.voice_file)))
        return 0
    lines = decode(a.path, a.unpacked, a.records, voice=a.voice is not None)
    show(lines, a.json)
    if a.voice:
        frames, kind, other = voice_out(lines, a.voice)
        with open(a.voice, "wb") as f:
            f.write(b"".join(frames))
        if other:
            print("ysftool: wrote %d %s frames to %s; %d %s frames not written (--voice to a %s file)" % (
                len(frames), kind.upper(), a.voice, other[1], other[0].upper(),
                ".imbe" if other[0] == "vw" else ".ambe"), file=sys.stderr)
    return 0 if summary(lines)[0] is not None else 1


if __name__ == "__main__":
    sys.exit(main())
