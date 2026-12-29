# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Two-slot voice on a repeater outbound (opt-in RF: --allow-rf, a bench board, --outbound-mhz). The bench board sends
what a repeater's downlink carries: BS bursts with the CACH on both slots, with voice calls on them (the bench_tx job
outbound --voice, up to 8 calls). The radio under test sits on a duplex DMR channel whose RX is that frequency and
must show the call on its own timeslot, from the right talker and talkgroup. With digital monitor off, it must show
nothing from the other slot or from another color code. The radio never transmits.

The board's own records are checked too: one `call` record per call sent, no late bursts. A board that can't push voice
on an outbound refuses the job (`unsupported`), which is a skip.

| Case | The bench sends | The radio on each timeslot |
|---|---|---|
| alone | one call, on TS1 or on TS2 | the call on its own slot; hears nothing on the other |
| both | a call on TS1 and one on TS2 at the same time | its own slot's call, not the other's |
| overlap | TS2 starts 1.5 s into a TS1 call | its own slot's call, not the other's |
| late | one call with no headers, joined at burst A-F | the call from the embedded LC, marked late entry |
| late_beside | a call on the other slot, then one with no headers on the radio's slot 0.72 s later | its own slot's call from its own embedded LC, marked late entry; never the other slot's talker |
| wrong_cc | one call on the radio's slot, sent with another color code | no call |
| wrong_cc_monitor | the same call with digital monitor on | plays the call without marking its own repeater up |
| retune | one 7 s call; the radio comes onto the channel mid-call, or leaves the channel and comes back | the rest of the call, joined from the embedded LC within JOIN_S |
| slot_change | one 7 s call on TS1; the radio changes to TS2 and back mid-call, or from TS2 to TS1 | the same |
| slot_change_other_call | a 7 s call on TS1 and one with no headers on TS2 0.72 s later; the radio changes to TS2 mid-call | TS2's call from its own embedded LC within JOIN_S; never TS1's talker |
| monitor_slot_change | the slot change and back, with digital monitor on | the same |
| monitor_toggle | a 7 s call on TS1 and one on TS2; the radio turns digital monitor on and off mid-call | the rest of the TS1 call, never ended or joined again; never TS2's talker |
| monitor_off_other_cc | a 7 s call on TS1, heard with digital monitor on a channel of another color code; the radio turns digital monitor off mid-call | the call ends at once (no end by sync loss or fade), never joined again |

Needs --outbound-mhz and --split-tx-mhz (or outbound_mhz, split_tx_mhz in the rig's file): the radio listens on the HIL
zone's duplex DMR channel, receiving the outbound and transmitting on --split-tx-mhz (retune: also the HIL zone's DMR
channel on --dmr-freq, another frequency); --dmr-cc is the channel's color code. Every call goes to the channel's
talk group, which the radio always listens to.
A call to a group the channel doesn't listen to is heard but never played: no voice counted, never the last call."""
import contextlib
import json
import time
import warnings

import pytest

from rfoundry_hil import counter_deltas, duplex_channel, skip, speech_file
from hil_config import rig

SUPERFRAME_S = 0.360
SRC = {1: 9990301, 2: 9990302}      # talker per slot, so a call heard on the wrong slot shows by its source
LEAD_S = 5.0                        # the radio locks to the outbound well before the first call
SETUP_TRIES = 2                     # bench jobs sent for a test's setup (the radio hearing the outbound)
JOIN_S = 1.5                        # a call joined mid-call plays within this of the change (issue 1759)
LONG_SF = 20                        # a call to change channel or slot in (7.2 s)
CHANGE_S = 2.5                      # into that call, when the radio changes


def _call(slot, start_s, superframes=3, **fields):
    c = {"slot": slot, "src": SRC[slot], "group": True, "start_s": start_s,       # dst: the channel's group, _run
         "superframes": superframes}
    c.update(fields)
    return c


def _speech(pytestconfig, calls):
    """Speech in every call (the test voice set's countdown, or --ambe), repeated to its length: the board's own voice
    frames are all the same, and the HR_C5000 passes on only the first of a run of identical frames. TS2 starts half
    way into it, else two calls in step carry the same frames and the radio drops its slot's copy as a repeat."""
    with open(speech_file(pytestconfig, "--ambe", 9, long=True), "rb") as f:
        frames = f.read()
    half = len(frames) // 18 * 9
    for c in calls:
        n = 9 * 18 * c["superframes"]
        k = half * (c["slot"] - 1)
        speech = frames[k:] + frames[:k]
        c.setdefault("ambe_hex", (speech * (n // len(speech) + 1))[:n].hex())


def _records(job):
    """The JSON records among a bench job's output lines."""
    out = []
    for line in job.lines:
        if line.lstrip().startswith("{"):
            try:
                out.append(json.loads(line))
            except ValueError:
                pass
    return out


def _span_s(c):
    """When a call is over, in seconds from the job's start: headers 60 ms, superframes 360 ms, terminators 60 ms."""
    return c["start_s"] + c.get("headers", 3) * 0.06 + c["superframes"] * SUPERFRAME_S + c.get("terminators", 3) * 0.06


def _setup(radio, pytestconfig, freq):
    """(cc, tg, listened) of the selected duplex channel: listened, tg is the channel's own group target"""
    cc = rig(pytestconfig, "dmr-cc")
    core = radio.core()
    if core.get("tx_hz") == core.get("rx_hz"):
        skip("opt_in", f"the channel on {freq} MHz is simplex: the outbound needs a duplex (repeater) channel")
    d = radio.view(["dmr"])
    if d.get("dmr.cc") not in (None, str(cc)):
        skip("opt_in", f"the channel's color code is {d.get('dmr.cc')}, --dmr-cc says {cc}")
    group = d.get("dmr.target_private") == "0" and d.get("dmr.target_id") not in (None, "0")
    tg = int(d["dmr.target_id"]) if group else rig(pytestconfig, "dmr-tg")
    return cc, tg, group


def _hear_all(radio, on):
    """Set the DMR hear-all latch (a monitor key release toggles it); returns the state it was in."""
    was = radio.view(["dmr"]).get("dmr.hear_all_latch") == "1"
    if was != on:
        radio.link.monitor(False)
        radio.wait_for(lambda x: x.get("dmr.hear_all_latch") == ("1" if on else "0"), timeout=3, sections=("dmr",),
                       what="the hear-all latch")
    return was


def _run(radio, bench, pytestconfig, calls, radio_ts, cc_offset=0, expect_up=True, monitor=False):
    """The calls on the outbound, with the radio on timeslot radio_ts; returns (radio deltas, radio view after, the
    board's records)."""
    if "DMR" not in radio.features():
        skip("not_built", "built without DMR")
    freq = rig(pytestconfig, "outbound-mhz", "the repeater outbound the bench board sends on:")
    _speech(pytestconfig, calls)
    radio.go_home()
    with duplex_channel(radio, freq):
        return _run_on(radio, bench, freq, *_setup(radio, pytestconfig, freq), calls, radio_ts, cc_offset, expect_up,
                       monitor)


_setup_tries = []        # the current test's setup tries (setup_tries in its result, and a warning past one)


@pytest.fixture(autouse=True)
def _record_setup_tries(request):
    _setup_tries.clear()
    yield
    if _setup_tries:
        request.node.user_properties.append(("setup_tries", _setup_tries[-1]))
        print(f"setup tries: {_setup_tries[-1]}")


def _send_outbound(radio, bench, freq, cc, seconds, voice, before_try=None):
    """Send the outbound and wait for the radio to report it up; returns (job, its start). Setup only, before anything
    is measured (every call starts LEAD_S in): the radio missed that a few times in a hundred runs (the board's start,
    the radio's search), so the job is then stopped and sent once more, never a call or what follows it. A second miss
    fails the test. The tries go in the test's result (setup_tries). before_try runs before each try (counters taken
    from the try the radio heard)."""
    for attempt in range(SETUP_TRIES):
        _setup_tries.append(attempt + 1)
        if before_try:
            before_try()
        job = bench._api_job("bench_tx", f"--freq {freq} --cc {cc} outbound --seconds {seconds} --voice '{voice}'",
                             seconds)
        t0 = time.monotonic()
        try:
            radio.wait_for(lambda x: x.get("dmr.repeater_up") == "1", timeout=LEAD_S - 1.0, sections=("dmr",),
                           what="the radio hearing the outbound")
            return job, t0
        except AssertionError:
            job.kill()
            bench.listen_result(job, timeout=10)
            if attempt == SETUP_TRIES - 1:
                raise
            # In the run's summary: a radio that often misses the outbound is a finding of its own
            warnings.warn(f"setup: the radio didn't report the outbound within {LEAD_S - 1.0:.0f} s; "
                          f"the bench job sent again (try {attempt + 2})")
            time.sleep(2.0)


def _run_on(radio, bench, freq, cc, tg, listened, calls, radio_ts, cc_offset, expect_up, monitor):
    for c in calls:
        c["dst"] = tg
    if radio.view(["dmr"]).get("dmr.ts") != str(radio_ts):
        radio.link.dmr_fields(ts=radio_ts)
    sent_cc = (cc + cc_offset) % 16
    seconds = round(max(_span_s(c) for c in calls) + 3.0, 1)
    voice = json.dumps(calls, separators=(",", ":"))
    try:
        # A call to a group the channel doesn't list is shown, not played: the hear-all latch for that case only. It
        # is digital monitor, which hears any color code and both slots, so the calls the radio must not hear (the
        # other slot, another color code) would be heard with it on. A monitor run turns it on for any group
        latch = _hear_all(radio, monitor or not listened)
        with bench.lease():
            if expect_up:
                # Counters from the job the radio heard: a retried setup starts them again
                job, _ = _send_outbound(radio, bench, freq, sent_cc, seconds, voice, radio.reset_counters)
                _, before = radio.counters()
            else:               # another color code is no outbound of ours: the radio never reports it up
                radio.reset_counters()
                _, before = radio.counters()
                job = bench._api_job("bench_tx", f"--freq {freq} --cc {sent_cc} outbound --seconds {seconds} "
                                                  f"--voice '{voice}'", seconds)
                time.sleep(LEAD_S - 1.0)
                outbound_up = radio.view(["dmr"]).get("dmr.repeater_up")
            bench.listen_result(job, timeout=seconds + 30)
            time.sleep(1.5)                 # the last call times out in the radio
            _, after = radio.counters()
            view = radio.view(["dmr_call"])
    finally:
        _hear_all(radio, latch)
        radio.link.clear_temporary()
    if job.returncode not in (0, None):
        text = "".join(job.lines)
        if "unsupported" in text:
            skip("bench", "the bench board can't push voice on an outbound (unsupported)")
        raise AssertionError(f"the bench job ended with {job.returncode}: {text[-400:]}")
    if not expect_up:
        assert outbound_up == "0", f"the foreign outbound qualified our repeater: repeater_up={outbound_up}"
    d = counter_deltas(before, after, ["call.rx_calls", "call.rx_late_entries", "call.rx_voice_bursts", "modem.crc"])
    recs = _records(job)
    print("radio deltas:", d, "last:", {k: v for k, v in view.items() if k.startswith(("last.", "call."))})
    return d, view, recs


def _board_calls(recs, calls):
    """The board's side: one call record per call sent (index, slot, src, dst), none of its bursts late."""
    rows = [r for r in recs if isinstance(r.get("call"), dict) or ("index" in r and "bursts" in r)]
    rows = [r.get("call", r) if isinstance(r.get("call"), dict) else r for r in rows]
    rows.sort(key=lambda r: r.get("index", 0))      # the board reports a call when it ends, not in the order sent
    assert len(rows) == len(calls), f"the board reported {len(rows)} calls for {len(calls)} sent: {rows}"
    for sent, got in zip(calls, rows):
        assert got.get("slot") == sent["slot"], (sent, got)
        assert got.get("src") == sent["src"] and got.get("dst") == sent["dst"], (sent, got)
        if "late_entry" in got:
            assert bool(got["late_entry"]) == (sent.get("late", -1) >= 0), (sent, got)
    summary = [r["voice"] for r in recs if isinstance(r.get("voice"), dict)]
    if summary:
        assert summary[-1].get("calls", len(calls)) == len(calls), summary
        assert summary[-1].get("late", 0) == 0, f"the board sent bursts late: {summary[-1]}"


def _heard(d, view, slot, ts, calls, late=False):
    """The radio on timeslot ts after calls on slot: heard (one call from that talker and group) or silent."""
    dst = calls[0]["dst"]
    if slot != ts:
        assert d["call.rx_calls"] == 0, f"the radio on TS{ts} heard a call sent on TS{slot}: {d}"
        return
    assert d["call.rx_calls"] == 1, d
    assert view.get("last.src") == str(SRC[slot]) and view.get("last.dst") == str(dst), view
    assert view.get("last.group") == "1", view
    assert d["call.rx_voice_bursts"] > 0 and d["modem.crc"] == 0, d
    if late:
        assert d["call.rx_late_entries"] == 1, d
    else:       # the whole call played, one superframe's margin
        sent = 6 * next(c["superframes"] for c in calls if c["slot"] == slot)
        assert d["call.rx_voice_bursts"] >= sent - 6, f"{d['call.rx_voice_bursts']} of {sent} voice bursts: {d}"


MARKS = [pytest.mark.feature("dmr_voice"), pytest.mark.rf, pytest.mark.bench_service, pytest.mark.bench_modem,
         pytest.mark.hil_channels("dmr_duplex")]


def _marked(f):
    for m in reversed(MARKS):
        f = m(f)
    return f


@_marked
@pytest.mark.parametrize("ts", [1, 2])
@pytest.mark.parametrize("slot", [1, 2])
def test_outbound_voice_alone(radio, sdr_bench, pytestconfig, slot, ts):
    calls = [_call(slot, LEAD_S)]
    d, view, recs = _run(radio, sdr_bench, pytestconfig, calls, ts)
    _board_calls(recs, calls)
    _heard(d, view, slot, ts, calls)


@_marked
@pytest.mark.parametrize("ts", [1, 2])
def test_outbound_voice_both_slots(radio, sdr_bench, pytestconfig, ts):
    calls = [_call(1, LEAD_S, 4), _call(2, LEAD_S, 4)]
    d, view, recs = _run(radio, sdr_bench, pytestconfig, calls, ts)
    _board_calls(recs, calls)
    _heard(d, view, ts, ts, calls)


@_marked
@pytest.mark.parametrize("ts", [1, 2])
def test_outbound_voice_slot2_mid_call(radio, sdr_bench, pytestconfig, ts):
    """TS2 starts 1.5 s into a TS1 call: the slot already carrying a call doesn't disturb the new one."""
    calls = [_call(1, LEAD_S, 6), _call(2, LEAD_S + 1.5, 3)]
    d, view, recs = _run(radio, sdr_bench, pytestconfig, calls, ts)
    _board_calls(recs, calls)
    _heard(d, view, ts, ts, calls)


@_marked
@pytest.mark.parametrize("late", [0, 3, 5])
def test_outbound_voice_late_entry(radio, sdr_bench, pytestconfig, late):
    """No headers, the first burst the receiver gets is A..F (late 0-5): the call is taken from the embedded LC,
    on the slot of each parity so both are covered."""
    slot = 1 + late % 2
    calls = [_call(slot, LEAD_S, 6, headers=0, late=late)]
    d, view, recs = _run(radio, sdr_bench, pytestconfig, calls, slot)
    _board_calls(recs, calls)
    _heard(d, view, slot, slot, calls, late=True)


@_marked
@pytest.mark.parametrize("ts", [1, 2])
def test_outbound_voice_late_entry_beside_call(radio, sdr_bench, pytestconfig, ts):
    """A headerless call beside another caller must acquire only its own slot's embedded LC (#495)."""
    calls = [_call(3 - ts, LEAD_S, 10), _call(ts, LEAD_S + 0.72, 8, headers=0, late=0)]
    d, view, recs = _run(radio, sdr_bench, pytestconfig, calls, ts)
    _board_calls(recs, calls)
    _heard(d, view, ts, ts, calls, late=True)


@_marked
def test_outbound_voice_wrong_cc(radio, sdr_bench, pytestconfig):
    """The outbound's color code isn't the channel's: the radio doesn't hear the repeater's calls."""
    calls = [_call(1, LEAD_S)]
    d, view, recs = _run(radio, sdr_bench, pytestconfig, calls, 1, cc_offset=1, expect_up=False)
    assert d["call.rx_calls"] == 0, f"the radio showed a call sent with another color code: {d}"


@_marked
def test_outbound_voice_wrong_cc_monitor(radio, sdr_bench, pytestconfig):
    """Digital monitor hears the foreign outbound but doesn't qualify it for TX."""
    calls = [_call(1, LEAD_S)]
    d, view, recs = _run(radio, sdr_bench, pytestconfig, calls, 1, cc_offset=1, expect_up=False,
                         monitor=True)
    _board_calls(recs, calls)
    _heard(d, view, 1, 1, calls)


def _run_change(radio, bench, pytestconfig, radio_ts, change, leave=None, monitor=False, extra=(),
                listened_only=False):
    """One long call on TS1 of the outbound, and the calls in extra beside it. leave(radio), when given, runs once the
    radio hears the outbound, before the call; change(radio, home, mark) runs CHANGE_S into the call (home() selects
    the outbound's channel again, on TS1; mark() just before the change's last step, so a join during that step
    counts). listened_only: skip, before the bench keys, on a channel that doesn't list the outbound's group. Returns
    (radio deltas from the change on, seconds from the change to the late entry or None, the bursts left in the call
    after the change, the calls sent, the board's records)."""
    if "DMR" not in radio.features():
        skip("not_built", "built without DMR")
    freq = rig(pytestconfig, "outbound-mhz", "the repeater outbound the bench board sends on:")
    radio.go_home()
    with duplex_channel(radio, freq):
        cc, tg, listened = _setup(radio, pytestconfig, freq)
        if listened_only and not listened:
            skip("state", "the channel doesn't list the outbound's group, so the test needs digital monitor on")
        number = radio.core()["channel_number"]

        def home():
            radio.hil_channel("dmr_duplex")
            assert radio.core()["channel_number"] == number, "not back on the HIL duplex channel"
            if radio.view(["dmr"]).get("dmr.ts") != "1":      # a channel change drops the temporary timeslot
                radio.link.dmr_fields(ts=1)

        call = _call(1, LEAD_S, LONG_SF)
        call["dst"] = tg
        calls = [call] + [dict(c, dst=tg) for c in extra]
        _speech(pytestconfig, calls)
        if radio.view(["dmr"]).get("dmr.ts") != str(radio_ts):
            radio.link.dmr_fields(ts=radio_ts)
        seconds = round(_span_s(call) + 3.0, 1)
        voice = json.dumps(calls, separators=(",", ":"))
        keys = ["call.rx_calls", "call.rx_late_entries", "call.rx_calls_resumed", "call.rx_voice_bursts", "modem.crc",
                "call.rx_end_term", "call.rx_end_sync", "call.rx_end_fade"]
        latch = _hear_all(radio, monitor or not listened)
        try:
            v = radio.view(["dmr"])     # without a vocoder the call and its bursts are still checked, not the voice
            copy = (radio.voice_copy() if v.get("dmr.codec") == "1" or v.get("dmr.modem_voice") == "1" else
                    contextlib.nullcontext())
            with copy as played, bench.lease():
                keys += [played, "voice.rx_repeats", "voice.rx_bad"] if played else []
                job, t0 = _send_outbound(radio, bench, freq, cc, seconds, voice)
                if leave:
                    leave(radio)
                time.sleep(max(0.0, t0 + call["start_s"] + 3 * 0.06 + CHANGE_S - time.monotonic()))
                marked = {}

                def mark():
                    marked["before"] = radio.counters()[1]

                change(radio, home, mark)
                t_done = time.monotonic()
                before = marked.get("before") or radio.counters()[1]
                joined = None
                while joined is None and time.monotonic() - t_done < 4.0:
                    _, now = radio.counters()
                    if _joins(counter_deltas(before, now, keys)) > 0:
                        joined = time.monotonic() - t_done
                    time.sleep(0.1)
                left = (t0 + _span_s(call) - 3 * 0.06 - t_done) / 0.06
                bench.listen_result(job, timeout=seconds + 30)
                time.sleep(1.5)
                _, after = radio.counters()
        finally:
            _hear_all(radio, latch)
            radio.link.clear_temporary()
    if job.returncode not in (0, None):
        text = "".join(job.lines)
        if "unsupported" in text:
            skip("bench", "the bench board can't push voice on an outbound (unsupported)")
        raise AssertionError(f"the bench job ended with {job.returncode}: {text[-400:]}")
    d = counter_deltas(before, after, keys)
    if played:
        d["played"] = d.pop(played) - (d["voice.rx_bad"] if played == "voice.rx_in" else 0)
    print(f"after the change: {d}; joined {'%.2f s' % joined if joined is not None else 'never'}; "
          f"{left:.0f} bursts left")
    return d, joined, left, calls, _records(job)


def _voice_played(d):
    """The voice of the bursts counted came out of the decoder (Radio.voice_copy): a call can be shown and its bursts
    counted while the speaker stays silent. A frame that repeats the one before is no voice. Not checked in firmware
    without a vocoder"""
    if "played" not in d:
        return
    want, new = d["call.rx_voice_bursts"] * 3, d["played"] - d["voice.rx_repeats"]
    assert new >= 0.8 * want - 6, f"{new} new voice frames played of the {want} in the bursts heard: {d}"


def _joins(d):
    """Late entries into the call after the change. The core books one within 1.5 s of the call it ended, with the
    same LC, as that call resumed (rx_calls_resumed), not as a new one (seen after a monitor slot change)"""
    return d["call.rx_late_entries"] + d["call.rx_calls_resumed"]


def _rejoined(d, joined, left):
    """The call went on after the change: joined from its embedded LC within JOIN_S and the rest of it played (four
    superframes' margin, 24 bursts or 1.44 s, about JOIN_S: the bursts lost before the join)."""
    assert joined is not None and joined <= JOIN_S, f"joined {joined} s after the change: {d}"
    assert _joins(d) == 1 and d["call.rx_voice_bursts"] >= left - 24, (d, round(left))
    _voice_played(d)


def _other_channel(pytestconfig):
    """The channel the radio changes to: --dmr-freq's, which isn't the outbound's"""
    other = round(rig(pytestconfig, "dmr-freq") * 1e6)
    if abs(other - round(rig(pytestconfig, "outbound-mhz") * 1e6)) < 12500:
        skip("opt_in", "--dmr-freq is the outbound's frequency: the radio needs another channel to change to")
    return other


@_marked
@pytest.mark.hil_channels("dmr")
@pytest.mark.parametrize("how", ["onto", "away_back"])
def test_outbound_voice_retune(radio, sdr_bench, pytestconfig, how):
    """A channel change mid-call (issue 1759): onto the outbound's channel from --dmr-freq's, or from the outbound's
    to --dmr-freq's and back 1.5 s later. The call goes on, so the radio joins it from the embedded LC."""
    _other_channel(pytestconfig)

    def away(radio):
        radio.hil_channel("dmr")

    def change(radio, home, mark):
        if how == "away_back":
            away(radio)
            time.sleep(1.5)
        mark()
        home()

    d, joined, left, calls, recs = _run_change(radio, sdr_bench, pytestconfig, 1, change,
                                               leave=away if how == "onto" else None)
    _board_calls(recs, calls)
    _rejoined(d, joined, left)


@_marked
@pytest.mark.parametrize("how", ["back", "onto"])
def test_outbound_voice_slot_change(radio, sdr_bench, pytestconfig, how):
    """A slot change mid-call (issues 369, 1759): TS1 to TS2 and back 1.5 s later, or from TS2 to TS1, during a TS1
    call. The core ends its call on each change, so the radio joins the TS1 call again from the embedded LC."""
    def change(radio, home, mark):
        if how == "back":
            radio.link.dmr_fields(ts=2)
            time.sleep(1.5)
        mark()
        radio.link.dmr_fields(ts=1)

    d, joined, left, calls, recs = _run_change(radio, sdr_bench, pytestconfig, 1 if how == "back" else 2,
                                               change)
    _board_calls(recs, calls)
    _rejoined(d, joined, left)


@_marked
def test_outbound_voice_slot_change_other_call(radio, sdr_bench, pytestconfig):
    """A slot change mid-call onto another call: a TS1 call, and one with no headers on TS2 0.72 s later. The radio
    changes from TS1 to TS2 mid-call and joins TS2's call from TS2's own embedded LC: never shown under TS1's talker,
    which the chip's LC register may still hold at the change."""
    shown, seen_at = [], []

    def booked(radio):
        v = radio.link.view(["dmr_stats"])
        return int(v["call.rx_calls"]) + int(v["call.rx_calls_resumed"])

    def change(radio, home, mark):
        mark()
        base = booked(radio)
        radio.link.dmr_fields(ts=2)
        t_change = time.monotonic()
        for _ in range(12):
            # The view keeps the ended call's caller until another call is booked: judge only a call booked since
            # the change (the counter read first, so the caller read after it is that call's or a later one's)
            new = booked(radio) > base
            src = radio.link.view(["dmr_call"]).get("call.src")
            if new:
                shown.append(src)
                if src == str(SRC[2]) and not seen_at:
                    seen_at.append(time.monotonic() - t_change)
            time.sleep(0.2)

    other = _call(2, LEAD_S + 0.72, LONG_SF - 2, headers=0, late=0)
    d, _, left, calls, recs = _run_change(radio, sdr_bench, pytestconfig, 1, change, extra=[other],
                                               listened_only=True)
    _board_calls(recs, calls)
    print(f"call.src after the change: {shown}")
    assert shown and str(SRC[1]) not in shown, f"the radio showed TS1's talker for the TS2 call: {shown}"
    assert seen_at and seen_at[0] <= JOIN_S, f"TS2's talker shown {seen_at} s after the change: {shown}"
    assert d["call.rx_late_entries"] == 1 and d["call.rx_calls_resumed"] == 0, d
    assert d["call.rx_voice_bursts"] >= left - 24, (d, round(left))
    _voice_played(d)


@_marked
def test_outbound_voice_monitor_slot_change(radio, sdr_bench, pytestconfig):
    """The slot change and back with digital monitor on: the radio hears both slots, the core still ends its call on
    the change, and the modem's slot lock stays open, so the core tells the modem itself (rx_call_ended)."""
    def change(radio, home, mark):
        radio.link.dmr_fields(ts=2)
        time.sleep(1.5)
        mark()
        radio.link.dmr_fields(ts=1)

    d, joined, left, calls, recs = _run_change(radio, sdr_bench, pytestconfig, 1, change, monitor=True)
    _board_calls(recs, calls)
    _rejoined(d, joined, left)


@_marked
def test_outbound_voice_monitor_toggle(radio, sdr_bench, pytestconfig):
    """Digital monitor on and off again mid-call, with a call on each slot: only the filters and the modem's slot lock
    change, on the same color code, so the receiver keeps its sync, the core its call and the modem its reception. No
    new call or late entry, the rest of the TS1 call plays, and the radio never shows TS2's talker as the call (an LC
    from the other slot)."""
    shown = []

    def look(radio, n):
        for _ in range(n):
            shown.append(radio.link.view(["dmr_call"]).get("call.src"))
            time.sleep(0.25)

    def change(radio, home, mark):
        mark()
        _hear_all(radio, True)
        look(radio, 6)
        _hear_all(radio, False)
        look(radio, 4)

    other = _call(2, LEAD_S + 0.5, LONG_SF - 2)
    d, joined, left, calls, recs = _run_change(radio, sdr_bench, pytestconfig, 1, change, extra=[other],
                                               listened_only=True)
    _board_calls(recs, calls)
    print(f"call.src during and after the toggle: {shown}")
    assert set(shown) == {str(SRC[1])}, f"the radio showed another call than TS1's: {shown}"
    assert d["call.rx_calls"] == 0 and _joins(d) == 0, f"the toggle ended the call: {d}"
    assert d["call.rx_voice_bursts"] >= left - 6, (d, round(left))
    _voice_played(d)


@_marked
def test_outbound_voice_monitor_off_other_cc(radio, sdr_bench, pytestconfig):
    """Digital monitor off mid-call while the call heard is in another color code than the channel's: the code filter
    now drops that call, so the radio ends the call at the change, not seconds later by a sync loss or fade, and
    doesn't join the call again. The channel takes the next color code (a temporary change) once the radio hears the
    outbound, before the call starts."""
    shown = []
    base = {}

    def stats():
        """(firmware ms, voice bursts the stack has taken): one view read, stamped by the radio"""
        ms, _, kv = radio.link.view_section("dmr_stats")
        return ms, int(kv["call.rx_voice_bursts"])

    def other_cc(radio):
        radio.link.dmr_fields(cc=(int(radio.view(["dmr"])["dmr.cc"]) + 1) % 16)

    def change(radio, home, mark):
        shown.append(radio.link.view(["dmr_call"]).get("call.src"))
        assert radio.view(["dmr"]).get("dmr.hear_all_latch") == "1", "digital monitor wasn't on for the call"
        mark()
        # The bursts are counted from the radio's own time stamps, not the link's: a baseline read just before the
        # command, then the first read that shows the latch off. Link time between them is the radio's to play in
        base["ms"], base["vb"] = stats()
        radio.link.monitor(False)
        t_end = time.monotonic() + 3.0
        while True:
            ms, _, kv = radio.link.view_section("dmr")
            if kv.get("dmr.hear_all_latch") == "0":
                base["off_ms"] = ms
                break
            assert time.monotonic() < t_end, "the hear-all latch stayed on after the monitor command"
        time.sleep(1.0)

    d, joined, left, calls, recs = _run_change(radio, sdr_bench, pytestconfig, 1, change, leave=other_cc,
                                               monitor=True)
    _board_calls(recs, calls)
    assert shown == [str(SRC[1])], f"the radio didn't hear the call in the other color code: {shown}"
    ends = d["call.rx_end_term"] + d["call.rx_end_sync"] + d["call.rx_end_fade"]
    assert ends == 0, f"the call ran on after digital monitor went off, then ended by itself: {d}"
    assert d["call.rx_calls"] == 0 and _joins(d) == 0, f"the radio took the call again: {d}"
    played = stats()[1] - base["vb"]
    window = (base["off_ms"] - base["ms"]) & 0xFFFFFFFF
    # A window of W ms holds at most W // 60 + 1 burst starts, and a burst already in the stack's event queue when the
    # latch clears counts too
    limit = window // 60 + 2
    print(f"{played} bursts played from the baseline; latch seen off {window} ms after it (radio time): "
          f"up to {limit} bursts")
    assert played <= limit, f"the call played on after digital monitor went off: {played} bursts, {d}"
