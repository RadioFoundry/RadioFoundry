#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""
scan_tune: recommend a radio's scan settings, lever by lever, against the SDR bench (ER #356). The sweep side of
tests/hil/test_scan_timing.py: the same zone, squelch, watch and calls (tests/hil/scan_bench.py), with the stop's
times set live. Needs a bench build (CONFIG_SCAN_BENCH): docs/dev/scan-timing.md has the steps for a board.

    scan_tune.py --allow-rf --bench-api ADDR [--tx-mhz MHz,...] [--band 440:450] [--channels 10] [--modes fm,ctcss,dmr,dmr_rpt,p25,nxdn]
                 [--reps 3] [--check] [--set dwell=100,150 ...] [--park] [--no-descend] [--out DIR]

1. Writes the bench zone (scan_bench.make_bench_zone; Radio.hil_edit: harness entries only) on the rig's transmit frequencies
   (tx_mhz, as the HIL) within --band, or the part of the radio's band the bench transmits on. Takes the zone
   back and restores the squelch and the scan settings at the end.
2. The squelch: the loosest level shut on the band's noise, read on every FM channel (the strictest of them), set for
   the run as test_scan_every_mode does. Recommended as the board's least default squelch. A zone with no FM
   channel runs at the default level.
3. --park: each channel's decode time with no scan, the floor under any scan's latency.
4. --check: the board's own times as built, and main's defaults beside them (no search). --set name=v1,v2: the
   cartesian product of the lists.
   First, how long after each mode's key-up its carrier reaches the radio (Bench.onsets): the calls are timed from it.
5. The gate (unless --no-gate): each channel parked, a call keyed; FM and CTCSS need the noise reading's median under
   the squelch line and the squelch open through the call, DMR the call heard. A channel failing it is moved as below.
   A bench build only (it needs bench.rx_ms). A baseline at Default: a channel that stops the scan on another has a
   bench or RF problem, not a timing one: the zone is put back, that frequency moved to the nearest clear transmit
   frequency, and the run begins again (twice at most). A mode that misses at Default (its channels heard parked) is
   slower than the defaults assume: its probe climbs in the search.
6. The search (unless --no-descend): each lever on each mode it moves, alone, from the value known to catch calls
   toward its floor (the fastest it could be) on that mode's channels: gross steps, doubling while calls are caught,
   then halving at the first miss down to RES_MS. A probe that misses at Default climbs, doubling up to CEIL, then
   halves down; only probes climb (a longer dwell would pass too, slowing every empty stop). A lever's least is the slowest
   its modes need (one value serves them all). Each is searched with the others as they stand and left at
   its least; passes repeat (the levers interact: a shorter settle leaves the dwell less to read), each only
   pushing faster from the last answer, until no lever moves (MAX_PASSES). The recommended set is checked with --reps x 2.
7. Both figures per lever: the least that worked and the recommendation, MARGIN slower.

Transmits: only with --allow-rf, only on the zone's frequencies, at --power-dbm.
"""

import argparse
import contextlib
import itertools
import json
import os
import signal
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [HERE, os.path.join(HERE, ".."), os.path.join(HERE, "..", "..", "tests", "hil")]

import cps_client                   # noqa: E402
import scan_bench as sb             # noqa: E402
from rfoundry_hil import Radio, SdrBench   # noqa: E402
from rfoundry_debug import as_int, pick_port   # noqa: E402

# Each lever's search runs from main's default (core/radio/radio_sm.h, scan.h: known to catch calls) toward its
# floor, the fastest it could be (one 25 ms status poll; CTCSS decodes in 100 ms at best; a DMR voice superframe is
# 360 ms; a P25 voice frame and its NID come every 180 ms). The modes each lever moves
DEFAULT = {"settle": 50, "dwell": 150, "fm_probe": 350, "dmr_probe": 700, "air_probe": 700}
FLOOR = {"settle": 25, "dwell": 25, "fm_probe": 100, "dmr_probe": 360, "air_probe": 180}
# The slowest a probe climbs to when a mode misses at Default (a decode slower than the defaults assume). Only the
# probes climb: a longer settle only ignores more of the stop, and a longer dwell would also pass (the scan listening
# longer before it probes) while slowing every empty stop of every mode
CEIL = {"fm_probe": 1400, "dmr_probe": 2800, "air_probe": 2800}
SEARCH = (("settle", ("fm", "ctcss", "dmr", "dmr_rpt", "p25", "nxdn", "ysf")),
          ("dwell", ("fm", "ctcss", "dmr", "dmr_rpt", "p25", "nxdn", "ysf")), ("fm_probe", ("ctcss",)),
          ("dmr_probe", ("dmr", "dmr_rpt")), ("air_probe", ("p25", "nxdn", "ysf")))
SQUELCH = 5             # the default squelch level, for a zone with no FM channel to read the noise on
RES_MS = 5              # no finer: the scan reads the receiver every 25 ms poll
MAX_SETS = 20           # sets per lever, mode and pass, at most (a safety stop, not a resolution)
MAX_PASSES = 4
MARGIN = 0.10           # the recommendation: the least value that caught every call, this much slower


def label_of(levers):
    return " ".join(f"{k}={v}" for k, v in sorted(levers.items()))


def zone_squelch(radio, plan):
    """The strictest of the FM channels' quiet levels (each: the loosest level shut on its noise), with the noise.
    None with no FM channel in the zone"""
    worst, noise = 0, []
    for pos, (_, m, hz) in enumerate(plan):
        if m not in ("fm", "ctcss"):
            continue
        radio.link.zone_pos(pos)
        radio.wait_for(lambda x: x.get("zone_pos") == str(pos), 3.0, what=f"zone position {pos}")
        time.sleep(0.3)
        level, n = sb.quiet_squelch(radio)
        print(f"  {hz / 1e6:.4f}: noise {min(n)}-{max(n)}, quiet at squelch {level}")
        worst, noise = max(worst, level), noise + n
    radio.link.zone_pos(0)
    return worst if noise else None, noise


def home(bench, name, mode, reps, base, step, say, check_start=False):
    """The least value of lever name that catches every call on mode's channels, the other levers at base, from
    base[name] down: steps of step while calls are caught, doubling each (the gross moves); at the first miss the edge
    is bracketed and halved down to RES_MS. check_start: base[name] is not known good (the mode missed at Default):
    it is tried first, and on a miss the lever climbs, doubling, up to CEIL; nothing caught there leaves it where it
    began. Returns (least, [(ms, passed)])"""
    tried = []
    # The radio stretches a dwell under the settle to the settle: a value under it was never run, and as a board's
    # define doesn't build
    floor = max(FLOOR[name], base["settle"]) if name == "dwell" else FLOOR[name]

    def ok(v):
        passed = sb.clean(bench.timing(f"{name}={v} on {mode}", [mode], reps, levers=dict(base, **{name: v})))
        tried.append((v, passed))
        return passed
    good, bad, step = base[name], None, max(step, RES_MS)
    if check_start and not ok(good):
        bad, up = good, max(good // 2 // RES_MS * RES_MS, RES_MS)
        while len(tried) < MAX_SETS:
            v = min(CEIL[name], bad + up)
            if ok(v):
                good = v
                break
            bad, up = v, up * 2
            if v >= CEIL[name]:
                say(f"{name} on {mode}: no call caught up to {CEIL[name]} ms; left at {base[name]}")
                return base[name], tried
        if bad >= good:
            return base[name], tried
    while bad is None and good > floor and len(tried) < MAX_SETS:
        v = max(floor, (good - step) // RES_MS * RES_MS)
        if not ok(v):
            bad = v
            break
        good, step = v, step * 2
    # Refined to RES_MS, or half the margin where that is coarser (a lever far up the scale)
    while bad is not None and good - bad > max(RES_MS, good * MARGIN / 2) and len(tried) < MAX_SETS:
        v = (good + bad) // 2 // RES_MS * RES_MS
        if v <= bad:
            v = bad + RES_MS
        if ok(v):
            good = v
        else:
            bad = v
    say(f"{name} on {mode}: least {good} ms; tried " + ", ".join(f"{v} {'ok' if p else 'MISSED'}" for v, p in tried))
    return good, tried


def search(bench, modes, reps, say=print, slow=()):
    """The passes (see the top): each lever pushed faster from where it stands, the others as they stand, and left at
    the least that caught every call; the margin goes on at the end (recommend). Pass 1 begins at Default with steps
    of half the range; later passes at the last answer with 2 RES_MS, doubling while calls are caught, so a lever only
    ever moves toward faster and never re-runs ground already covered. Returns (least {lever: ms}, per {lever: {mode:
    ms}}, tried [...], passes)"""
    base, least, per, tried = dict(DEFAULT), {}, {}, []
    for n in range(1, MAX_PASSES + 1):
        moved = False
        order = list(SEARCH if n % 2 else reversed(SEARCH))      # alternate: the first searched takes the slack
        if n == 1 and slow:     # a slow mode's probe climbs first: until it does, every other lever misses there too
            order.sort(key=lambda lv: lv[0] not in CEIL or not set(lv[1]) & set(slow))
        for name, on in order:
            on = [m for m in on if m in modes]
            if not on:
                continue
            say(f"pass {n}, {name}: the others at {label_of({k: v for k, v in base.items() if k != name})}")
            last, per[name] = per.get(name, {}), {}
            for m in on:
                first = (DEFAULT[name] - FLOOR[name]) // 2 if n == 1 else 2 * RES_MS
                at = dict(base, **{name: last.get(m, base[name])})     # each mode from its own last answer
                v, t = home(bench, name, m, reps, at, first, say, check_start=n == 1 and m in slow and name in CEIL)
                per[name][m] = v
                tried += [{"pass": n, "lever": name, "mode": m, "ms": ms, "passed": p} for ms, p in t]
            least[name] = max(per[name].values())
            moved |= base[name] - least[name] > 2 * RES_MS
            base[name] = least[name]
        if not moved:
            say(f"pass {n}: no lever moved more than {2 * RES_MS} ms")
            return least, per, tried, n
    return least, per, tried, MAX_PASSES


def recommend(least):
    """Each lever MARGIN slower than its least passing value, up to 5 ms; past Default only where a mode needed it"""
    return {k: -(-round(v * (1 + MARGIN)) // 5) * 5 if v > DEFAULT[k] else
            min(-(-round(v * (1 + MARGIN)) // 5) * 5, DEFAULT[k]) for k, v in least.items()}


class Abort(KeyboardInterrupt):
    """A stop asked from outside (SIGTERM, SIGHUP) or the watchdog: unwinds as Ctrl-C does, so the codeplug, squelch
    and levers are put back and the port closed"""


def hardened(max_minutes):
    """Signals and a watchdog that end the run through its cleanup; a cleanup that hangs (a dead link) is cut off
    after 2 minutes, so the process never holds the port"""
    def stop(signum, _frame):
        for s in (signal.SIGTERM, signal.SIGHUP):       # a second one would cut the cleanup short
            signal.signal(s, signal.SIG_IGN)
        signal.signal(signal.SIGALRM, lambda *_: os._exit(3))
        signal.alarm(120)
        raise Abort(f"stopped by {signal.Signals(signum).name}")
    for s in (signal.SIGTERM, signal.SIGHUP, signal.SIGALRM):
        signal.signal(s, stop)
    signal.alarm(int(max_minutes * 60))


def rig_tx_mhz(args):
    """The rig's transmit frequencies, MHz, from where the HIL takes them (tests/hil/hil_config.py): --tx-mhz, else
    $RFOUNDRY_HIL_TX_MHZ, else tx_mhz in the rig's file ([board.<id>] before its top level)"""
    import hil_config
    v = args.tx_mhz or os.environ.get(hil_config.env_name("tx-mhz"))
    if not v:
        given = args.hil_config or os.environ.get("RFOUNDRY_HIL_CONFIG")
        if given == "none":
            return []
        path = os.path.expanduser(given or hil_config.DEFAULT_FILE)
        if not os.path.exists(path):
            if given:
                sys.exit(f"the rig's file {path} doesn't exist")
            return []
        import tomllib
        with open(path, "rb") as f:
            data = tomllib.load(f)
        v = data.get("board", {}).get(args.hil_board or "", {}).get("tx_mhz", data.get("tx_mhz", []))
    items = v if isinstance(v, (list, tuple)) else str(v).replace(",", " ").split()
    return [float(x) for x in items]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--allow-rf", action="store_true", help="the bench transmits (required)")
    ap.add_argument("--bench-api", required=True, help="the SDR bench board's address")
    ap.add_argument("--power-dbm", type=float, default=-10.0, help="the bench's level at its antenna")
    ap.add_argument("--radio-port", default=None)
    ap.add_argument("--band", default=None, help="MHz lo:hi (default: where the bench and the radio overlap)")
    ap.add_argument("--freqs", default=None, help="MHz,MHz,... (one channel each, alternated low and high), each one "
                                                  "of the rig's transmit frequencies, instead of all of them")
    ap.add_argument("--tx-mhz", default=None, help="MHz,MHz,...: where the bench may transmit (default "
                                                   "$RFOUNDRY_HIL_TX_MHZ, else tx_mhz in the rig's file, as the HIL)")
    ap.add_argument("--hil-config", default=None, help="the rig's file (default $RFOUNDRY_HIL_CONFIG, else "
                                                       "~/.config/rfoundry/hil.toml)")
    ap.add_argument("--hil-board", default=os.environ.get("RFOUNDRY_HIL_BOARD"),
                    help="the [board.<id>] table in the rig's file whose tx_mhz applies (default $RFOUNDRY_HIL_BOARD)")
    ap.add_argument("--channels", type=int, default=10, help="two of each mode by default")
    ap.add_argument("--modes", default=",".join(sb.MODES), help="in turn over the channels (P25, NXDN when built)")
    ap.add_argument("--test-modes", default=None, help="key only these modes' channels (default: all the zone's)")
    ap.add_argument("--bench-hears", action="store_true",
                    help="the bench board has receive channels on the zone's frequencies: it times each key-up's RF")
    ap.add_argument("--fm-signal", choices=("speech", "tone", "carrier"), default="speech",
                    help="FM's call: the test speech (default, as a talker), a steady 1 kHz tone (full deviation all "
                         "the time: a noise squelch's worst case) or the bare carrier")
    ap.add_argument("--fm-level", type=float, default=1.0, help="the speech's peaks or the tone's level, of the 2.5 kHz deviation")
    ap.add_argument("--squelch", type=int, default=None, help="the run's squelch (default: the zone's quiet level)")
    ap.add_argument("--trace", action="store_true", help="print what the scan did on the call's channel")
    ap.add_argument("--park", action="store_true", help="first, with no scan: each channel's decode time")
    ap.add_argument("--check", action="store_true",
                    help="the board's own times as built, then main's defaults; no search")
    ap.add_argument("--set", action="append", help="name=v1,v2 (ms): " + ", ".join(sb.LEVERS))
    ap.add_argument("--no-descend", action="store_true", help="no lever descent, no recommendation")
    ap.add_argument("--reps", type=int, default=3, help="calls per channel and timing set")
    ap.add_argument("--callsign", default=None, help="the caller in YSF calls (the ysf mode needs it)")
    ap.add_argument("--call-s", type=float, default=4.0, help="each call's length")
    ap.add_argument("--idle-s", type=float, default=8.0, help="the silent stop-rate measure")
    ap.add_argument("--out", default=None, help="results directory (default ./scan-tune-<time>)")
    ap.add_argument("--max-minutes", type=float, default=240, help="the watchdog: the run ends (cleanly) after this")
    ap.add_argument("--keep-freqs", action="store_true", help="no clear-frequency check (spurs, other users)")
    ap.add_argument("--first-visit", type=float, default=sb.FIRST_VISIT,
                    help="a set passes with this share of calls held on the first visit after the key-up")
    ap.add_argument("--no-gate", action="store_true", help="no parked check of each channel before the timing")
    args = ap.parse_args(argv)
    if not args.allow_rf:
        sys.exit("the bench transmits: run with --allow-rf")
    args.no_descend = args.no_descend or args.check
    hardened(args.max_minutes)
    sb.FIRST_VISIT = args.first_visit
    try:
        with sb.port_lock(pick_port(args.radio_port)):
            run_tool(args)
    except sb.SetupError as e:
        sys.exit(str(e))
    except Abort as e:
        sys.exit(f"{e}: the codeplug, squelch and scan settings were put back")


@contextlib.contextmanager
def put_back(radio):
    """The radio on the zone and channel (or in the VFO) it was found on, after the block: a test's fixture does it
    for the HIL"""
    snap = radio.snapshot()
    try:
        yield
    finally:
        try:
            radio.restore(snap)
        except Exception as e:      # the link is gone: the run's own error says more
            print(f"the radio wasn't put back on its channel: {e}")


def run_tool(args):
    radio = Radio(args.radio_port)
    if as_int(radio.link.view(["features"]).get("scan.built"), 0) != 1:
        sys.exit("built without CONFIG_SCAN")
    if not sb.has_bench_view(radio):
        if not args.check or args.set:
            sys.exit("a default build (no scan bench keys): only --check runs on it; flash a bench build to search")
        print("a default build: the board's own times only, timed on the host's clock")
    with put_back(radio):
        tune(args, radio)


def tune(args, radio):
    bench = SdrBench(allow_rf=True, api=args.bench_api, lease_max=1800, wait_max=120)
    bench.power_dbm = args.power_dbm
    span = tuple(float(x) for x in args.band.split(":")) if args.band else sb.bench_span(radio, bench)
    if span is None:
        sys.exit("the bench transmits on none of the radio's bands")
    built = [m for m in args.modes.split(",") if m not in sb.STORED or sb.STORED[m] in radio.features()]
    modes = sb.sendable(bench, built)
    if modes != built:
        print(f"no {', '.join(m for m in built if m not in modes)}: the bench board doesn't send it")

    probe = radio.codeplug_read()
    lo, hi = cps_client.SETTINGS_AREA
    stored = [m for m in modes if m in sb.STORED]
    if stored and cps_client.area_state(bytes(probe[lo:hi])) != "valid":
        # A tag in an area the radio didn't have can't be taken back: the radio keeps a valid area over an erased
        # one (codeplug-settings.md 6). A radio with no area yet gets one by writing a valid area with no entries
        print(f"no {', '.join(stored)}: the codeplug settings area isn't valid, so a channel tag couldn't be removed")
        modes = [m for m in modes if m not in sb.STORED]
    # The zone's channels are the rig's transmit frequencies in the bench's span, as test_scan_timing plans them: the
    # bench may transmit on no other (the HIL's own refusal only guards a pytest run), so a busy one moves only to
    # another of them
    tx = [round(f * 1e6) for f in rig_tx_mhz(args) if span[0] <= f <= span[1]]
    if not tx:
        sys.exit(f"no transmit frequency (--tx-mhz, $RFOUNDRY_HIL_TX_MHZ or tx_mhz in the rig's file) in the bench's "
                 f"span {span[0]:g}-{span[1]:g} MHz")
    if args.freqs:
        hzs = sb.alternate(float(f) for f in args.freqs.split(","))
        off = [h for h in hzs if h not in tx]
        if off:
            sys.exit(f"not among the rig's transmit frequencies in the bench's span {span[0]:g}-{span[1]:g} MHz: " +
                     ", ".join(f"{h / 1e6:.4f}" for h in off))
    else:
        hzs = sb.alternate(h / 1e6 for h in tx)[:args.channels]
    if not args.keep_freqs:
        print("clear frequencies, the bench silent:")
        hzs, _ = sb.clear_frequencies(radio, hzs, allowed=tx)
    # A mode with no channel gets no calls, and a set with no calls passes: its times would end at the floor
    if len(hzs) < len(modes):
        sys.exit(f"{len(hzs)} frequencies for {len(modes)} modes: leave some out (--modes) or give more")
    if not tested_modes(args, modes):
        sys.exit(f"none of --test-modes {args.test_modes} is in the zone ({', '.join(modes)})")
    bad = set()
    for attempt in range(REPLANS + 1):
        try:
            return zone_run(args, radio, bench, probe, hzs, modes)
        except Replan as e:
            bad |= e.missed
            if attempt == REPLANS:
                sys.exit("channels still miss calls at Default: " + ", ".join(f"{h / 1e6:.4f}" for h in e.missed))
            print("failed parked or missed at Default, moving: " +
                  ", ".join(f"{h / 1e6:.4f}" for h in sorted(e.missed)))
            hzs = sb.move_frequencies(radio, hzs, e.missed, avoid=bad, allowed=tx)
            if len(hzs) < len(modes):
                sys.exit(f"{len(hzs)} clear transmit frequencies after the move, {len(modes)} modes")


REPLANS = 2


class Replan(Exception):
    """Channels that failed parked, or stopped the scan on the wrong channel at Default: a bench or RF problem there,
    not timing"""

    def __init__(self, missed):
        super().__init__(missed)
        self.missed = missed


def tested_modes(args, modes):
    return [m for m in dict.fromkeys(modes) if not args.test_modes or m in args.test_modes.split(",")]


def zone_run(args, radio, bench, probe, hzs, modes):
    plan = sb.bench_plan(probe, hzs, modes)
    print("zone:", ", ".join(f"{m} {hz / 1e6:.4f}" for _, m, hz in plan))
    tested = tested_modes(args, modes)

    out = args.out or f"scan-tune-{time.strftime('%Y%m%d-%H%M%S')}"
    os.makedirs(out, exist_ok=True)
    rec, least = {}, {}
    with radio.hil_edit(lambda img: sb.make_bench_zone(img, plan)), tempfile.TemporaryDirectory() as tmp, \
            open(os.path.join(out, "results.jsonl"), "a") as log:
        try:
            size = sb.go_to_zone(radio, sb.ZONE_NAME)
        except sb.SetupError as e:
            sys.exit(str(e))
        assert size == len(plan), f"the bench zone shows {size} channels, {len(plan)} written"
        print("squelch, the bench off:")
        quiet, noise = zone_squelch(radio, plan)
        sql = next(x for x in (args.squelch, quiet, SQUELCH) if x is not None)
        if quiet is not None:
            rec["squelch"] = quiet
        log.write(json.dumps({"squelch": quiet, "noise": [min(noise), max(noise)] if noise else None}) + "\n")
        signals = sb.Signals(bench, args.call_s, tmp, args.fm_signal, args.fm_level)
        signals.callsign = args.callsign
        run = sb.Bench(radio, bench, signals, plan, call_s=args.call_s, idle_s=args.idle_s, hear=args.bench_hears,
                       log=log)
        try:
            with sb.scan_settings(radio), sb.squelch_at(radio, sql):
                print("the bench's calls, the radio parked in FM:")
                run.onsets(tested, sql)
                if args.park:
                    parked = run.parked(tested, args.reps)
                    for m in dict.fromkeys(r["mode"] for r in parked):
                        v = sorted(r["heard_ms"] for r in parked if r["mode"] == m and r["heard_ms"] is not None)
                        n = sum(1 for r in parked if r["mode"] == m)
                        print(f"parked {m:7}: heard {len(v)}/{n}" + (f", {v[0]}-{v[-1]} ms" if v else ""))
                if args.check:
                    run.timing("board", tested, args.reps, trace=args.trace)
                    if sb.has_bench_view(radio):
                        run.timing("main defaults", tested, args.reps, levers=DEFAULT, trace=args.trace)
                lists = {}
                for spec in args.set or []:
                    name, _, vals = spec.partition("=")
                    if name not in sb.LEVERS:
                        sys.exit(f"--set {name}: one of {', '.join(sb.LEVERS)}")
                    lists[name] = [int(v) for v in vals.split(",")]
                for combo in itertools.product(*lists.values()) if lists else ():
                    levers = dict(zip(lists, combo))
                    run.timing(label_of(levers), tested, args.reps, levers=levers, trace=args.trace)
                if not args.no_gate and not sb.has_bench_view(radio):
                    print("a default build: no parked check (it reads when the radio began to hear, a bench key)")
                elif not args.no_gate:
                    print("channels, parked:")
                    bad = run.gate(tested, sql)
                    whole = [m for m in tested if all(hz in bad for _, mm, hz in plan if mm == m)]
                    if whole:
                        sys.exit(f"every {', '.join(whole)} channel failed parked: raise --power-dbm or check the "
                                 f"radio in that mode")
                    if bad:
                        raise Replan(set(bad))
                if not args.no_descend:
                    base = run.timing("Default levers", tested, args.reps, levers=DEFAULT)
                    # A mode that missed at Default, its channels heard parked: the defaults are too fast for this
                    # receiver there, so its levers are tried at Default first and climb (home). Wrong stops are a
                    # channel's problem: moved
                    wrong = {t["mhz"] * 1e6 for r in base for t in r["trials"] if t["wrong"]}
                    if wrong:
                        raise Replan({round(h) for h in wrong})
                    slow = [r["mode"] for r in base if not sb.clean([r])]
                    if slow:
                        print(f"slower than Default needed on {', '.join(slow)}: those levers climb from Default")
                    least, per, tried, passes = search(run, tested, args.reps, slow=slow)
                    rec.update(recommend(least))
                    print("checking the recommendation:", label_of(recommend(least)))
                    check = run.timing("recommended", tested, args.reps * 2, levers=dict(DEFAULT, **recommend(least)))
                    rec["checked"] = sb.clean(check)
                    log.write(json.dumps({"least": least, "per_mode": per, "passes": passes, "tried": tried,
                                          "recommended": rec}) + "\n")
        finally:
            sb.set_levers(radio, {})
    print("\n" + sb.table(run.rows))
    if rec:
        print(f"\n{'':10} {'worked':>7} {'recommended':>12} {'floor':>6} {'Default':>8}   "
              f"(ms; recommended = the least that worked + {MARGIN:.0%})")
        for k, v in rec.items():
            if k in FLOOR:
                print(f"  {k:10} {least.get(k, ''):>7} {v:>12} {FLOOR[k]:>6} {DEFAULT[k]:>8}")
            elif k == "checked":
                print(f"  recommended set checked with --reps x 2: {'every call caught' if v else 'MISSED CALLS'}")
            else:
                print(f"  {k:10} {v}")
    print(f"\nresults: {os.path.join(out, 'results.jsonl')}")


if __name__ == "__main__":
    main()
