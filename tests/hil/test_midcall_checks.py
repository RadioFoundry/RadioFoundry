# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""midcall.py's runs and checks on made-up radios (no radio, no bench): every run passes on a radio that behaves, and a
fault fails the steps it is in, by name, and no other. A call shown with no voice above all."""
import itertools
import os
import sys

import pytest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import midcall
from midcall import CHANNELS, FRAME_S, Sample, mode_of

TAKES = 0.25    # a step this long after its time
JOINS = 0.9     # a radio that behaves joins a call this long after it could first hear it

RUNS = {f"{group}: {r.name}": r for group, runs in {
    "repeater": midcall.channels("repeater") + midcall.settings(), "monitor": midcall.monitor(),
    "direct": midcall.channels("direct", monitor_last=True) + [midcall.monitor_during("direct", 6)],
    "p25": midcall.channels("p25"), "nxdn": midcall.channels("nxdn"), "ysf": midcall.channels("ysf"),
    "modes": midcall.modes(), "no digital": midcall.modes(("p25", "nxdn", "ysf")),
}.items() for r in runs}


def heard(step, call):
    """The radio in step can hear call"""
    kind, chan, slot = CHANNELS[step.key]
    return (kind, chan) == (call.kind, call.chan) and (kind != "repeater" or step.monitor or
                                                       call.slot == (step.slot or slot))


def fault_of(fault, step, call, late, fresh):
    """What is wrong with call on the faulty radio: "deaf" (not shown), "silent", "filler" (one frame over and over)"""
    if fault in ("silent", "filler", "deaf"):
        return fault if late else None
    if fault == "starts":           # a call heard from its start has none of its first 2 s
        return None if late else fault
    if fault == "monitor deaf":     # onto a channel during a slot 1 call with monitor on
        return "deaf" if late and fresh and step.monitor and call.slot == 1 and call.kind == "repeater" else None
    if fault == "monitor silent":   # monitor on: slot 2, and slot 1 when the call was joined
        return "filler" if step.monitor and call.kind == "repeater" and (late or call.slot == 2) else None
    return None


def play(run, fault=None, dt=0.12, peak=9000, takes=TAKES, joins=JOINS):
    """judge()'s result for run on a made-up radio. fault, beside fault_of's: "zeros" (it decodes silence), "keeps" (the
    call left plays on), "shows" (its talker stays on the screen), "takes over" (with monitor on, a call that starts on
    the other slot 30 ms ahead of the one playing cuts it off), "wrong name" (one 30 ms after it and without headers
    only takes the screen)"""
    moves = [0.0] + [s.at + takes for s in run.steps[1:]]
    taken = list(zip(moves, [s.at for s in run.steps[1:]] + [run.end]))
    samples, voice, repeats, t, on, was, i = [], 0.0, 0.0, 0.0, None, None, 0
    how = joined = named = None
    while t < run.end + 0.5:
        if i + 1 < len(moves) and t >= moves[i + 1]:
            i += 1
            fresh = run.steps[i].key != run.steps[i - 1].key
            if on and (fresh or not heard(run.steps[i], run.calls[on])):
                was, on = on, None
        step = run.steps[i]
        if on and t >= run.calls[on].voice_s[1]:
            on = named = None
        for n, c in run.calls.items():
            beside = on and n != on and step.monitor and c.kind == "repeater" and 0 <= t - c.start_s < dt and \
                midcall.alignment(run.calls[on], c)
            takes_over = fault == "takes over" and beside == -30
            if fault == "wrong name" and beside == 30 and not c.headers:
                named = n
            if (on is None or takes_over) and heard(step, c) and c.start_s <= t < c.voice_s[1]:
                late = c.start_s < moves[i] or not takes_over and t - c.start_s > 2 * dt
                on, how = n, fault_of(fault, step, c, late, i == 0 or run.steps[i].key != run.steps[i - 1].key)
                joined = max(t, c.voice_s[0]) + (joins if late else 0)
                playing = False
        shown, live = None, False
        if on and t >= joined and how != "deaf":
            c = run.calls[on]
            shown = run.calls[named].n if named else c.n
            playing = playing or step.monitor or c.tg == step.tg or mode_of(c.kind) != "dmr"
            live = playing
            if live and how != "silent":
                voice += dt / FRAME_S
                if how == "filler" or how == "starts" and t < c.voice_s[0] + 2:
                    repeats += dt / FRAME_S
        elif fault in ("keeps", "shows") and on is None and was and t < run.calls[was].voice_s[1]:
            shown, live = run.calls[was].n, fault == "keeps"
            voice += dt / FRAME_S if live else 0
        samples.append(Sample(t, int(voice), int(repeats), 3 if fault == "zeros" else peak, shown, live))
        t += dt
    return midcall.judge(samples, run, taken, {n: c.n for n, c in run.calls.items()})


def failed(run, fault=None, **how):
    return [step for step, bad in play(run, fault, **how).items() if bad and bad != [None]]


@pytest.mark.parametrize("name", RUNS)
def test_a_radio_that_behaves_passes(name):
    assert not any(play(RUNS[name]).values()), play(RUNS[name])
    assert not any(play(RUNS[name], joins=0.1).values())
    assert not any(play(RUNS[name], peak=None).values())        # a radio that can't say the peak


@pytest.mark.parametrize("fault", ["silent", "filler", "deaf"])
@pytest.mark.parametrize("name", RUNS)
def test_a_late_entry_that_fails_is_found_each_time(name, fault):
    """Each step that joins a call the radio didn't show before fails, and each other one passes or isn't judged"""
    run = RUNS[name]
    joins = [s.name for prev, s in zip(run.steps, run.steps[1:])
             if not s.goes_on and any(run.calls[n].start_s < s.at and n not in prev.seen for n in s.plays)]
    assert failed(run, fault) == joins


@pytest.mark.parametrize("name", RUNS)
def test_a_gap_in_the_voice_fails(name):
    """0.8 s without voice in a call that plays on"""
    run = RUNS[name]
    step = next((s for s in run.steps if s.plays and s.at == 0), None)
    if step is None:
        return
    c = run.calls[step.plays[0]]
    t = [i * 0.08 for i in range(int(run.end / 0.08))]
    for gap in (0.0, 0.8):
        at = c.voice_s[0] + 1.7
        samples = [Sample(x, int((x - max(0, min(x - at, gap))) / FRAME_S), 0, None, c.n, True) for x in t]
        assert bool(midcall.plays(samples, at - 0.1, at + 6, "a call", c.n)) == bool(gap)


@pytest.mark.parametrize("name", RUNS)
def test_silence_out_of_the_decoder_fails(name):
    run = RUNS[name]
    assert failed(run, "zeros") == [s.name for s in run.steps
                                    if s.plays and play(run, "zeros")[s.name] != [None]]


@pytest.mark.parametrize("name", RUNS)
@pytest.mark.parametrize("fault", ["keeps", "shows"])
def test_the_call_left_behind_fails(name, fault):
    """Wherever a change leaves a call for a channel with none, or one that starts later"""
    run = RUNS[name]
    left = [s.name for prev, s in zip(run.steps, run.steps[1:]) if prev.plays and prev.key != s.key and not any(
        run.calls[n].start_s < s.at for n in s.plays) and run.calls[prev.plays[-1]].voice_s[1] > s.at + 1]
    assert set(left) <= set(failed(run, fault))


def test_a_call_silent_at_its_start_fails():
    assert failed(RUNS["repeater: channels"], "starts")
    assert "monitor on before a call on the other slot" in failed(RUNS["monitor: monitor during calls"], "starts")


def test_the_faults_found_on_radios():
    """Those with digital monitor on: a call on slot 1 missed after a channel change, a call that is shown and silent,
    and one that the other slot's call cuts off when it starts in step"""
    def all_failed(fault):
        return {s for name, r in RUNS.items() if name.startswith(("repeater", "monitor")) for s in failed(r, fault)}
    slot_1 = {"arrive, slot 1 (0 ms)", "arrive, slot 1 and its talk group (120 ms)", "arrive, slot 1 (240 ms)"}
    assert all_failed("monitor deaf") == slot_1
    silent = all_failed("monitor silent")
    assert slot_1 < silent and "arrive, the other slot (180 ms)" in silent
    assert "monitor on during the other slot's call" in silent
    assert all_failed("takes over") == {f"slot {a} plays on when a slot {b} call starts -30 ms with headers"
                                        for a, b in ((1, 2), (2, 1))}
    assert all_failed("wrong name") == {f"slot {a} plays on when a slot {b} call starts +30 ms without headers"
                                        for a, b in ((1, 2), (2, 1))}


def test_calls_on_both_slots_line_up_as_named():
    """... and the call playing goes on for 5 s after the other starts"""
    for run in midcall.monitor()[-2:]:
        a, b, c = run.calls.values()
        assert [midcall.alignment(a, b), midcall.alignment(b, c)] == [30, -30]
        assert [a.headers, b.headers, c.headers] == [True, False, True] and a.slot == c.slot != b.slot
        assert a.voice_s[1] - b.start_s > 5 and b.voice_s[1] - c.start_s > 5
    s = midcall.settings()[0].calls
    assert midcall.alignment(s["s1"], s["s2"]) == 30


def test_both_slots_as_sent():
    """The voice syncs in the bursts dmr_burst.outbound() makes: slot 1 first, and the alignment midcall works out"""
    import dmr_burst as d
    ambe = d.AMBE_SILENCE * 36
    a, b = midcall.Call(1, "repeater", "B", 0.6, 36), midcall.Call(2, "repeater", "B", 0.78, 36, 9, 2, False)
    air = d.outbound(1, 3, [{"slot": c.slot, "dst": c.tg, "src": c.n, "start_s": c.start_s, "ambe": ambe,
                             "headers": 3 if c.headers else 0} for c in (a, b)])
    size = 3 + 33       # the CACH and a burst
    voice = [i for i in range(len(air) // size)
             if int.from_bytes(air[size * i + 3:size * (i + 1)], "big") >> 108 & (1 << 48) - 1 == d.BS_VOICE_SYNC]
    assert voice == [26, 27, 38, 39] and midcall.alignment(a, b) == 30


def test_a_step_that_only_goes_on_is_not_blamed():
    """The step after a failed one is judged only when it doesn't need the call that failed"""
    out = play(RUNS["monitor: a call on each slot, first on slot 1"], "filler")
    assert out["slot 2 plays on when a slot 1 call starts -30 ms with headers"] == [None]
    assert out["slot 1 plays on when a slot 2 call starts +30 ms without headers"] == []


def test_a_step_not_taken_fails_alone():
    run = RUNS["repeater: channels"]
    good = play(run)
    assert not any(good.values())
    taken = [(0.0, 4.5), "the radio didn't take the step: channel RB", (7.9, 12.0), (12.2, run.end)]
    out = midcall.judge([], run, taken, {n: c.n for n, c in run.calls.items()})
    assert out["from a call into another"] == [taken[1]]


def test_a_step_taken_too_late_fails():
    assert any("too late" in b for b in play(RUNS["repeater: channels"], takes=2.4)["from a call into another"])


def test_a_step_done_after_its_call_started_fails():
    """A step that should be set up before a call starts isn't judged as a late join of it"""
    run = RUNS["monitor: monitor during calls"]
    name = "monitor on before a call on the other slot"
    out = play(run, takes=1.8)
    assert len(out[name]) == 1 and "had started" in out[name][0], out[name]


def test_too_few_samples_fail():
    out = play(RUNS["repeater: channels"], dt=2.0)
    assert any("too few" in b for bad in out.values() for b in bad if b)


@pytest.mark.parametrize("name", RUNS)
def test_the_bench_can_send_it(name):
    """At most a minute in one keying and 8 carriers, no two calls on one slot or in one digital channel at once"""
    run = RUNS[name]
    assert run.end <= 40 and len(run.calls) <= 8 and [s.at for s in run.steps] == sorted(s.at for s in run.steps)
    _sendable(run)


def test_the_bench_can_send_the_modes_a_radio_has():
    """... whichever modes the radio lacks"""
    for n in range(5):
        for missing in itertools.combinations(("p25", "nxdn", "ysf", "VFO"), n):
            for run in midcall.modes(missing):
                _sendable(run)
                assert not any(play(run).values()), (missing, run.name)


def _sendable(run):
    assert len({s.name for s in run.steps}) == len(run.steps)
    assert all(c.frames % midcall.WHOLE[c.kind] == 0 for c in run.calls.values())
    calls = sorted(run.calls.values(), key=lambda c: c.start_s)
    for i, a in enumerate(calls):
        for b in calls[i + 1:]:
            if a.chan == b.chan and (a.slot == b.slot or a.kind != "repeater" or b.kind != "repeater"):
                gap = 0.6 if run.brief else 0.2         # a brief repeater is on the air before and after its call
                assert a.voice_s[1] + gap <= b.start_s, (a, b)


def test_dmr_signals():
    """The repeater and direct mode signals test_midcall.py sends (tools/bench/dmr_burst.py)"""
    import dmr_burst
    dmr_burst._self_test()


def test_failures_outlast_what_ends_the_test(monkeypatch):
    """The steps that failed are reported when a later run skips or raises, and a signal too long for the bench skips
    before the first run"""
    from types import SimpleNamespace

    from _pytest.outcomes import Skipped

    import test_midcall as tm
    runs = midcall.monitor()[:2]
    config = SimpleNamespace(getoption=lambda o: 1)
    tune = SimpleNamespace(hz={"A": 438500000, "B": 438537500}, cc=1)
    ran = []

    def run(tune, bench, config, r):
        ran.append(r)
        if len(ran) > 1:
            raise Skipped("the bench is gone")
        return {"a": ["deaf"], "b": [None]}
    monkeypatch.setattr(tm, "_run", run)
    monkeypatch.setattr(tm, "_signals", lambda *a: [{"start_s": 1.0, "hex": "00" * 24000}])
    with pytest.raises(Skipped):
        tm._test(tune, SimpleNamespace(max_key_s=lambda s: min(s, 10.0)), config, runs)
    assert not ran
    with pytest.raises(AssertionError) as e:
        tm._test(tune, SimpleNamespace(max_key_s=lambda s: s), config, runs)
    said = str(e.value)
    assert said.startswith("1 failures") and "a: deaf" in said and "b: not judged" in said and "is gone" in said


def test_one_unanswered_request_is_no_fault():
    from rfoundry_debug import DebugLinkError

    import test_midcall as tm

    def fails(*errors):
        left = list(errors)

        def do():
            if left:
                raise left.pop(0)
            return "done"
        return do
    assert tm._again(fails(DebugLinkError("no answer"))) == "done"
    with pytest.raises(DebugLinkError):
        tm._again(fails(DebugLinkError("no answer"), DebugLinkError("no answer")))
    with pytest.raises(AssertionError, match="refused"):
        tm._again(fails(DebugLinkError("busy", status=3)))
