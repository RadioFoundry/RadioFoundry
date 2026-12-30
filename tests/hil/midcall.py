# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""What test_midcall.py's runs are made of, with no radio or bench in it: the calls the bench sends in a run, the steps
the radio takes meanwhile, and the checks on the samples taken from the radio. test_midcall_checks.py plays every run
on made-up radios, good and faulty.

A call counts as played only when voice came out of the decoder: a radio can show the caller, the talk group and the
talker alias and count voice bursts while the speaker stays silent, so none of those is ever taken as proof."""
import dataclasses

FRAME_S = 0.020
JOIN_S = 1.5        # a call joined after its start plays, and shows its talker, within this
SETTLE_S = 0.6      # after leaving a call or its end: the voice queue (160 ms) and the display's last update
CLOCK_S = 0.3       # how far the bench's clock may be from the host's: from the key-up to the "started" line
GAP_S = 0.5         # the longest time without a new voice frame while a call plays
JUDGED_S = 0.5      # the least of a call that is judged
PLAYED_MIN, PLAYED_SLACK = 0.85, 4     # of the voice frames due in a window, less a burst: its ends fall inside one
REPEATS_MAX = 0.2   # of the frames played, the same as the one before: stale voice bytes, or a modem's filler. A modem
                    # that shows a call and decodes none of it hands over one frame again and again, at the full rate
WHOLE_REPEATS = 35  # ... in a whole call: the test speech has 21 in 540 frames, a call that starts silent many more
WHOLE_LOST = 18     # frames a call heard from its start may miss (a late sync)
WHOLE_EXTRA = 12    # ... and frames counted past its end (a radio that waits for its terminators)
PEAK_MIN = 1000     # decoded speech peaks at thousands, silence under 10


# From a call's first symbol to its speech: the DMR headers; P25's lead and header; NXDN's and YSF's lead and header
SPEECH_AFTER_S = {"dmr": 0.18, "p25": 0.10, "nxdn": 0.33, "ysf": 0.20}
ENDS_S = 0.2        # from a call's speech to the last of its terminators
BURST_S, SLOT_S = 0.060, 0.030      # a DMR slot's bursts, six a voice superframe; one burst
KEEPS_S = 5.2       # how long a call must play on once another starts on the other slot
TG, OTHER_TG, OTHER_TG_2 = 9, 91, 92    # the channels' talk group, and two none of them lists

# A scratch channel's name: (kind, the bench's channel, timeslot). RZ is in another zone
CHANNELS = {"RA": ("repeater", "A", 1), "RB": ("repeater", "B", 1), "RB2": ("repeater", "B", 2),
            "RZ": ("repeater", "B", 1), "DA": ("direct", "A", 1), "DB": ("direct", "B", 1),
            "PA": ("p25", "A", 1), "PB": ("p25", "B", 1), "NA": ("nxdn", "A", 1), "NB": ("nxdn", "B", 1),
            "YA": ("ysf", "A", 1), "YB": ("ysf", "B", 1), "FM": ("fm", "A", 1), "VFO": ("fm", "A", 1)}


def mode_of(kind):
    return "dmr" if kind in ("repeater", "direct") else kind


@dataclasses.dataclass(frozen=True)
class Call:
    """One call the bench sends: the n-th of its test (its talker), a kind of call on the bench's channel A or B, from
    start_s (from the key-up), its speech lasting frames"""
    n: int
    kind: str
    chan: str
    start_s: float
    frames: int
    tg: int = TG
    slot: int = 1
    headers: bool = True     # DMR: False goes straight into voice

    @property
    def voice_s(self):
        """(first, last) second of its speech"""
        t = self.start_s + (SPEECH_AFTER_S[mode_of(self.kind)] if self.headers else 0)
        return t, t + self.frames * FRAME_S


@dataclasses.dataclass(frozen=True)
class Step:
    """From second at on the radio is on channel key, on its timeslot or slot, with talk group tg and digital monitor on
    or off. It plays the calls plays, by their names in the run, and no other; it may show those of seen. goes_on: it
    was playing the call before the step, which must not interrupt it. once: the call that plays first, to its end just
    after the step's time"""
    name: str
    at: float
    key: str
    plays: tuple = ()
    seen: tuple = ()
    monitor: bool = False
    tg: int = TG
    slot: int = 0
    goes_on: bool = False
    once: str = ""


@dataclasses.dataclass(frozen=True)
class Run:
    """One keying of the bench: calls {name: Call}, and the radio's steps, the first from before the key-up. A repeater
    with a call is on the air for all of it, or with brief only around the call"""
    name: str
    calls: dict
    steps: tuple
    end: float
    brief: bool = False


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
    still = w[0]        # since when no new frame has come
    longest = 0
    for s in w[1:]:
        if s.voice - s.repeats > still.voice - still.repeats:
            still = s
        longest = max(longest, s.t - still.t)
    if longest > GAP_S and not bad:
        bad.append(f"{what}: {longest:.1f} s without a new voice frame")
    if w[-1].peak is not None and w[-1].peak < PEAK_MIN:
        bad.append(f"{what}: the decoded audio peaks at {w[-1].peak}, under {PEAK_MIN}: silence")
    if src is not None:
        other = sorted({str(s.shown) for s in w if s.shown != src})
        if other:
            bad.append(f"{what}: the radio showed {', '.join(other)}, not {src}")
    return bad


def plays_whole(samples, call, src, what):
    """All of call, from src, plays from its start: the failures. Judged with plays() on its middle"""
    t0, t1 = call.voice_s
    before, after = between(samples, 0, call.start_s - CLOCK_S), between(samples, t1 + SETTLE_S, 1e9)
    if not before or not after:
        return [f"{what}: no sample before the call or none after it"]
    got = after[0].voice - before[-1].voice
    bad = plays(samples, t0 + JOIN_S, t1 - CLOCK_S, what, src)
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


def judge_step(samples, run, i, t0, t1, talkers):
    """The checks on step i of run, which the radio had taken at t0 and left at t1: every call it plays is heard, joined
    or from its start, the times between are quiet, and no other call's talker shows. talkers: {call name: as the radio
    shows it}. The failures"""
    step = run.steps[i]
    seen = [talkers[n] for n in step.seen]
    settled = t0 + (SETTLE_S if i else 0)
    late = [n for n in step.plays + step.seen if step.at < run.calls[n].start_s < t0]
    if late:
        return [f"the step due at {step.at:.1f} s was done at {t0:.1f} s, after the call from {talkers[late[0]]} had "
                f"started at {run.calls[late[0]].start_s:.1f} s"]
    if step.once:
        t0 = max(t0, run.calls[step.once].voice_s[1] + ENDS_S)
        settled = t0 + SETTLE_S
    bad = []
    for n in run.calls:
        if n not in step.plays + step.seen:
            bad += never_shown(between(samples, 0, t1), settled, talkers[n], "the call on another channel, slot or "
                               "talk group")
    free = settled      # quiet from here to the next call
    for n in step.plays:
        c, src = run.calls[n], talkers[n]
        v0, v1 = c.voice_s
        what = f"the call from {src}"
        if c.start_s - CLOCK_S > free + 0.4:
            bad += quiet(samples, free, c.start_s - CLOCK_S, f"before {what}", seen)
        if c.start_s - CLOCK_S > t0 and v1 + SETTLE_S < t1:
            bad += plays_whole(samples, c, src, what)
        else:
            a, b = max(t0, v0) + (0 if step.goes_on else JOIN_S), min(t1, v1 - CLOCK_S)
            if b - a < JUDGED_S:
                bad.append(f"{what}: the step due at {step.at:.1f} s was done at {t0:.1f} s, too late to hear it")
            else:
                bad += plays(samples, a, b, what, src)
        free = v1 + SETTLE_S + CLOCK_S
    if t1 - free > 0.5:
        bad += quiet(samples, free, t1, "after the call" if step.plays else "no call to play", seen)
    return bad


def judge(samples, run, taken, talkers):
    """{step name: its failures} of a run. taken: for each step (from, to), when the radio had taken it and when it was
    told to leave, or why it didn't take it. A step that only goes on with a call isn't judged ([None]) when the step
    before it failed: that call wasn't playing"""
    out, before = {}, []
    for i, (step, t) in enumerate(zip(run.steps, taken)):
        if isinstance(t, str):
            bad = [t]
        elif step.goes_on and before:
            bad = [None]
        else:
            bad = judge_step(samples, run, i, *t, talkers)
        out[step.name] = before = bad
    return out


def alignment(a, b):
    """How many ms b's voice superframes start after a's, -150 to 180, for two calls on one repeater: burst A to burst
    A, slot 2's being sent 30 ms after slot 1's"""
    def half(c):
        return round(c.voice_s[0] / BURST_S) * 2 + c.slot - 1
    return ((half(b) - half(a) + 5) % 12 - 5) * 30


# ── the runs ──
# A call lasts past the step that leaves it, so what is left of it shows

WHOLE = {"repeater": 18, "direct": 18, "p25": 18, "nxdn": 4, "ysf": 5}     # voice frames in a DMR superframe, a P25
                                                                            # LDU pair, an NXDN and a YSF frame


def whole(kind, frames):
    """frames made up to a whole number of the kind's frames"""
    return -(-frames // WHOLE[kind]) * WHOLE[kind]


def channels(kind, monitor_last=False, n=1):
    """Two channels of a kind: from one call into another and back, to a channel whose call has ended, from an idle
    channel into a call and out of it again. monitor_last: the second run with digital monitor on, its calls to a talk
    group the channels don't list"""
    a, b = (next(k for k, v in CHANNELS.items() if v[:2] == (kind, x)) for x in "AB")
    calls = {"a1": Call(n, kind, "A", 1.5, whole(kind, 414)), "b1": Call(n + 1, kind, "B", 3.0, 360),
             "b2": Call(n + 2, kind, "B", 12.0, 180)}
    first = Run("channels", calls, (
        Step("on the channel before the call", 0, a, ("a1",)),
        Step("from a call into another", 4.0, b, ("b1",)),
        Step("back into the first call, to its end", 7.0, a, ("a1",)),
        Step("back to the other channel, its call over, then the next call", 11.0, b, ("b2",))), 17.1)
    m, tg = monitor_last, OTHER_TG if monitor_last else TG
    calls = {"a2": Call(n + 3, kind, "A", 1.5, 360, tg), "b3": Call(n + 4, kind, "B", 8.0, 180, tg)}
    return [first, Run("channels, idle" + (", monitor on" if m else ""), calls, (
        Step("on an idle channel", 0, b, monitor=m),
        Step("from an idle channel into a call", 3.0, a, ("a2",), monitor=m),
        Step("from a call to an idle channel, then a call there", 6.0, b, ("b3",), monitor=m)), 13.1)]


def settings(n=11):
    """One repeater channel, digital monitor off: the timeslot and the talk group change during calls"""
    def at(burst):
        return burst * BURST_S
    calls = {"s1": Call(n, "repeater", "B", at(25), 504), "s2": Call(n + 1, "repeater", "B", at(43), 360, slot=2),
             "s2b": Call(n + 2, "repeater", "B", at(230), 432, OTHER_TG, 2)}
    return [Run("timeslot and talk group", calls, (
        Step("a call on the other slot starts in step", 0, "RB", ("s1",)),
        Step("to the other slot's call", 5.0, "RB", ("s2",), slot=2),
        Step("back to the first slot's call, to its end", 8.0, "RB", ("s1",), slot=1),
        Step("another talk group's call", 13.0, "RB", (), ("s2b",), slot=2),
        Step("to its talk group", 16.5, "RB", ("s2b",), tg=OTHER_TG, slot=2),
        Step("away from its talk group", 19.5, "RB", ("s2b",), slot=2, goes_on=True)), 23.9)]


def monitor_during(kind, n):
    """Digital monitor turned on and off during calls to talk groups the channel doesn't list, and on before calls"""
    key, chan = ("RB" if kind == "repeater" else "DB"), "B"
    calls = {"m1": Call(n, kind, chan, 25 * BURST_S, 396, OTHER_TG)}
    steps = [Step("monitor off, another talk group's call", 0, key, (), ("m1",)),
             Step("monitor on during the call", 3.6, key, ("m1",), monitor=True),
             Step("monitor off during the call, on to its end", 6.6, key, ("m1",), goes_on=True)]
    if kind == "direct":
        return Run("monitor during a call", calls, tuple(steps), 10.9)
    calls.update(m2=Call(n + 1, kind, chan, 196 * BURST_S, 108, OTHER_TG_2),
                 m3=Call(n + 2, kind, chan, 264 * BURST_S, 180, OTHER_TG, 2),
                 m4=Call(n + 3, kind, chan, 346 * BURST_S, 180, OTHER_TG_2))
    steps += [Step("monitor off, the next call", 10.84, key, (), ("m2",)),
              Step("monitor on before a call on the other slot", 14.64, key, ("m3",), monitor=True),
              Step("monitor still on, a call on the channel's slot", 20.24, key, ("m4",), monitor=True)]
    return Run("monitor during calls", calls, tuple(steps), 25.84)


def in_step(name, slot, others, n):
    """Digital monitor on, and while a call plays another starts on the other slot, others = ((ms, headers), ...) in
    turn: its voice superframes that long after the playing call's (30 ms: burst A right after its burst A, -30 right
    before), with headers or straight into voice. The first plays on, whole and with its talker shown, for KEEPS_S
    more; when it ends the other is joined, and is the one that plays for the next"""
    calls, steps, headers, once = {}, [], True, None
    first = 1.5 + SPEECH_AFTER_S["dmr"]
    playing = first + JOIN_S                            # from when on the call surely plays
    half = round(first / BURST_S) * 2 + slot - 1        # its burst A, in slots of 30 ms from the key-up
    for i, (ms, heads) in enumerate(others + ((None, None),)):
        me, start = "abcdefgh"[i], half * SLOT_S - (SPEECH_AFTER_S["dmr"] if headers else 0) - (slot - 1) * SLOT_S
        if ms is None:
            ends, nxt = playing + 1.0, None
        else:
            nxt = half + ms // 30
            while nxt * SLOT_S < playing + 0.3:
                nxt += 12
            ends = nxt * SLOT_S + KEEPS_S
        frames = whole("repeater", -int(-(ends - half * SLOT_S) // FRAME_S))
        calls[me] = Call(n + i, "repeater", "B", round(start, 3), frames, (OTHER_TG, OTHER_TG_2)[i % 2], slot, headers)
        ended = calls[me].voice_s[1]
        if once:
            steps.append(Step(f"then the slot {slot} call", once[1], "RB", (me,), monitor=True, once=once[0]))
        if nxt is not None:
            steps.append(Step(f"slot {slot} plays on when a slot {3 - slot} call starts {ms:+d} ms "
                              f"{'with' if heads else 'without'} headers", playing if once else 0, "RB", (me,),
                              monitor=True, goes_on=bool(once)))
            once, playing = (me, ended - 0.35), ended + ENDS_S + JOIN_S + 0.7
            half, slot, headers = nxt, 3 - slot, heads
    return Run(name, calls, tuple(steps), ended + 1.3)


def monitor(n=21):
    """A repeater with digital monitor on: arriving during a call on either slot, at several points of its voice
    superframe; monitor on and off during a call; two calls at once"""
    def at(burst):
        return burst * BURST_S
    calls = {"a": Call(n, "repeater", "A", at(17), 828, OTHER_TG),
             "b": Call(n + 1, "repeater", "B", at(17), 828, OTHER_TG, 2)}
    # The channel change comes at another point of the superframe each time: 0, 60, 120, 180 and 240 ms into it
    arrive = Run("arriving with monitor on", calls, (
        Step("monitor off, a call on the other slot", 0, "RB"),
        Step("arrive, slot 1 (0 ms)", 3.0, "RA", ("a",), monitor=True),
        Step("arrive, slot 2 and its talk group (60 ms)", 5.94, "RB2", ("b",), monitor=True, tg=OTHER_TG),
        Step("arrive, slot 1 and its talk group (120 ms)", 8.88, "RA", ("a",), monitor=True, tg=OTHER_TG),
        Step("arrive, the other slot (180 ms)", 11.82, "RB", ("b",), monitor=True),
        Step("arrive, slot 1 (240 ms)", 14.76, "RA", ("a",), monitor=True)), 17.6)
    calls = {"o": Call(n + 6, "repeater", "B", at(25), 450, OTHER_TG, 2),
             "own": Call(n + 11, "repeater", "B", at(177), 378)}
    other = Run("monitor, the other slot and the channel's own calls", calls, (
        Step("monitor off, the other slot's call", 0, "RB"),
        Step("monitor on during the other slot's call", 3.12, "RB", ("o",), monitor=True),
        Step("monitor off during the other slot's call", 6.52, "RB"),
        Step("monitor off, a call to the channel's talk group", 9.32, "RB", ("own",)),
        Step("monitor on during that call", 13.32, "RB", ("own",), monitor=True, goes_on=True),
        Step("monitor off during that call, on to its end", 15.82, "RB", ("own",), goes_on=True)), 19.62)
    return [arrive, monitor_during("repeater", n + 2), other,
            in_step("a call on each slot, first on slot 1", 1, ((30, False), (-30, True)), n + 12),
            in_step("a call on each slot, first on slot 2", 2, ((30, False), (-30, True)), n + 15)]


# From one mode to another during calls: every order of two modes that the radio can take, a zone and the VFO
MODES = (("FM", "RB", "PA", "NB"), ("NB", "YA", "PB", "RA"), ("RA", "YB", "RA", "NB"), ("NB", "RA", "RZ", "FM"),
         ("VFO", "RB"))
STAY_S, STAY_NXDN_S = 4.0, 7.5      # a modem that restarts its chip for NXDN takes seconds, in and out


def modes(missing=(), n=41):
    """MODES as runs, without the modes a radio lacks"""
    out = []
    for keys in MODES:
        keys = [k for k in keys if k not in missing and mode_of(CHANNELS[k][0]) not in missing]
        for i in range(1, len(keys)):       # a mode left out can bring two calls together on one of the bench's
            was, k = keys[i - 1], keys[i]   # channels, where they would overlap: the second goes to the other one
            if k != was and "fm" not in (CHANNELS[was][0], CHANNELS[k][0]) and CHANNELS[was][1] == CHANNELS[k][1]:
                keys[i] = k[0] + ("B" if k[1] == "A" else "A")
        keys = [k for i, k in enumerate(keys) if not i or k != keys[i - 1]]
        if len(keys) < 2:
            continue
        calls, steps, t = {}, [], 0.0
        for i, key in enumerate(keys):
            kind, chan, _ = CHANNELS[key]
            nxdn = i > 0 and "nxdn" in (kind, CHANNELS[keys[i - 1]][0])
            stay = STAY_S if i == 0 or not nxdn else STAY_NXDN_S
            if kind != "fm":
                last = i == len(keys) - 1       # nothing is left to hear of a call after the run
                frames = whole(kind, 216 if i == 0 else round((stay + (0.7 if last else 2.2)) / FRAME_S))
                calls[f"c{i}"] = Call(n, kind, chan, 1.2 if i == 0 else t - 1.0, frames)
                n += 1
            steps.append(Step(f"on {key}" if i == 0 else f"{keys[i - 1]} to {key}", t, key,
                              (f"c{i}",) if kind != "fm" else ()))
            t += stay
        out.append(Run(" ".join(keys), calls, tuple(steps), t, brief=True))
    return out
