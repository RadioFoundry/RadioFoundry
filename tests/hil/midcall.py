# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""What test_midcall.py's cases are made of, with no radio or bench in it: the calls a case sends, the samples taken
from the radio while they are on the air, and the checks on those samples. test_midcall_checks.py runs the checks on
made-up samples, a silent call among them.

A call counts as played only when voice came out of the decoder: a radio can show the caller, the talk group and the
talker alias and count voice bursts while the speaker stays silent, so none of those is ever taken as proof."""
import dataclasses

FRAME_S = 0.020
JOIN_S = 1.5        # a call joined after its start plays, and shows its talker, within this
SETTLE_S = 0.6      # after leaving a call or its end: the voice queue (160 ms) and the display's last update
CLOCK_S = 0.3       # how far the bench's clock may be from the host's: from the key-up to the "started" line
JUDGED_S = 0.5      # the least of a call that is judged
PLAYED_MIN, PLAYED_SLACK = 0.85, 4     # of the voice frames due in a window, less a burst: its ends fall inside one
REPEATS_MAX = 0.2   # of the frames played, the same as the one before: stale voice bytes, or a modem's filler. A modem
                    # that shows a call and decodes none of it hands over one frame again and again, at the full rate
WHOLE_REPEATS = 35  # ... in a whole call: the test speech has 21 in 540 frames, a call that starts silent many more
WHOLE_LOST = 18     # frames a call heard from its start may miss (a late sync)
WHOLE_EXTRA = 12    # ... and frames counted past its end (a radio that waits for its terminators)
PEAK_MIN = 1000     # decoded speech peaks at thousands, silence under 10


@dataclasses.dataclass(frozen=True)
class Call:
    """One call the bench sends: on channel chan, from start_s (from the key-up), its speech lasting frames"""
    chan: str
    src: object             # the talker as the radio shows it
    start_s: float
    frames: int
    tg: int = 9
    slot: int = 1

    def voice_s(self, lead_s):
        """(first, last) second of its speech, lead_s after its first burst"""
        return self.start_s + lead_s, self.start_s + lead_s + self.frames * FRAME_S


@dataclasses.dataclass(frozen=True)
class Sample:
    """The radio at t (s from the key-up). voice: voice frames played since the counters were reset, repeats of them
    the same as the frame before, peak the largest decoded sample of the latest call (None: the radio can't say);
    shown: the talker of the call on now, None when the radio shows none; live: a call is being played"""
    t: float
    voice: int
    repeats: int
    peak: object
    shown: object
    live: bool


def between(samples, t0, t1):
    return [s for s in samples if t0 <= s.t <= t1]


def plays(samples, t0, t1, what, src=None):
    """Voice from src plays all the way from t0 to t1: the failures, [] none"""
    w = between(samples, t0, t1)
    if len(w) < 3 or w[-1].t - w[0].t < 0.5 * (t1 - t0):
        return [f"{what}: {len(w)} samples from {t0:.1f} to {t1:.1f} s, too few to judge"]
    due = (w[-1].t - w[0].t) / FRAME_S
    got = w[-1].voice - w[0].voice
    bad = []
    if got < PLAYED_MIN * due - PLAYED_SLACK:
        shown = sorted({str(s.shown) for s in w})
        bad.append(f"{what}: {got} voice frames played of {due:.0f} from {w[0].t:.1f} to {w[-1].t:.1f} s "
                   f"(the radio showed {', '.join(shown)})")
    elif w[-1].repeats - w[0].repeats > REPEATS_MAX * got:
        bad.append(f"{what}: {w[-1].repeats - w[0].repeats} of {got} voice frames repeat the one before: no speech")
    if w[-1].peak is not None and w[-1].peak < PEAK_MIN:
        bad.append(f"{what}: the decoded audio peaks at {w[-1].peak}, under {PEAK_MIN}: silence")
    if src is not None:
        other = sorted({str(s.shown) for s in w if s.shown != src})
        if other:
            bad.append(f"{what}: the radio showed {', '.join(other)}, not {src}")
    return bad


def plays_whole(samples, call, lead_s, what):
    """All of call plays, from its start: the failures. Judged with plays() on its middle, which takes the talker"""
    t0, t1 = call.voice_s(lead_s)
    before, after = between(samples, 0, call.start_s - CLOCK_S), between(samples, t1 + SETTLE_S, 1e9)
    if not before or not after:
        return [f"{what}: no sample before the call or none after it"]
    got = after[0].voice - before[-1].voice
    bad = plays(samples, t0 + JOIN_S, t1 - CLOCK_S, what, call.src)
    repeats = after[0].repeats - before[-1].repeats
    if repeats > WHOLE_REPEATS:
        bad.append(f"{what}: {repeats} of {got} voice frames repeat the one before")
    if not call.frames - WHOLE_LOST <= got <= call.frames + WHOLE_EXTRA:
        bad.append(f"{what}: {got} voice frames played of the {call.frames} sent")
    return bad


def quiet(samples, t0, t1, what, shown_ok=()):
    """Nothing plays from t0 to t1, and the radio shows no call but those from shown_ok: the failures"""
    w = between(samples, t0, t1)
    if len(w) < 2:
        return [f"{what}: {len(w)} samples from {t0:.1f} to {t1:.1f} s, too few to judge"]
    bad = []
    if w[-1].voice != w[0].voice:
        bad.append(f"{what}: {w[-1].voice - w[0].voice} voice frames played from {w[0].t:.1f} to {w[-1].t:.1f} s")
    if any(s.live for s in w):
        bad.append(f"{what}: the radio was still playing a call")
    shown = sorted({str(s.shown) for s in w if s.shown is not None and s.shown not in shown_ok})
    if shown:
        bad.append(f"{what}: the radio showed a call from {', '.join(shown)}")
    return bad


def never_shown(samples, t0, src, what):
    """src's call isn't on the screen from t0 on: the failures"""
    at = [s.t for s in samples if s.t >= t0 and s.shown == src]
    return [f"{what}: the radio still showed {src} at {at[0]:.1f} s"] if at else []


# ── the tuning matrix: channel "a" is left for channel "b" ──

LEAD_S = 4.0        # the radio is on channel a, hearing it, well before the first call
CHANGE_AT = 6.5     # the channel change: 2.5 s into channel a's call
BACK_AT = 8.0       # away_back: back on channel a
BACK_ENDED_AT = 8.5  # away_back_ended: back after channel a's call ended
LONG, SHORT = 450, 180     # frames: 9 s and 3.6 s, whole DMR superframes, P25 LDU pairs and YSF frames
SRC_A, SRC_B, SRC_NEXT = 9990301, 9990302, 9990303

# case: the calls (channel, talker, start, frames), the changes of channel (second, channel)
CASES = {
    "active_active": ([("a", SRC_A, LEAD_S, LONG), ("b", SRC_B, LEAD_S + 0.3, LONG)], [(CHANGE_AT, "b")]),
    "idle_active": ([("b", SRC_B, LEAD_S, LONG)], [(CHANGE_AT, "b")]),
    "active_idle": ([("a", SRC_A, LEAD_S, LONG)], [(CHANGE_AT, "b")]),
    "idle_idle_active": ([("b", SRC_B, 9.0, SHORT)], [(CHANGE_AT, "b")]),
    "active_idle_active": ([("a", SRC_A, LEAD_S, LONG), ("b", SRC_B, 9.0, SHORT)], [(CHANGE_AT, "b")]),
    "away_back": ([("a", SRC_A, LEAD_S, LONG)], [(CHANGE_AT, "b"), (BACK_AT, "a")]),
    "away_back_ended": ([("a", SRC_A, LEAD_S, SHORT), ("a", SRC_NEXT, 10.0, SHORT)],
                        [(CHANGE_AT, "b"), (BACK_ENDED_AT, "a")]),
}


def case_calls(case, tg=9, slot_b=1, chans=("a", "b"), talkers=(SRC_A, SRC_B, SRC_NEXT)):
    """The case's calls, its channels a and b named chans, its talkers talkers"""
    chan, src = dict(zip("ab", chans)), dict(zip((SRC_A, SRC_B, SRC_NEXT), talkers))
    return [Call(chan[c], src[s], at, n, tg, 1 if c == "a" else slot_b) for c, s, at, n in CASES[case][0]]


def end_s(calls):
    """When every call has ended and the radio has settled, headers and terminators of any mode included"""
    return max(c.start_s + c.frames * FRAME_S for c in calls) + 1.0


def in_time(changes, calls, lead_s):
    """changes, [(due, confirmed, channel)]: each was confirmed early enough to hear a call that was still on the air
    when it was due. Else judge() would find that call over and nothing to check. The failures"""
    leads = lead_s if isinstance(lead_s, dict) else {c.chan: lead_s for c in calls}
    bad = []
    for due, done, chan in changes:
        for c in calls:
            if c.chan == chan and due < c.voice_s(leads[chan])[1] < done + JOIN_S + CLOCK_S + JUDGED_S:
                bad.append(f"the change to {chan} due at {due:.1f} s was came at {done:.1f} s: too late to hear the "
                           f"call from {c.src}")
    return bad


def judge(samples, calls, stays, lead_s, end, seen=()):
    """The checks on a run: stays, [(from, to, channel)], is where the radio was, from when it was there (a change
    confirmed) until it was told to leave; channel None: not judged. On each stay: a call that started on its channel
    before is joined, one that starts there plays whole, the times between calls are quiet, and no other channel's
    talker shows. A channel may as well be a slot, a talk group or digital monitor on: what makes the radio play a
    call. seen: the talkers a radio may show while it doesn't play them (a call to another talk group). lead_s: from a
    call's first burst to its speech, or a dict of them by channel. The failures"""
    leads = lead_s if isinstance(lead_s, dict) else {c.chan: lead_s for c in calls}
    bad = []
    for i, (t0, t1, chan) in enumerate(stays):
        if chan is None:
            continue
        t1 = min(t1, end)
        name = f"channel {chan} from {t0:.1f} s"
        mine = sorted((c for c in calls if c.chan == chan), key=lambda c: c.start_s)
        for c in calls:
            if c.chan != chan and c.src not in [m.src for m in mine] and c.src not in seen:
                bad += never_shown(between(samples, 0, t1), t0 + (SETTLE_S if i else 0), c.src, name)
        free = t0 + (SETTLE_S if i else 0)       # quiet from here to the next call
        for c in mine:
            v0, v1 = c.voice_s(leads[chan])
            if v1 + SETTLE_S <= t0 or c.start_s >= t1:
                continue
            what = f"{name}, the call from {c.src}"
            if c.start_s - CLOCK_S > free + 0.4:
                bad += quiet(samples, free, c.start_s - CLOCK_S, f"{name}, before the call from {c.src}", seen)
            if c.start_s - CLOCK_S > t0 and v1 + SETTLE_S < t1:
                bad += plays_whole(samples, c, leads[chan], what)
            else:
                bad += plays(samples, max(t0, v0) + JOIN_S, min(t1, v1 - CLOCK_S), what, c.src)
            free = v1 + SETTLE_S + CLOCK_S
        if t1 - free > 0.5:
            bad += quiet(samples, free, t1, f"{name}, no call on it", seen)
    return bad
