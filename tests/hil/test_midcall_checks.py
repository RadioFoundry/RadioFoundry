# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""midcall.py's checks on made-up radios (no radio, no bench): each case of the tuning matrix passes on a radio that
behaves, and fails on the faults the matrix is for, a call shown with no voice above all."""
import os
import sys

import pytest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import midcall
from midcall import CASES, FRAME_S, Sample

LEAD = 0.18
JOINS = 0.9     # a radio that behaves joins a call this long after it could first hear it


def run(case, fault=None, step=0.12, peak=9000):
    """(samples, calls, stays, end) of case on a made-up radio. fault: "silent" (every call joined late is shown and
    never plays), "filler" (it plays the same frame, at the full rate),
    "starts" (every call starts with 2 s of that), "zeros" (it decodes silence), "keeps" (the first channel's call
    plays on after the change), "shows" (its talker stays on the screen), "deaf" (no call after a change)"""
    calls, moves = midcall.case_calls(case), CASES[case][1]
    end = midcall.end_s(calls)
    edges = [0.0] + [t for t, _ in moves] + [end]
    chans = ["a"] + [c for _, c in moves]
    stays = list(zip(edges, edges[1:], chans))
    out, voice, repeats, t, last = [], 0.0, 0.0, 0.0, 0.0
    while t < end + 1:
        i = next((k for k, (a, b, _) in enumerate(stays) if a <= t < b), len(stays) - 1)
        since, _, chan = stays[i]
        on, late = None, False
        for c in calls:
            v0, v1 = c.voice_s(LEAD)
            joined = max(c.start_s, since) + (JOINS if since > c.start_s else 0)
            if c.chan == chan and joined <= t < v1:
                on, late = c, since > c.start_s
        if i and fault == "deaf":
            on = None
        shown, live = on and on.src, on is not None
        plays = on is not None and t >= on.voice_s(LEAD)[0]
        if fault == "silent" and late:
            plays = False
        if i and fault in ("keeps", "shows") and calls[0].chan == "a" and chan == "b" and t < calls[0].voice_s(LEAD)[1]:
            shown, live = calls[0].src, True
            plays = fault == "keeps"
        if plays:
            voice += (t - last) / FRAME_S
            if fault == "filler" and late or fault == "starts" and t < on.voice_s(LEAD)[0] + 2:
                repeats += (t - last) / FRAME_S
        out.append(Sample(t, int(voice), int(repeats), 3 if fault == "zeros" else peak, shown, live))
        last, t = t, t + step
    return out, calls, stays, end


@pytest.mark.parametrize("case", CASES)
def test_a_radio_that_behaves_passes(case):
    samples, calls, stays, end = run(case)
    assert midcall.judge(samples, calls, stays, LEAD, end) == []


@pytest.mark.parametrize("case", CASES)
def test_a_radio_that_cannot_say_the_peak_passes(case):
    samples, calls, stays, end = run(case, peak=None)
    assert midcall.judge(samples, calls, stays, LEAD, end) == []


@pytest.mark.parametrize("case", ["active_active", "idle_active", "away_back"])
@pytest.mark.parametrize("fault", ["silent", "filler"])
def test_a_call_shown_but_not_heard_fails(case, fault):
    samples, calls, stays, end = run(case, fault)
    last = [s for s in samples if s.shown is not None][-1]
    assert last.live and last.shown == calls[-1].src       # the screen and the state look right
    bad = midcall.judge(samples, calls, stays, LEAD, end)
    assert bad and "voice frames" in bad[0], bad


@pytest.mark.parametrize("case", ["idle_idle_active", "away_back_ended"])
def test_a_call_silent_at_its_start_fails(case):
    samples, calls, stays, end = run(case, "starts")
    assert any("repeat" in b for b in midcall.judge(samples, calls, stays, LEAD, end))


@pytest.mark.parametrize("case", CASES)
def test_silence_out_of_the_decoder_fails(case):
    samples, calls, stays, end = run(case, "zeros")
    assert any("silence" in b for b in midcall.judge(samples, calls, stays, LEAD, end))


@pytest.mark.parametrize("fault", ["keeps", "shows"])
@pytest.mark.parametrize("case", ["active_active", "active_idle", "active_idle_active", "away_back"])
def test_the_call_left_behind_fails(case, fault):
    samples, calls, stays, end = run(case, fault)
    assert any(str(midcall.SRC_A) in b for b in midcall.judge(samples, calls, stays, LEAD, end))


@pytest.mark.parametrize("case", [c for c in CASES if c != "active_idle"])
def test_a_call_never_heard_fails(case):
    samples, calls, stays, end = run(case, "deaf")
    assert midcall.judge(samples, calls, stays, LEAD, end)


def test_a_change_confirmed_too_late_fails():
    """judge() finds nothing to check when the call is over by the time the radio got there"""
    calls = midcall.case_calls("idle_active")
    assert midcall.in_time([(6.5, 6.9, "b")], calls, LEAD) == []
    assert midcall.in_time([(6.5, 14.0, "b")], calls, LEAD)
    assert midcall.in_time([(6.5, 14.0, "a")], calls, LEAD) == []       # no call there
    ended = midcall.case_calls("away_back_ended")
    assert midcall.in_time([(8.5, 8.9, "a")], ended, LEAD) == []        # the first call ended before the change


def test_too_few_samples_fail():
    samples, calls, stays, end = run("active_active", step=2.0)
    assert any("too few" in b for b in midcall.judge(samples, calls, stays, LEAD, end))


def test_dmr_signals():
    """The repeater and direct mode signals test_midcall.py sends (tools/bench/dmr_burst.py)"""
    import dmr_burst
    dmr_burst._self_test()
