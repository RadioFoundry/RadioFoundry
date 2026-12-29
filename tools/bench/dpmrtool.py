#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""
dpmrtool: dPMR voice on the bench, through the firmware's own code (core/dpmr, core/air, built for the host from
tools/bench/dpmr: `make -C tools/bench/dpmr`, done here when the program is missing or older than its sources).

    dpmrtool.py gen OUT.dibits [--expect E.json] [--cc N] [--called ID] [--own ID] [--all] [--frames N] [--lead N]
                               [--tail N] [--voice-file F] [--ber P]
    dpmrtool.py decode IN [--cc N] [--unpacked | --records] [--json] [--voice OUT]
    dpmrtool.py disc IN.raw --rate HZ (--full HZ | --counts-per-khz N) [--cc N] [--invert] [--hp-hz HZ] [--json]
    dpmrtool.py mod IN.dibits OUT.raw [--rate HZ] [--full HZ] [--dev-scale PCT] [--noise N] [--no-shaper]
    dpmrtool.py selftest

gen writes a voice transmission as the firmware's transmit path builds it: the preamble, the header, superframes, the
end frame. An ID is a 24-bit address as a number, a dialed number of seven characters ("1234567", "999****"), or
"cid:N" for a Common ID (docs/spec/dpmr-codeplug.md 3). Voice is made-up 72-bit frames, or with --voice-file the
9-byte AMBE+2 frames of a recording (tests/data/voice/*.ambe): the tool never looks inside a voice frame.

decode reads symbols through the framer and the call layer and prints the frames, the call's start, updates and end,
then a summary. The input is a dibit file (four symbols a byte, the first in bits 7-6, as `fsk4_bench.py rx --out`
writes it), one symbol a byte with --unpacked, or records with --records (the bench receiver's, or
`rfoundry_debug.py air rx` chunks). --voice writes the voice frames handed on, 9 bytes each. --cc is the channel
code the receiver is set to: frames with another are counted and not taken, as on the radio.

disc reads discriminator samples (16-bit little endian, 8 kHz up to 10 samples a symbol) through the soft modem, then
as decode. With the samples' scale it prints the outer deviation the soft modem fitted at the syncs, behind its receive
filter for the shaped pulse.

mod is a model transmitter and discriminator for tests. Exit code of decode and disc: 0 when a call was heard, else 1.
"""
import argparse
import json
import os
import statistics
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
SPEECH = os.path.join(ROOT, "tests", "data", "voice", "test_transmission.ambe")
SRC = os.path.join(HERE, "dpmr")
BIN = os.path.join(ROOT, "build", "bench", "dpmrtool")
DEV_HZ = 1050           # TS 102 490 12.2.2.1
DEV_READS = 1.00        # the fitted level over the deviation, the profile's pulse through mod (selftest pins it)
DIAL_WEIGHTS = (1464100, 146410, 14641, 1331, 121, 11, 1)   # TS 102 490 A.2.1.1.6.1
ID_ALL = 0xF833A6       # every station, "*******"
ID_ALL_FIRST = 0xF8339C


def build():
    srcs = [os.path.join(SRC, "dpmrtool.c"), os.path.join(SRC, "Makefile")]
    for d in ("core/dpmr", "core/air"):
        p = os.path.join(ROOT, d)
        srcs += [os.path.join(p, f) for f in os.listdir(p) if f.endswith((".c", ".h"))]
    if not os.path.exists(BIN) or os.path.getmtime(BIN) < max(os.path.getmtime(s) for s in srcs):
        r = subprocess.run(["make", "-s", "-C", SRC], capture_output=True, text=True)
        if r.returncode:
            sys.exit("dpmrtool: build failed\n" + r.stdout + r.stderr)
    return BIN


def run(args):
    r = subprocess.run([build()] + [str(a) for a in args], capture_output=True, text=True)
    if r.returncode:
        sys.exit(r.stderr.strip() or "dpmrtool: failed")
    return [json.loads(line) for line in r.stdout.splitlines() if line.startswith("{")]


def address(text):
    """An ID option as its 24-bit address: a number, "0x..", "cid:N", or a dialed number of seven characters"""
    t = str(text).strip()
    if t.lower().startswith("cid:"):
        cid = int(t[4:])
        if not 1 <= cid <= 255:
            raise ValueError("a Common ID is 1 to 255")
        return cid << 16 | 0xFFFF
    if t.lower().startswith("0x"):
        v = int(t, 16)
    elif len(t) == 7 and all(c in "0123456789*" for c in t):
        if t == "*******":
            return ID_ALL
        if t[1:] == "******" and t[0] != "*":
            return ID_ALL_FIRST + int(t[0])
        if "*" in t[:3]:
            raise ValueError("a dialed number has * in its last four places only")
        v = sum(w * (10 if c == "*" else int(c)) for w, c in zip(DIAL_WEIGHTS, t))
    else:
        v = int(t)
    if not 1 <= v <= 0xFFFFFF:
        raise ValueError("an address is 1 to 16777215")
    return v


def id_text(addr, dial):
    if addr is None:
        return "?"
    if addr & 0xFFFF == 0xFFFF:
        return "all (Common ID 255)" if addr >> 16 == 255 else "Common ID %d" % (addr >> 16)
    return dial if dial else "0x%06X" % addr


def gen(path, expect=None, cc=0, called="cid:1", own="cid:1", frames=48, lead=0, tail=0, all_call=False,
        voice_file=None, ber=0, seed=1, random_voice=None):
    """A voice transmission into path (and what it holds into expect); the expect file's contents"""
    with tempfile.TemporaryDirectory() as tmp:
        exp = expect or os.path.join(tmp, "expect.json")
        args = ["gen", path, exp, "--cc", cc, "--called", address(called), "--own", address(own), "--voice-frames",
                frames, "--lead", lead, "--tail", tail, "--ber", ber, "--seed", seed]
        args += ["--all"] if all_call else []
        args += ["--voice-file", voice_file] if voice_file else []
        args += ["--random-voice", random_voice] if random_voice is not None else []
        run(args)
        with open(exp) as f:
            return json.load(f)


def decode(path, cc=0, unpacked=False, records=False):
    """The JSON lines of a decode; records: records (JSON lines) instead of a symbol file"""
    if not records:
        return run(["decode", path, "--cc", cc] + (["--unpacked"] if unpacked else []))
    import nxdntool         # the records' form is the bench's, not the mode's
    with tempfile.TemporaryDirectory() as tmp:
        return run(["decode", nxdntool.records_to_syms(path, tmp), "--unpacked", "--cc", cc])


def disc(path, rate, cc=0, full=None, counts_per_khz=None, invert=False, hp_hz=None, slope_hz=None):
    """The JSON lines of discriminator samples through the soft modem"""
    args = ["disc", path, "--rate", rate, "--cc", cc]
    for name, v in (("--full", full), ("--counts-per-khz", counts_per_khz), ("--hp-hz", hp_hz), ("--slope-hz", slope_hz)):
        args += [name, v] if v else []
    return run(args + (["--invert"] if invert else []))


def mod(src, out, rate=24000, full=5000, dev_scale=100, noise=0, seed=7, shaper=True, invert=False):
    args = ["mod", src, out, "--rate", rate, "--full", full, "--dev-scale", dev_scale, "--noise", noise, "--seed", seed]
    return run(args + ([] if shaper else ["--no-shaper"]) + (["--invert"] if invert else []))


def voice(lines):
    """The voice frames handed on, as bytes"""
    return [bytes.fromhex(x["v"]) for x in lines if x["ev"] == "voice"]


def summary(lines):
    """One dict for an off-air check: calls, the last call's addresses (with their dialed numbers), format and late
    entry, the channel code of the header seen, frames, voice frames handed on and held, fields that failed, frames
    of another channel code, end frames, and from disc the syncs and the fitted outer deviation (median, Hz)"""
    calls = [x for x in lines if x["ev"] in ("call_start", "call_update")]
    last = next((x for x in reversed(calls) if x["have_ids"]), None)
    hdr = next((x for x in lines if x["ev"] == "frame" and x["kind"] == "header"), None)
    st = next((x for x in lines if x["ev"] == "stats"), None)
    c = st["call"] if st else {}
    devs = [x["dev_hz"] for x in lines if x["ev"] == "sync" and "dev_hz" in x and x["id"] == 1]
    return {"calls": sum(1 for x in lines if x["ev"] == "call_start"),
            "called": last["called"] if last else None, "own": last["own"] if last else None,
            "called_dial": last["called_dial"] if last else None, "own_dial": last["own_dial"] if last else None,
            "all": last["format"] == 0 if last else None, "late": calls[0]["late"] if calls else None,
            "header_cc": hdr["cc"] if hdr else None, "headers": sum(1 for x in lines if x["ev"] == "frame" and
                                                                   x["kind"] == "header"),
            "frames": c.get("frames", 0), "voice": c.get("voice", 0), "voice_held": c.get("voice_held", 0),
            "crc_fail": c.get("hi_fail", 0) + c.get("cch_fail", 0), "other_cc": c.get("cc_rejects", 0),
            "fec_bits": c.get("fec_bits", 0), "ends": c.get("ends", 0),
            "syncs": sum(1 for x in lines if x["ev"] == "sync"),
            "fs1": sum(1 for x in lines if x["ev"] == "sync" and x["id"] == 0),
            "fs2": sum(1 for x in lines if x["ev"] == "sync" and x["id"] == 1),
            "fs3": sum(1 for x in lines if x["ev"] == "sync" and x["id"] == 2),
            "dev_hz": statistics.median(devs) if devs else None}


def summary_text(m):
    dev = "" if m["dev_hz"] is None else "; fitted outer level %.0f Hz (about %.0f Hz of deviation)" % (
        m["dev_hz"], m["dev_hz"] / DEV_READS)
    if not m["calls"]:
        return "no call: frames %d, another channel code %d, header channel code %s%s" % (
            m["frames"], m["other_cc"], m["header_cc"], dev)
    return ("%s -> %s%s%s; header channel code %s, frames %d, voice frames %d (held %d), CRC failures %d, end frames %d%s"
            % (id_text(m["own"], m["own_dial"]), id_text(m["called"], m["called_dial"]), " (call all)" if m["all"] else "",
               " (late)" if m["late"] else "", m["header_cc"], m["frames"], m["voice"], m["voice_held"], m["crc_fail"],
               m["ends"], dev))


def show(lines, as_json):
    if as_json:
        for x in lines:
            print(json.dumps(x))
        return
    for x in lines:
        ev = x["ev"]
        if ev == "frame" and x["kind"] == "header":
            hi = [("%s (%d fixed)" % ("%s -> %s" % (id_text(h["own"], h["own_dial"]), id_text(h["called"], h["called_dial"])),
                                      h["errs"])) if h["errs"] >= 0 else "CRC failed" for h in (x["hi0"], x["hi1"])]
            print("header: channel code %d (%d symbols off), HI0 %s, HI1 %s" % (x["cc"], x["cc_errs"], hi[0], hi[1]))
        elif ev == "frame" and x["kind"] == "frame":
            cch = ("frame %d of 4, ID part %03x (%d fixed)" % (x["fn"] + 1, x["id"], x["cch_errs"])) \
                if x["cch_errs"] >= 0 else "control channel field failed"
            print("frame %d: %s%s" % (x["i"], cch, "" if x["synced"] or x["second"] else " (no FS2)"))
        elif ev == "frame":
            print("end frame%s" % ("" if x["end_errs"] >= 0 else ": neither copy reads"))
        elif ev in ("call_start", "call_update"):
            print("%s: %s%s" % (ev.replace("_", " "), ("%s -> %s" % (id_text(x["own"], x["own_dial"]),
                                                                     id_text(x["called"], x["called_dial"])))
                                if x["have_ids"] else "addresses not in yet", " late" if x["late"] else ""))
        elif ev == "call_end":
            print("call end")
        elif ev == "gen":
            print("wrote %d symbols, %d frames, %d voice frames, %d bit errors" % (x["syms"], x["frames"],
                                                                              x["voice_given"], x["bit_errors_applied"]))
        elif ev == "mod":
            print("wrote %d symbols as samples at %d Hz, deviation %.0f Hz" % (x["syms"], x["rate"], x["dev_hz"]))
    if any(x["ev"] == "stats" for x in lines):
        print(summary_text(summary(lines)))


def selftest():
    fails = []
    with tempfile.TemporaryDirectory() as tmp:
        def p(n):
            return os.path.join(tmp, n)

        def check(what, ok, detail):
            print("%s %s: %s" % ("ok  " if ok else "FAIL", what, detail))
            if not ok:
                fails.append(what)

        # Symbols both ways: 24-bit addresses, the voice in order, one end frame
        e = gen(p("a.dibits"), cc=12, called="1234567", own="999****", frames=48, lead=40, tail=40, random_voice=3)
        lines = decode(p("a.dibits"), cc=12)
        m = summary(lines)
        sent = [bytes.fromhex(v) for v in e["voice"]]
        check("symbols both ways", m["calls"] == 1 and m["called"] == 0x1B91FD and m["own"] == 0xDF6767 and
              m["own_dial"] == "999****" and m["header_cc"] == 12 and not m["late"] and m["crc_fail"] == 0 and
              m["ends"] == 1 and len(sent) == 48 and voice(lines)[:48] == sent and m["fec_bits"] == 0, summary_text(m))
        # The receiver on another channel code takes nothing
        m = summary(decode(p("a.dibits"), cc=13))
        check("another channel code", m["calls"] == 0 and m["voice"] == 0 and m["other_cc"] > 0, summary_text(m))
        # A Common ID call to all, with bit errors
        gen(p("b.dibits"), cc=63, called="cid:255", own="cid:7", frames=64, lead=40, tail=40, all_call=True, ber=0.004)
        m = summary(decode(p("b.dibits"), cc=63))
        check("Common ID, call all, bit errors", m["calls"] == 1 and m["called"] == 0xFFFFFF and m["own"] == 0x07FFFF and
              m["all"] and m["fec_bits"] > 0 and m["voice"] >= 56, summary_text(m))
        # Late entry: the header cut off, the addresses from the superframe
        raw = open(p("a.dibits"), "rb").read()
        with open(p("late.dibits"), "wb") as f:
            f.write(raw[(40 + 192 + 20) // 4:])
        m = summary(decode(p("late.dibits"), cc=12))
        check("late entry", m["calls"] == 1 and m["late"] and m["called"] == 0x1B91FD and m["own"] == 0xDF6767 and
              m["headers"] == 0 and 0 < m["voice"] < 48, summary_text(m))
        # Speech frames come out as they went in
        if os.path.exists(SPEECH):
            gen(p("s.dibits"), cc=5, frames=60, lead=40, tail=40, voice_file=SPEECH)
            lines = decode(p("s.dibits"), cc=5)
            check("speech frames", b"".join(voice(lines)[:60]) == open(SPEECH, "rb").read()[:60 * 9],
                  summary_text(summary(lines)))
        # Through the model transmitter and the soft modem at two tap rates; the fitted level follows the deviation
        for rate, scale, lo, hi in ((24000, 100, 0.94, 1.06), (8000, 100, 0.90, 1.10), (24000, 80, 0.75, 0.85)):
            mod(p("a.dibits"), p("a.raw"), rate=rate, full=5000, dev_scale=scale, noise=30)   # Hz
            lines = disc(p("a.raw"), rate, cc=12, full=5000)
            m = summary(lines)
            ok = m["calls"] == 1 and m["called"] == 0x1B91FD and m["fs1"] == 1 and m["fs2"] == 6 and m["fs3"] == 1 and \
                voice(lines)[:48] == sent and m["dev_hz"] is not None and lo * DEV_HZ <= m["dev_hz"] <= hi * DEV_HZ
            check("soft modem at %d Hz, deviation %d%%" % (rate, scale), ok, summary_text(m))
        # Twice or half the deviation is not dPMR's levels: nothing is taken
        for scale in (200, 50):
            mod(p("a.dibits"), p("a.raw"), rate=24000, full=8000, dev_scale=scale, noise=30)
            m = summary(disc(p("a.raw"), 24000, cc=12, full=8000))
            check("deviation %d%% refused" % scale, m["calls"] == 0, summary_text(m))
        # The address forms
        ok = address("1234567") == 0x1B91FD and address("9999999") == 0xDF61AF and address("7654321") == 0xAAFDBB and \
            address("*******") == ID_ALL and address("3******") == ID_ALL_FIRST + 3 and address("cid:7") == 0x07FFFF
        check("address forms", ok, "dialed numbers, all call, Common ID")
    print("dpmrtool selftest: %s" % ("ok" if not fails else "FAILED: " + ", ".join(fails)))
    return 1 if fails else 0


def main():
    ap = argparse.ArgumentParser(description="dPMR on the bench through the firmware's own code")
    sub = ap.add_subparsers(dest="cmd", required=True)
    g = sub.add_parser("gen")
    g.add_argument("path")
    g.add_argument("--expect", help="what the transmission holds, as JSON")
    g.add_argument("--cc", type=int, default=0, help="channel code number, 0 to 63")
    g.add_argument("--called", default="cid:1", help="the called ID: an address, a dialed number, or cid:N")
    g.add_argument("--own", default="cid:1", help="the sender's ID, likewise")
    g.add_argument("--all", action="store_true", help="communication format call all")
    g.add_argument("--frames", type=int, default=48, help="voice frames (20 ms each)")
    g.add_argument("--lead", type=int, default=40, help="preamble symbols ahead of the transmission's own")
    g.add_argument("--tail", type=int, default=40)
    g.add_argument("--voice-file", help="9-byte AMBE+2 frames (tests/data/voice/*.ambe)")
    g.add_argument("--ber", type=float, default=0)
    d = sub.add_parser("decode")
    d.add_argument("path")
    d.add_argument("--cc", type=int, default=0)
    d.add_argument("--unpacked", action="store_true")
    d.add_argument("--records", action="store_true")
    d.add_argument("--json", action="store_true")
    d.add_argument("--voice", metavar="OUT", help="the voice frames handed on into OUT (.ambe)")
    s = sub.add_parser("disc")
    s.add_argument("path")
    s.add_argument("--rate", type=int, required=True, help="samples a second")
    s.add_argument("--full", type=float, help="the deviation at full scale, Hz")
    s.add_argument("--counts-per-khz", type=float)
    s.add_argument("--cc", type=int, default=0)
    s.add_argument("--invert", action="store_true")
    s.add_argument("--hp-hz", type=float)
    s.add_argument("--slope-hz", type=float)
    s.add_argument("--json", action="store_true")
    s.add_argument("--voice", metavar="OUT")
    m = sub.add_parser("mod")
    m.add_argument("path")
    m.add_argument("out")
    m.add_argument("--rate", type=int, default=24000)
    m.add_argument("--full", type=float, default=5000)
    m.add_argument("--dev-scale", type=float, default=100)
    m.add_argument("--noise", type=float, default=0)
    m.add_argument("--no-shaper", action="store_true", help="root raised cosine alone")
    m.add_argument("--invert", action="store_true")
    sub.add_parser("selftest")
    a = ap.parse_args()
    if a.cmd == "selftest":
        return selftest()
    try:
        if a.cmd == "gen":
            gen(a.path, a.expect, a.cc, a.called, a.own, a.frames, a.lead, a.tail, a.all, a.voice_file, a.ber)
            return 0
    except ValueError as e:
        sys.exit("dpmrtool: %s" % e)
    if a.cmd == "mod":
        show(mod(a.path, a.out, a.rate, a.full, a.dev_scale, a.noise, shaper=not a.no_shaper, invert=a.invert), False)
        return 0
    if a.cmd == "decode":
        lines = decode(a.path, a.cc, a.unpacked, a.records)
    else:
        lines = disc(a.path, a.rate, a.cc, a.full, a.counts_per_khz, a.invert, a.hp_hz, a.slope_hz)
    show(lines, a.json)
    if a.voice:
        with open(a.voice, "wb") as f:
            f.write(b"".join(voice(lines)))
    return 0 if summary(lines)["calls"] else 1


if __name__ == "__main__":
    sys.exit(main())
