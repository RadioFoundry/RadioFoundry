# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Tuning during calls (opt-in: --midcall; RF: --allow-rf, --allow-codeplug-write, a bench board, --tune-a-mhz,
--tune-b-mhz). A test is a few long runs. In each the bench sends calls on two channels in one keying, while the radio
goes from step to step: into a call, out of it, back, to another timeslot, talk group or mode, digital monitor on and
off. The radio never transmits: its channels are scratch ones, receive only.

Every step checks all of it: the right talker shown, new voice frames out of the decoder, nothing left of the call
before, and quiet where no call is. A call that is shown with its talker and bursts counted, and stays silent, fails
(Radio.voice_copy counts the voice on a radio whose modem plays it). A step sets everything it depends on itself, so a
failed one doesn't fail the next; a test names each step that failed. midcall.py has the runs and the checks,
test_midcall_checks.py plays the runs on made-up radios.

| Test | Runs |
|---|---|
| test_midcall_repeater | channel to channel, timeslot, talk group; monitor off |
| test_midcall_monitor | digital monitor: arriving during a call on either slot, on and off, a call on each slot |
| test_midcall_direct | channel to channel with monitor off and on, monitor during a call |
| test_midcall_digital | P25, NXDN and YSF, channel to channel |
| test_midcall_modes | from one mode to another, a change of zone, from the VFO |

Calls on two channels, and calls that start late, need a bench transmitter that sends I/Q."""
import contextlib
import itertools
import os
import tempfile
import time

import pytest
from _pytest.outcomes import Skipped

import midcall
from hil_config import rig
from midcall import CHANNELS, TG, mode_of
from rfoundry_hil import DebugLinkError, as_int, skip, speech_file
from test_dmr_outbound_voice import _hear_all

ZONE, ZONE_2 = "HIL tune", "HIL tune 2"
SPLIT_HZ = 1000000          # a repeater channel's TX offset (never keyed: the channels are receive only)
NXDN_READY_S = 20.0         # a modem that restarts its chip for NXDN takes seconds
DIGITAL = ("p25", "nxdn", "ysf")

pytestmark = [pytest.mark.midcall, pytest.mark.rf, pytest.mark.codeplug_write, pytest.mark.bench_service,
              pytest.mark.bench_modem, pytest.mark.hil_channels("dmr")]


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

    def take(self, step, last):
        """The radio as step wants it, whatever the steps before left: last is the step it took before, None when that
        is unknown. A change of channel gives the channel's own slot and talk group, monitor off"""
        if step.key == "VFO":
            r = self.radio
            r.link.vfo_set(self.hz["A"])
            r.wait_for(lambda v: v.get("vfo") == "1" and v.get("rx_hz") == str(self.hz["A"]), what="VFO tuned")
            return
        kind, _, slot = CHANNELS[step.key]
        moved = last is None or step.key != last.key
        # From another channel: a call's talk group stays the target for some seconds, until a change of channel, and
        # setting the channel's own again doesn't end that
        if last is None and step.key != "FM":
            self.go({"RB": "RA", "RB2": "RA", "RA": "RB", "DA": "DB", "DB": "DA"}.get(step.key, "FM"))
        if moved:
            self.go(step.key)
        if mode_of(kind) != "dmr":
            return
        v = self.radio.view(["dmr"])
        # On the same channel the view's target can be the last call's, to reply to: no reason to change it
        if v.get("dmr.target_id") != str(step.tg) if moved else step.tg != last.tg:
            self.talk_group(step.tg)
            v = self.radio.view(["dmr"])
        # After the talk group: one that is a contact with a timeslot of its own brings that slot
        if v.get("dmr.ts") != str(step.slot or slot):
            self.slot(step.slot or slot)
        if v.get("dmr.hear_all") != ("1" if step.monitor else "0"):
            self.monitor(step.monitor)
        v = self.radio.view(["dmr"])
        have = v.get("dmr.ts"), v.get("dmr.hear_all")
        assert have == (str(step.slot or slot), "1" if step.monitor else "0") and \
            (v.get("dmr.target_id") == str(step.tg) or v.get("dmr.reply_active") == "1"), "its setup didn't hold"

    def state(self):
        """What a step starts with, for the report"""
        v = _again(lambda: self.radio.view(["core", "dmr"]))
        if v.get("mode") != "dmr" or v.get("vfo") == "1":
            return f"{'VFO' if v.get('vfo') == '1' else 'channel ' + str(v.get('channel_number'))}, {v.get('mode')}"
        reply = f" (to reply to, {v.get('dmr.reply_s')} s)" if v.get("dmr.reply_active") == "1" else ""
        return (f"channel {v.get('channel_number')}, slot {v.get('dmr.ts')}, target {v.get('dmr.target_id')}{reply}, "
                f"monitor {'on' if v.get('dmr.hear_all') == '1' else 'off'}, {v.get('dmr.state')}")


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
def tune(radio, hil_zone, sdr_bench, pytestconfig):
    """The scratch zones for the module, taken back after it: ZONE with the pairs of channels the radio can receive,
    ZONE_2 with one more channel on B, for a change of zone"""
    import cps_client
    from hil_zone import FLAG_RX_ONLY, PlanError, scratch_zone
    from test_nxdn import make_nxdn
    from test_p25 import make_p25
    from test_ysf import make_ysf
    sdr_bench.need_tx_mode("iq")            # before the codeplug is written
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

def _talker(pytestconfig, call):
    """The call's talker as the radio shows it"""
    if call.kind == "ysf":
        return f"{pytestconfig.getoption('--callsign')}-{call.n}"
    return (1300 if call.kind == "nxdn" else 9990300) + call.n


def _speech(pytestconfig, mode, frames):
    """frames of speech for mode, from the start of the test speech, repeated when it is shorter"""
    option, size = ("--imbe", 11) if mode == "p25" else ("--ambe", 9)
    with open(speech_file(pytestconfig, option, size, long=True), "rb") as f:
        data = f.read()
    return (data * -(-frames * size // len(data)))[:frames * size]


def _digital_call(pytestconfig, mode, call, src):
    """One P25, NXDN or YSF call to what the stored test channel hears, as a carrier's fields"""
    with tempfile.TemporaryDirectory() as tmp:
        path, exp, voice = (os.path.join(tmp, n) for n in ("call.dibits", "call.json", "voice"))
        with open(voice, "wb") as f:
            f.write(_speech(pytestconfig, mode, call.frames))
        if mode == "p25":
            import p25tool
            from test_p25 import RX_TG, STORED_NAC
            p25tool.run(["gen", path, exp, "--nac", f"{STORED_NAC:x}", "--tg", RX_TG, "--src", src,
                         "--pairs", call.frames // 18, "--lead", 96, "--tail", 48, "--voice-file", voice])
            fields = {"shape": "c4fm"}
        elif mode == "nxdn":
            import nxdntool
            from test_nxdn import RATES, SHAPE, STORED_RAN
            baud, dev = RATES["4800"]
            nxdntool.run(["gen", path, exp, "--ran", STORED_RAN, "--group", 1, "--src", src,
                          "--voice-frames", call.frames, "--lead", baud // 4, "--voice-file", voice])
            fields = {"shape": SHAPE, "baud": baud, "dev_hz": dev}
        else:
            import ysftool
            from test_ysf import BAUD, DEV_HZ, STORED_RX_DGID
            ysftool.gen(path, src, STORED_RX_DGID, call.frames, "dn", None, voice)
            fields = {"shape": "rrc", "baud": BAUD, "dev_hz": DEV_HZ}
        with open(path, "rb") as f:
            return dict(fields, hex=f.read().hex(), clip_hz=4064, start_s=call.start_s)


REPEATER_S = 0.3    # a brief repeater is on the air this long before its call, and after it


def _signals(tune, pytestconfig, run, talkers):
    """The carriers of a run. A repeater is on the air for all of it, or with run.brief only around each call"""
    import dmr_burst
    dmr = {"shape": "rrc", "dev_hz": 1944, "clip_hz": 4064}
    out, repeaters = [], {}
    for name, c in run.calls.items():
        mhz, src = tune.hz[c.chan] / 1e6, talkers[name]
        if c.kind == "repeater":
            at = c.start_s - REPEATER_S if run.brief else 0
            repeaters.setdefault((mhz, at), []).append(
                {"slot": c.slot, "dst": c.tg, "src": src, "start_s": c.start_s - at,
                 "ambe": _speech(pytestconfig, "dmr", c.frames), **({} if c.headers else {"headers": 0})})
        elif c.kind == "direct":
            data = dmr_burst.direct(tune.cc, c.tg, src, _speech(pytestconfig, "dmr", c.frames))
            out.append(dict(dmr, freq=mhz, start_s=c.start_s, hex=data.hex()))
        else:
            out.append(dict(_digital_call(pytestconfig, c.kind, c, src), freq=mhz))
    for (mhz, at), cs in repeaters.items():
        seconds = max(c["start_s"] + dmr_burst.call_seconds(len(c["ambe"]) // 9) for c in cs) + REPEATER_S
        data = dmr_burst.outbound(tune.cc, seconds if run.brief else max(seconds, run.end), cs)
        out.append(dict(dmr, freq=mhz, start_s=at, hex=data.hex()))
    out.sort(key=lambda c: c["start_s"])
    return out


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


def _run(tune, bench, pytestconfig, run):
    """One keying: the radio takes the run's steps at their times and is sampled all along, then midcall.judge. A step
    the radio doesn't take fails, and the next one starts afresh. {step name: its failures}"""
    talkers = {n: _talker(pytestconfig, c) for n, c in run.calls.items()}
    carriers = _signals(tune, pytestconfig, run, talkers)
    used = {mode_of(c.kind) for c in run.calls.values()}
    radio, samples, taken, last, lost = tune.radio, [], [], None, None
    vfo = radio.vfo_session() if any(s.key == "VFO" for s in run.steps) else contextlib.nullcontext()
    copy = radio.voice_copy() if "dmr" in used else contextlib.nullcontext(_counter(radio))
    with vfo, copy as counter, bench.lease():
        sampler = Sampler(radio, used, counter)
        if run.steps[0].key != "VFO":
            radio.go_home()
        try:
            _again(lambda: tune.take(run.steps[0], None))
        except AssertionError as e:
            why = f"the radio didn't take the first step, so the run was left out: {_why(e)}; {tune.state()}"
            print(f"\n{run.name}: {why}")
            return {run.steps[0].name: [why]}
        last, states = run.steps[0], [tune.state()]
        length = max(run.end, _seconds(carriers))
        tx = bench.fsk4_carriers_start(carriers, length + 1.5)
        t0, since, todo = time.monotonic(), 0.0, list(run.steps[1:])
        while time.monotonic() - t0 < run.end and lost is None:
            try:
                samples.append(sampler.read(t0))
                if not todo or samples[-1].t < todo[0].at:
                    continue
                left = time.monotonic() - t0
                taken.append((since, left) if not isinstance(since, str) else since)
                step = todo.pop(0)
                try:
                    _again(lambda: tune.take(step, last))
                    since, last = time.monotonic() - t0, step
                except AssertionError as e:
                    since, last = f"the radio didn't take the step: {_why(e)}", None
                states.append(tune.state())
            except DebugLinkError as e:
                lost = f"the radio stopped answering at {time.monotonic() - t0:.1f} s: {e}"
        if lost:
            taken += [lost] * (len(run.steps) - len(taken))
        else:
            taken.append((since, run.end) if not isinstance(since, str) else since)
            taken += ["not reached: the steps before took too long"] * len(todo)
        done = tx.wait(length + 30)
    assert not done.get("cut"), f"{run.name}: the bench cut its transmission: {done}"
    out = midcall.judge(samples, run, taken, talkers)
    _report(run, samples, taken, states, talkers, out)
    return out


def _again(do):
    """do(), once more after an unanswered request, which is no fault (Radio.wait_for). A request the radio refuses is
    a step it didn't take"""
    for more in (True, False):
        try:
            return do()
        except DebugLinkError as e:
            if e.status is not None:
                raise AssertionError(f"the radio refused a request: {e}") from e
            if not more:
                raise


def _seconds(carriers):
    """How long a run's carriers are on the air"""
    return max(c["start_s"] + 2 * len(c["hex"]) / c.get("baud", 4800) for c in carriers)


def _why(e):
    """An assertion's first line, without the whole view wait_for adds"""
    return (str(e).splitlines() or [type(e).__name__])[0].split("; last view")[0]


def _report(run, samples, taken, states, talkers, out):
    """A line for each step with the radio's state at its start, one for each pair of calls on one repeater, and what
    the radio showed in a run that failed"""
    print(f"\n{run.name}: {len(samples)} samples; calls "
          + ", ".join(f"{talkers[n]} from {c.start_s:.2f} s" for n, c in run.calls.items()))
    calls = sorted((c for c in run.calls.values() if c.kind == "repeater"), key=lambda c: c.start_s)
    names = {c: n for n, c in run.calls.items()}
    for i, a in enumerate(calls):
        for b in calls[i + 1:]:
            if (a.chan, 3 - a.slot) == (b.chan, b.slot) and b.start_s < a.voice_s[1]:
                print(f"  {talkers[names[b]]} on slot {b.slot} starts at {b.start_s:.2f} s, its superframes "
                      f"{midcall.alignment(a, b):+d} ms from {talkers[names[a]]}'s on slot {a.slot}")
    for step, t, state in itertools.zip_longest(run.steps, taken, states):
        bad = out[step.name]
        when = "" if isinstance(t, str) else f" ({t[0]:.2f}-{t[1]:.2f} s)"
        print(f"  {'pass' if not bad else 'NOT JUDGED' if bad == [None] else 'FAIL'}: {step.name}{when}: {state}")
        for w in bad:
            if w:
                print(f"      {w}")
    if any(out.values()):
        last = None
        for s in samples:
            if (s.shown, s.live) != last:
                print(f"    {s.t:6.2f} s: {'plays' if s.live else 'shows'} {s.shown}, "
                      f"{s.voice - samples[0].voice} frames, {s.repeats - samples[0].repeats} repeats")
                last = (s.shown, s.live)


def _test(tune, bench, pytestconfig, runs):
    """Every run, --midcall times over, then all the steps that failed, by name. Skips before the first when the bench
    can't send them all"""
    longest = max(_seconds(_signals(tune, pytestconfig, r, {n: _talker(pytestconfig, c) for n, c in r.calls.items()}))
                  for r in runs)
    if longest > bench.max_key_s(longest):
        skip("bench", f"a run lasts {longest:.1f} s, and the bench board keys for {bench.max_key_s(longest):.1f} s")
    times = pytestconfig.getoption("--midcall")
    bad, unjudged, stopped = [], [], None
    for i, run in itertools.product(range(times), runs):
        again = f" (time {i + 1})" if times > 1 else ""
        try:
            out = _run(tune, bench, pytestconfig, run)
        except (Exception, Skipped) as e:       # the failures so far are reported whatever ends the test
            if not bad:
                raise
            stopped = e
            break
        for step, why in out.items():
            bad += [f"{run.name}, {step}{again}: {w}" for w in why if w is not None]
            if None in why:
                unjudged.append(f"{run.name}, {step}{again}: not judged, as the step before it failed")
    if bad:
        end = [f"{run.name}{again}: ended the test: {_why(stopped)}"] if stopped else []
        raise AssertionError("\n".join([f"{len(bad)} failures"] + bad + unjudged + end)) from stopped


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


# ── the tests ──

@pytest.mark.feature("dmr_voice", optional=True)
def test_midcall_repeater(tune, sdr_bench, pytestconfig):
    """Repeater channels with digital monitor off: from channel to channel, timeslot to timeslot, and to a call's talk
    group and away from it"""
    tune.need("dmr")
    _test(tune, sdr_bench, pytestconfig, midcall.channels("repeater") + midcall.settings())


@pytest.mark.feature("dmr_voice", optional=True)
def test_midcall_monitor(tune, sdr_bench, pytestconfig):
    """Repeater channels with digital monitor: arriving during a call on either timeslot, monitor turned on and off
    during a call and between calls, and a call on each timeslot at once"""
    tune.need("dmr")
    _test(tune, sdr_bench, pytestconfig, midcall.monitor())


@pytest.mark.feature("dmr_voice", optional=True)
def test_midcall_direct(tune, sdr_bench, pytestconfig):
    """Direct mode channels, the second run with digital monitor on, then monitor turned on and off during a call"""
    tune.need("dmr")
    _test(tune, sdr_bench, pytestconfig,
          midcall.channels("direct", monitor_last=True) + [midcall.monitor_during("direct", 6)])


@pytest.mark.parametrize("mode", [pytest.param(m, marks=pytest.mark.feature(m, optional=True)) for m in DIGITAL])
def test_midcall_digital(tune, sdr_bench, pytestconfig, mode):
    """P25, NXDN and YSF, from channel to channel. On a radio whose modem plays the voice, only the YSF frames decoded
    for it are counted"""
    tune.need(mode)
    _test(tune, sdr_bench, pytestconfig, midcall.channels(mode))


@pytest.mark.feature("dmr_voice", optional=True)
def test_midcall_modes(tune, sdr_bench, pytestconfig):
    """From one mode to another during calls, to another zone, and from the VFO; without the modes this radio lacks"""
    tune.need("dmr")
    missing = set(tune.missing) | (set() if "VFO" in tune.radio.features() else {"VFO"})
    for m in sorted(missing):
        print(f"\nwithout {m.upper()}: {tune.missing.get(m, ('', 'built without the VFO'))[1]}")
    _test(tune, sdr_bench, pytestconfig, midcall.modes(missing))
