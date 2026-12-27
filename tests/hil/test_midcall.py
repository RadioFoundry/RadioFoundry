# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Tuning during calls (opt-in RF: --allow-rf, --allow-codeplug-write, a bench board, --tune-a-mhz, --tune-b-mhz). The
radio is on channel A and changes to channel B, timeslot, talk group or digital monitor while the bench sends calls on
either channel, both or none. The radio never transmits: its channels are scratch ones, receive only.

A call passes only when its voice plays: the frames that leave the decoder are counted (Radio.voice_copy on a radio
whose modem plays DMR voice), so a call that is shown, with its talker and its bursts counted, and stays silent fails.
midcall.py has the cases and the checks, test_midcall_checks.py runs those checks on made-up radios.

| Case | On channel A | On channel B | The radio |
|---|---|---|---|
| active_active | a call | a call | plays B's from the change on, shows nothing of A's |
| idle_active | - | a call | the same: a late entry |
| active_idle | a call | - | stops playing, shows no call |
| idle_idle_active | - | a call, after the change | plays all of it |
| active_idle_active | a call | a call, after the change | quiet, then plays all of B's |
| away_back | a call | - | changes to B and back in the same call: plays the rest |
| away_back_ended | a call, then another | - | back after the first call ended: plays all of the next |

The bench sends every call of a run in one keying: a repeater's channel is on the air all the time, a direct, P25,
NXDN or YSF call only while it lasts. Calls on two channels, and calls that start late, need a bench transmitter that
sends I/Q."""
import contextlib
import os
import tempfile
import time

import pytest

import midcall
from hil_config import rig
from midcall import CASES, CHANGE_AT, LEAD_S, LONG, SHORT, SRC_A, SRC_B, Call
from rfoundry_hil import DebugLinkError, as_int, skip, speech_file
from test_dmr_outbound_voice import _hear_all

ZONE, ZONE_2 = "HIL tune", "HIL tune 2"
SPLIT_HZ = 1000000          # a repeater channel's TX offset (never keyed: the channels are receive only)
TG = 9                      # a channel with no contact talks to it
UNLISTED, UNLISTED_2 = 91, 92   # talk groups no tuning channel lists: shown, and played with digital monitor only
NXDN_READY_S = 20.0         # a modem that restarts its chip for NXDN takes seconds
DMR_KINDS = {"repeater": "R", "direct": "D"}
DIGITAL = ("p25", "nxdn", "ysf")
# From a call's first symbol to its speech: the DMR headers; P25's lead and header; NXDN's and YSF's lead and header
SPEECH_AFTER_S = {"dmr": 0.18, "p25": 0.10, "nxdn": 0.33, "ysf": 0.20}

pytestmark = [pytest.mark.rf, pytest.mark.codeplug_write, pytest.mark.bench_service, pytest.mark.bench_modem,
              pytest.mark.hil_channels("dmr")]


# ── the channels ──

class Tune:
    """The scratch channels, and the radio on them. chans: {key: (zone index, position, channel number, mode)}"""

    def __init__(self, radio, a_hz, b_hz, cc, chans, missing):
        self.radio, self.hz, self.cc, self.chans, self.missing = radio, {"A": a_hz, "B": b_hz}, cc, chans, missing

    def need(self, *modes):
        for m in modes:
            kind, reason = self.missing.get(m, (None, None))
            if kind == "not_built":
                skip("not_built", reason)
            elif kind == "no_hw":
                skip("no_hw", reason)
            elif kind == "opt_in":
                skip("opt_in", reason)
            elif kind is not None:
                skip("state", reason)

    def go(self, key):
        """The radio on channel key, receiving"""
        zone, pos, number, mode = self.chans[key]
        r, link = self.radio, self.radio.link
        v = r.core()
        if v.get("vfo") == "1":
            v = r._req_until(lambda: link.vfo(False), lambda x: x.get("vfo") == "0", "VFO off")
        if v.get("zone_index") != str(zone):
            r._req_until(lambda: link.zone(zone), lambda x: x.get("zone_index") == str(zone), f"zone {zone}")
        r._req_until(lambda: link.zone_pos(pos),
                     lambda x: x.get("channel_number") == str(number) and x.get("mode") == mode, f"channel {key}")
        if mode in DIGITAL:
            r.wait_for(lambda x: x.get(f"{mode}.on") == "1" and x.get(f"{mode}.ready", "1") == "1", NXDN_READY_S,
                       sections=(mode,), what=f"{mode.upper()} running on channel {key}")

    def slot(self, ts):
        self.radio._req_until(lambda: self.radio.link.dmr_fields(ts=ts), lambda x: x.get("dmr.ts") == str(ts),
                              f"timeslot {ts}", sections=("dmr",))

    def talk_group(self, tg):
        self.radio._req_until(lambda: self.radio.link.dmr_target(tg), lambda x: x.get("dmr.target_id") == str(tg),
                              f"talk group {tg}", sections=("dmr",))

    def monitor(self, on):
        """Digital monitor on or off, checked: only a release of the monitor key toggles it in DMR"""
        _hear_all(self.radio, on)
        assert self.radio.view(["dmr"]).get("dmr.hear_all") == ("1" if on else "0"), "digital monitor didn't change"


def _missing(radio, pytestconfig, area_ok):
    """{mode: (skip kind, reason)} of the modes this radio or this run can't test"""
    out, feats = {}, radio.features()
    for mode in ("dmr",) + DIGITAL:
        if mode.upper() not in feats:
            out[mode] = ("not_built", f"built without {mode.upper()}")
    if "P25" in feats and radio.view(["p25"]).get("p25v.built") != "1":
        out["p25"] = ("not_built", "built without CONFIG_IMBE: P25 voice can't play")
    for mode, key in (("p25", "p25.fit"), ("nxdn", "nxdn.fit4800"), ("ysf", "ysf.fit")):
        if mode not in out and (as_int(radio.view([mode]).get(key)) or 0) & 1 == 0:
            out[mode] = ("no_hw", f"the radio's air interface can't receive {mode.upper()}")
    if radio.view(["dmr"]).get("dmr.codec") != "1":
        for mode in ("dmr", "nxdn", "ysf"):
            out.setdefault(mode, ("not_built", "no vocoder merged in this firmware (dmr.codec=0): voice can't play"))
    if not pytestconfig.getoption("--callsign"):
        out.setdefault("ysf", ("opt_in", "needs --callsign: a YSF call carries the operator's callsign"))
    if not area_ok:
        for mode in DIGITAL:
            out.setdefault(mode, ("state", "the codeplug settings area isn't valid: the edit couldn't be taken back"))
    return out


@pytest.fixture(scope="module")
def tune(radio, hil_zone, pytestconfig):
    """The scratch zones for the module, taken back after it: ZONE with the pairs of channels the radio can receive,
    ZONE_2 with one more channel on B, for a change of zone"""
    import cps_client
    from hil_zone import FLAG_RX_ONLY, PlanError, scratch_zone
    from test_nxdn import make_nxdn
    from test_p25 import make_p25
    from test_ysf import make_ysf
    a, b = (round(rig(pytestconfig, f"tune-{x}-mhz") * 1e6) for x in "ab")
    assert 25000 <= abs(a - b) <= 50000, "--tune-a-mhz and --tune-b-mhz: 25 to 50 kHz apart"
    for hz in (a, b):
        radio.skip_out_of_band(hz)
    cc = pytestconfig.getoption("--dmr-cc")
    cc = 1 if cc is None else int(cc)
    split = SPLIT_HZ if radio.in_band(max(a, b) + SPLIT_HZ) else -SPLIT_HZ
    lo, hi = cps_client.SETTINGS_AREA
    missing = _missing(radio, pytestconfig, cps_client.area_state(radio.codeplug_read()[lo:hi]) == "valid")

    def record(hz, dmr=False, offset=0, ts=1):
        r = cps_client._channel_record("", hz, hz + offset, dmr, cc=cc, ts=ts)
        r[0x33] |= FLAG_RX_ONLY
        return bytes(r)

    first = {"RA": record(a, True, split), "RB": record(b, True, split), "RB2": record(b, True, split, 2),
             "DA": record(a, True), "DB": record(b, True), "FM": record(a)}
    makers = {"p25": make_p25, "nxdn": make_nxdn, "ysf": make_ysf}
    tagged = {f"{m[0].upper()}{x}": m for m in DIGITAL if m not in missing for x in "AB"}
    first.update({k: record(a if k[1] == "A" else b) for k in tagged})
    numbers = {}

    def edit(img):
        try:
            for zone, records in ((ZONE, first), (ZONE_2, {"RZ": first["RB"]})):
                _, free = scratch_zone(img, zone, [(f"HIL tune {k}", r) for k, r in records.items()])
                numbers.update(zip(records, free))
        except PlanError as e:
            skip("state", f"no scratch zone: {e}")
        for k, mode in tagged.items():
            makers[mode](img, numbers[k])

    radio.go_home()
    with radio.hil_edit(edit) as (_, edited):
        chans = {}
        for i, (_, name, members) in enumerate(cps_client.zones(edited)):
            if name in (ZONE, ZONE_2):
                for k, n in numbers.items():
                    if n in members:
                        chans[k] = (i, members.index(n), n, "fm" if k == "FM" else tagged.get(k, "dmr"))
        assert len(chans) == len(numbers), f"the scratch zones hold {sorted(chans)} of {sorted(numbers)}"
        yield Tune(radio, a, b, cc, chans, missing)
        radio.hil_channel("dmr")            # off the scratch channels before they go


# ── the signals ──

def _talkers(mode, pytestconfig):
    """The talkers of a run's first, second and next call, as the radio shows them"""
    if mode == "ysf":
        return tuple(f"{pytestconfig.getoption('--callsign')}-{x}" for x in "ABC")
    base = 1300 if mode == "nxdn" else 9990300
    return base + 1, base + 2, base + 3


def _speech(pytestconfig, mode, frames):
    """frames of speech for mode, from the start of the test speech, repeated when it is shorter"""
    option, size = ("--imbe", 11) if mode == "p25" else ("--ambe", 9)
    with open(speech_file(pytestconfig, option, size, long=True), "rb") as f:
        data = f.read()
    return (data * -(-frames * size // len(data)))[:frames * size]


def _digital_call(pytestconfig, mode, call):
    """One P25, NXDN or YSF call to what the stored test channel hears, as a carrier's fields"""
    with tempfile.TemporaryDirectory() as tmp:
        path, exp, voice = (os.path.join(tmp, n) for n in ("call.dibits", "call.json", "voice"))
        with open(voice, "wb") as f:
            f.write(_speech(pytestconfig, mode, call.frames))
        if mode == "p25":
            import p25tool
            from test_p25 import RX_TG, STORED_NAC
            p25tool.run(["gen", path, exp, "--nac", f"{STORED_NAC:x}", "--tg", RX_TG, "--src", call.src,
                         "--pairs", call.frames // 18, "--lead", 96, "--tail", 48, "--voice-file", voice])
            fields = {"shape": "c4fm"}
        elif mode == "nxdn":
            import nxdntool
            from test_nxdn import RATES, SHAPE, STORED_RAN
            baud, dev = RATES["4800"]
            nxdntool.run(["gen", path, exp, "--ran", STORED_RAN, "--group", 1, "--src", call.src,
                          "--voice-frames", call.frames, "--lead", baud // 4, "--voice-file", voice])
            fields = {"shape": SHAPE, "baud": baud, "dev_hz": dev}
        else:
            import ysftool
            from test_ysf import BAUD, DEV_HZ, STORED_RX_DGID
            ysftool.gen(path, call.src, STORED_RX_DGID, call.frames, "dn", None, voice)
            fields = {"shape": "rrc", "baud": BAUD, "dev_hz": DEV_HZ}
        with open(path, "rb") as f:
            return dict(fields, hex=f.read().hex(), clip_hz=4064, start_s=call.start_s)


def _signals(tune, pytestconfig, calls, on, seconds):
    """The carriers of a run: on gives each call's (kind, "A" or "B"), kind repeater, direct or a digital mode. A
    repeater with a call is on the air for all of it"""
    import dmr_burst
    dmr = {"shape": "rrc", "dev_hz": 1944, "clip_hz": 4064}
    out, repeaters = [], {}
    for c in calls:
        kind, chan = on(c)
        mhz = tune.hz[chan] / 1e6
        if kind == "repeater":
            repeaters.setdefault(mhz, []).append(
                {"slot": c.slot, "dst": c.tg, "src": c.src, "start_s": c.start_s,
                 "ambe": _speech(pytestconfig, "dmr", c.frames)})
        elif kind == "direct":
            data = dmr_burst.direct(tune.cc, c.tg, c.src, _speech(pytestconfig, "dmr", c.frames))
            out.append(dict(dmr, freq=mhz, start_s=c.start_s, hex=data.hex()))
        else:
            out.append(dict(_digital_call(pytestconfig, kind, c), freq=mhz))
    return [dict(dmr, freq=mhz, start_s=0, hex=dmr_burst.outbound(tune.cc, seconds, cs).hex())
            for mhz, cs in repeaters.items()] + out


# ── a run ──

class Sampler:
    """The radio's voice counters and the call it shows, in the modes a run uses"""

    def __init__(self, radio, modes, dmr_counter):
        self.radio, self.modes = radio, [m for m in ("dmr",) + DIGITAL if m in modes]
        modem = dmr_counter != "voice.rx_frames"
        self.keys = {"dmr": dmr_counter, "p25": "p25v.frames",
                     "nxdn": "nxdn.modem_frames" if modem else "voice.rx_frames",
                     "ysf": "ysf.voice" if modem else "voice.rx_frames"}
        self.peaks = {m: "p25v.peak" if m == "p25" else None if modem else "voice.rx_peak" for m in self.modes}
        self.sections = [s for m in self.modes for s in (("dmr", "dmr_call") if m == "dmr" else (m,))] + ["dmr_stats"]

    def read(self, t0):
        try:
            v = self.radio.link.view(self.sections)
        except DebugLinkError as e:
            if e.status is not None:
                raise
            v = self.radio.link.view(self.sections)     # one unanswered request is no fault (Radio.wait_for)
        t = time.monotonic() - t0
        missing = [self.keys[m] for m in self.modes if self.keys[m] not in v]
        assert not missing, f"the view has no {', '.join(missing)}: nothing to check the voice with"
        shown, live, peak = None, False, None
        for m in self.modes:
            if m == "dmr":
                on, played, src = v.get("dmr.state") in ("rx", "rx_other"), v.get("dmr.state") == "rx", "call.src"
            else:
                on, played, src = v.get(f"{m}.rx") == "1", v.get(f"{m}.played") == "1", f"{m}.src"
            if on and shown is None:
                shown = v.get(src) if m == "ysf" else as_int(v.get(src))
                live = played
                peak = as_int(v.get(self.peaks[m])) if self.peaks[m] else None
        counts = {self.keys[m] for m in self.modes}
        voice = sum(as_int(v.get(k)) or 0 for k in counts)
        if "voice.rx_in" in counts:         # the modem's copy counts the frames past correction too: no voice
            voice -= as_int(v.get("voice.rx_bad")) or 0
        return midcall.Sample(t, voice, as_int(v.get("voice.rx_repeats")) or 0, peak, shown, live)


def _run(tune, bench, pytestconfig, calls, on, start, actions, modes=("dmr",), lead=None, seen=()):
    """The bench sends calls (on: _signals) while the radio, already set up, does actions, [(second, function, what it
    hears then)], and is sampled; then midcall.judge. start and an action's third field name the calls the radio plays
    from there on (Call.chan), None: not judged; the same name again goes on with the same stay"""
    end = midcall.end_s(calls)
    lead = lead or SPEECH_AFTER_S[modes[0]]
    carriers = _signals(tune, pytestconfig, calls, on, end + 0.2)
    samples, stays, changes, now, since = [], [], [], start, 0.0
    with tune.radio.voice_copy() if "dmr" in modes else contextlib.nullcontext(_counter(tune.radio)) as counter, \
            bench.lease():
        sampler = Sampler(tune.radio, modes, counter)
        tx = bench.fsk4_carriers_start(carriers, end + 2)
        t0 = time.monotonic()
        todo = list(actions)
        while time.monotonic() - t0 < end + 0.5:
            samples.append(sampler.read(t0))
            if todo and samples[-1].t >= todo[0][0]:
                due, act, hears = todo.pop(0)
                left = time.monotonic() - t0
                act()
                changes.append((due, time.monotonic() - t0, hears))
                if hears != now:
                    stays.append((since, left, now))
                    now, since = hears, time.monotonic() - t0
        stays.append((since, end + 0.5, now))
        done = tx.wait(end + 30)
    assert not done.get("cut"), f"the bench cut its transmission: {done}"
    assert not todo, f"the changes took so long that {len(todo)} never ran: {changes}"
    print(f"\n{len(samples)} samples; " + "; ".join(f"{a:.2f}-{b:.2f} s: {c}" for a, b, c in stays) + "; calls "
          + ", ".join(f"{c.src} on {c.chan} at {c.start_s} s" for c in calls))
    bad = midcall.in_time(changes, calls, lead) + midcall.judge(samples, calls, stays, lead, end, seen)
    if bad:
        last = None
        for s in samples:       # what the radio showed, at each change, with the voice frames by then
            if (s.shown, s.live) != last:
                print(f"  {s.t:6.2f} s: {'plays' if s.live else 'shows'} {s.shown}, "
                      f"{s.voice - samples[0].voice} frames")
                last = (s.shown, s.live)
    assert not bad, "\n".join(bad)


def _counter(radio):
    """voice_copy's counter name for a run with no DMR in it, which needs no copy"""
    return "voice.rx_in" if radio.view(["dmr"]).get("dmr.modem_voice") == "1" else "voice.rx_frames"


@pytest.fixture(autouse=True)
def _monitor_off(radio, tune):
    """Digital monitor and temporary changes don't outlast a test"""
    yield
    if radio.view(["dmr"]).get("dmr.hear_all_latch") == "1":
        _hear_all(radio, False)
    radio.link.clear_temporary()


def _tune(tune, bench, pytestconfig, case, a, b, on, mode="dmr", monitor=False, tg=TG, slot_b=1):
    """The matrix case between channels a and b"""
    calls = midcall.case_calls(case, tg, slot_b, (a, b), _talkers(mode, pytestconfig))

    def change(key):
        def act():
            tune.go(key)
            if monitor:             # a channel change turns it off
                tune.monitor(True)
        return act

    tune.radio.go_home()
    change(a)()
    _run(tune, bench, pytestconfig, calls, lambda c: (on, "A" if c.chan == a else "B"), a,
         [(at, change({"a": a, "b": b}[c]), {"a": a, "b": b}[c]) for at, c in CASES[case][1]], modes=(mode,))


# ── DMR ──

@pytest.mark.feature("dmr_voice")
@pytest.mark.parametrize("case", list(CASES))
@pytest.mark.parametrize("monitor", [False, True], ids=["monitor_off", "monitor_on"])
@pytest.mark.parametrize("kind", list(DMR_KINDS))
def test_midcall_dmr_channel(tune, sdr_bench, pytestconfig, kind, monitor, case):
    """The matrix between two DMR channels. With digital monitor on, on both channels, the calls are to a talk group
    neither lists, so only the monitor makes them play."""
    tune.need("dmr")
    k = DMR_KINDS[kind]
    _tune(tune, sdr_bench, pytestconfig, case, k + "A", k + "B", kind, monitor=monitor, tg=UNLISTED if monitor else TG)


@pytest.mark.feature("dmr_voice")
@pytest.mark.parametrize("case", list(CASES))
def test_midcall_dmr_channel_slot_2(tune, sdr_bench, pytestconfig, case):
    """The matrix from timeslot 1 of one repeater to timeslot 2 of another"""
    tune.need("dmr")
    _tune(tune, sdr_bench, pytestconfig, case, "RA", "RB2", "repeater", slot_b=2)


@pytest.mark.feature("dmr_voice")
@pytest.mark.parametrize("case", list(CASES))
def test_midcall_dmr_slot(tune, sdr_bench, pytestconfig, case):
    """The matrix between the two timeslots of one repeater: the slot changes, the channel doesn't"""
    tune.need("dmr")
    calls = midcall.case_calls(case, TG, 2, ("ts1", "ts2"))
    tune.radio.go_home()
    tune.go("RB")
    changes = [(at, 1 if c == "a" else 2) for at, c in CASES[case][1]]
    _run(tune, sdr_bench, pytestconfig, calls, lambda c: ("repeater", "B"), "ts1",
         [(at, lambda ts=ts: tune.slot(ts), f"ts{ts}") for at, ts in changes])


@pytest.mark.feature("dmr_voice")
@pytest.mark.parametrize("kind", list(DMR_KINDS))
@pytest.mark.parametrize("how", ["onto", "away", "onto_idle"])
def test_midcall_dmr_talk_group(tune, sdr_bench, pytestconfig, kind, how):
    """The talk group changes onto a call's, mid-call or before it: the call plays from there on. Away from a call's
    mid-call: a call already playing keeps playing (dmr-voice.md 1)."""
    tune.need("dmr")
    call = Call("heard", SRC_A, LEAD_S, LONG, UNLISTED)
    tune.radio.go_home()
    tune.go(DMR_KINDS[kind] + "B")
    if how == "away":
        tune.talk_group(UNLISTED)
        start, actions = "heard", [(CHANGE_AT, lambda: tune.talk_group(TG), "heard")]
    else:
        at = CHANGE_AT if how == "onto" else 2.0
        start, actions = "deaf", [(at, lambda: tune.talk_group(UNLISTED), "heard")]
    _run(tune, sdr_bench, pytestconfig, [call], lambda c: (kind, "B"), start, actions, seen=(SRC_A,))


# Digital monitor during calls to talk groups the channel doesn't list, but in "listed": the calls, monitor at the
# start, what the radio plays then ("heard" the calls, "deaf" none), its changes [(second, on, plays then)] and the
# talkers shown and not played. Off mid-call, a call on the channel's own slot goes on to its end (dmr-voice.md 1)
_U1 = Call("heard", SRC_A, LEAD_S, LONG, UNLISTED)
_U2 = Call("heard", SRC_A, LEAD_S, LONG, UNLISTED, slot=2)
MONITOR = {
    "on": ([_U1], False, "deaf", [(CHANGE_AT, True, "heard")], (SRC_A,)),
    "off": ([_U1], True, "heard", [(CHANGE_AT, False, "heard")], ()),
    "on_idle": ([_U1], False, "deaf", [(2.0, True, "heard")], ()),
    "on_off_idle": ([_U1], False, "deaf", [(1.0, True, "heard"), (2.5, False, "deaf")], (SRC_A,)),
    "off_then_call": ([Call("heard", SRC_A, LEAD_S, SHORT, UNLISTED), Call("heard", SRC_B, 9.5, SHORT, UNLISTED_2)],
                      True, "heard", [(8.6, False, "deaf")], (SRC_B,)),
    "listed": ([Call("heard", SRC_A, LEAD_S, LONG, TG)], False, "heard",
               [(CHANGE_AT, True, "heard"), (8.5, False, "heard")], ()),
}
MONITOR_SLOT = {
    "on": ([_U2], False, "deaf", [(CHANGE_AT, True, "heard")], ()),
    "off": ([_U2], True, "heard", [(CHANGE_AT, False, "deaf")], ()),
    "on_idle": ([_U2], False, "deaf", [(2.0, True, "heard")], ()),
    "on_off_idle": ([_U2], False, "deaf", [(1.0, True, "heard"), (2.5, False, "deaf")], ()),
    # Monitor stays on: once a call has ended, one on the other slot is heard
    "then_slot_2": ([Call("heard", SRC_A, LEAD_S, SHORT, UNLISTED), Call("heard", SRC_B, 9.0, SHORT, UNLISTED, 2)],
                    True, "heard", [], ()),
    "then_slot_1": ([Call("heard", SRC_A, LEAD_S, SHORT, UNLISTED, 2), Call("heard", SRC_B, 9.0, SHORT, UNLISTED)],
                    True, "heard", [], ()),
    # ... and one that started meanwhile is joined: the first call heard keeps the voice until it ends
    "beside_slot_2": ([Call("first", SRC_A, LEAD_S, SHORT, UNLISTED), Call("next", SRC_B, 5.0, LONG, UNLISTED, 2)],
                      True, "first", [(7.8, None, "next")], ()),
    "beside_slot_1": ([Call("first", SRC_A, LEAD_S, SHORT, UNLISTED, 2), Call("next", SRC_B, 5.0, LONG, UNLISTED)],
                      True, "first", [(7.8, None, "next")], ()),
}
REPEATS = 5         # runs of the changes that left a call silent only now and then


def _monitor(tune, bench, pytestconfig, kind, spec):
    calls, first, start, changes, seen = spec
    tune.need("dmr")
    tune.radio.go_home()
    tune.go(DMR_KINDS[kind] + "B")
    tune.monitor(first)
    _run(tune, bench, pytestconfig, calls, lambda c: (kind, "B"), start,
         [(at, lambda on=on: on is None or tune.monitor(on), hears) for at, on, hears in changes], seen=seen)


@pytest.mark.feature("dmr_voice")
@pytest.mark.parametrize("kind", list(DMR_KINDS))
@pytest.mark.parametrize("change", list(MONITOR))
def test_midcall_dmr_monitor(tune, sdr_bench, pytestconfig, kind, change):
    """Digital monitor turned on or off during a call, or before one, with the radio set to another talk group"""
    _monitor(tune, sdr_bench, pytestconfig, kind, MONITOR[change])


@pytest.mark.feature("dmr_voice")
@pytest.mark.parametrize("change", list(MONITOR_SLOT))
def test_midcall_dmr_monitor_other_slot(tune, sdr_bench, pytestconfig, change):
    """The same with the call on the repeater's other timeslot, which the radio hears with digital monitor only"""
    _monitor(tune, sdr_bench, pytestconfig, "repeater", MONITOR_SLOT[change])


@pytest.mark.feature("dmr_voice")
@pytest.mark.parametrize("repeat", range(REPEATS))
@pytest.mark.parametrize("how", ["arrive", "arrive_slot_2", "on", "on_idle"])
def test_midcall_dmr_monitor_repeat(tune, sdr_bench, pytestconfig, how, repeat):
    """The ways into a call with digital monitor that have left it shown and silent, some only now and then: arriving
    on the channel mid-call, then the call's talk group and monitor at once; monitor on mid-call; monitor on before the
    call"""
    if how in MONITOR:
        _monitor(tune, sdr_bench, pytestconfig, "repeater", MONITOR[how])
        return
    tune.need("dmr")
    key, slot = ("RB2", 2) if how == "arrive_slot_2" else ("RB", 1)

    def arrive():
        tune.go(key)
        tune.talk_group(UNLISTED)
        tune.monitor(True)

    tune.radio.go_home()
    tune.go("RA")
    _run(tune, sdr_bench, pytestconfig, [Call(key, SRC_A, LEAD_S, LONG, UNLISTED, slot)],
         lambda c: ("repeater", "B"), "RA", [(LEAD_S + 3.0, arrive, key)])


# ── from another zone, the VFO and other modes ──

@pytest.mark.feature("dmr_voice")
@pytest.mark.parametrize("place", ["zone", "vfo"])
def test_midcall_dmr_from(tune, sdr_bench, pytestconfig, place):
    """Onto a repeater's call from the VFO, or by a change of zone"""
    tune.need("dmr")
    calls = [Call("here", SRC_B, LEAD_S, LONG, TG)]
    r = tune.radio
    r.go_home()

    def run(key):
        _run(tune, sdr_bench, pytestconfig, calls, lambda c: ("repeater", "B"), "away",
             [(CHANGE_AT, lambda: tune.go(key), "here")])

    if place == "zone":
        tune.go("RA")
        run("RZ")
        return
    if "VFO" not in r.features():
        skip("not_built", "built without the VFO")
    with r.vfo_session():
        r.link.vfo_set(tune.hz["A"])
        r.wait_for(lambda v: v.get("rx_hz") == str(tune.hz["A"]), what="VFO tuned")
        run("RB")


PAIRS = ("fm-dmr", "dmr-fm", "p25-dmr", "dmr-p25", "nxdn-dmr", "dmr-nxdn", "ysf-dmr", "dmr-ysf", "p25-nxdn", "nxdn-ysf",
         "ysf-p25")


def _key(mode, x):
    return "FM" if mode == "fm" else {"dmr": "R"}.get(mode, mode[0].upper()) + x


@pytest.mark.feature("dmr_voice")
@pytest.mark.parametrize("pair", [
    pytest.param(p, marks=[pytest.mark.needs_switch(m.upper()) for m in p.split("-") if m in DIGITAL]) for p in PAIRS])
def test_midcall_mode(tune, sdr_bench, pytestconfig, pair):
    """From a channel in one mode to one in another, a call on both: the second channel's plays, nothing of the first
    is heard or shown. The FM channel has no signal on it."""
    a, b = pair.split("-")
    modes = [m for m in (a, b) if m != "fm"]
    tune.need(*modes)
    calls = [Call(key, _talkers(m, pytestconfig)[i], LEAD_S + 0.3 * i, LONG)
             for i, (m, key) in enumerate(((a, _key(a, "A")), (b, _key(b, "B")))) if m != "fm"]
    lead = {_key(m, x): SPEECH_AFTER_S[m] for m, x in ((a, "A"), (b, "B")) if m != "fm"}
    kinds = {_key(m, x): ("repeater" if m == "dmr" else m, x) for m, x in ((a, "A"), (b, "B"))}
    tune.radio.go_home()
    tune.go(_key(a, "A"))
    _run(tune, sdr_bench, pytestconfig, calls, lambda c: kinds[c.chan], _key(a, "A"),
         [(CHANGE_AT, lambda: tune.go(_key(b, "B")), _key(b, "B"))], modes=modes, lead=lead)


# ── P25, NXDN and YSF ──

@pytest.mark.feature("p25")
@pytest.mark.parametrize("case", list(CASES))
def test_midcall_p25_channel(tune, sdr_bench, pytestconfig, case):
    """The matrix between two P25 channels"""
    tune.need("p25")
    _tune(tune, sdr_bench, pytestconfig, case, "PA", "PB", "p25", mode="p25")


@pytest.mark.feature("nxdn")
@pytest.mark.parametrize("case", list(CASES))
def test_midcall_nxdn_channel(tune, sdr_bench, pytestconfig, case):
    """The matrix between two NXDN channels"""
    tune.need("nxdn")
    _tune(tune, sdr_bench, pytestconfig, case, "NA", "NB", "nxdn", mode="nxdn")


@pytest.mark.feature("ysf")
@pytest.mark.parametrize("case", list(CASES))
def test_midcall_ysf_channel(tune, sdr_bench, pytestconfig, case):
    """The matrix between two YSF channels. On a radio whose modem plays the voice, only the frames decoded for it are
    counted"""
    tune.need("ysf")
    _tune(tune, sdr_bench, pytestconfig, case, "YA", "YB", "ysf", mode="ysf")
