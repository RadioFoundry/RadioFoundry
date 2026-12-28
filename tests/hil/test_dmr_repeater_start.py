# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""
The slot of a key-up through a repeater, judged from the air alone: the SDR bench decodes the repeater's output and the
radio's bursts on one clock, and each start must fall under the output's burst of the radio's timeslot, by the CACH TC
that burst carried (slot_judge.py). test_dmr_repeater_slots judges whole calls by the repeater's own labels; here the
start is the test, made where a radio's slot numbers can be missing, old or wrong, and the repeater is checked too: slot
marks that break inside a key-up, or its label for a start against the marks, is the rig's fault and stops the run.

The options and rig of test_dmr_repeater_burst_offset, with a full duplex bench board (the bench_repeater job).
--slot-keyups key-ups a case (default 20: finds a fault in 1 start of 7 or more, at 95 %; 300 with none wrong: under
1 %), in rounds of ROUND or as many as one key-up of the bench board has time for. Timeslots in turn. A case has to end within the bench's session
(300 s): 10 key-ups at most for returns, fade and hang_end, run twice.

| Case | The repeater | PTT |
|---|---|---|
| mode_change | up all along | 0-0.3 s after FM to DMR |
| channel_change | up all along | 0-0.3 s after coming back from the next channel |
| wake | down, comes up 0.6 s after PTT | with the repeater down |
| returns | off 1.3 s, back with new slot timing | 0-0.6 s after it comes back |
| fade | off 0.3 s, back on the same slots | 0-0.6 s after it comes back |
| hang_end | drops | 0.3 s before to 0.5 s after the drop |
| after_over | up all along | 0-0.3 s after the radio's own last call |
| other_slot | up all along, a call on the other slot | at once |

Every key-up must be sent (hang_end: may be refused, or wait for the repeater). A start is wrong on the other slot, more
than slot_judge.STEP_S off the output's, or made with the output gone for more than BLIND_S.
"""
import collections
import json
import random
import statistics
import time

import pytest

import slot_judge
from hil_run import RigError
from rfoundry_hil import diag_lines, skip
from test_dmr_repeater_slots import _beacon, _session, _voice_by_slot

ROUND = 10
LATE_S = 0.5     # sent this long after PTT: counted as late, not failed (a wake waits for the repeater)
CALL_S = 0.9


def _clock(req, rows):
    """time.monotonic() less the bursts' clock, from the arrivals: the least late one"""
    arrived = [at for d, at in zip(list(req.replies), list(req.stamps)) if "burst" in d]
    return min(at - r["at"] for at, r in zip(arrived, rows))


class _Round:
    """One run of the repeater, both of its frequencies watched, and the key-ups made in it"""

    def __init__(self, s, n, tally, waits, repeats):
        self.s, self.n, self.tally, self.waits, self.repeats = s, n, tally, waits, repeats

    def run(self, case, rnd):
        s = self.s
        s.calls = []
        seconds = case.seconds(self.n)
        self.watch = [s.bench.bursts_start(f, seconds + 4, cc=s.cc) for f in (s.freq, s.split)]
        case.body(s, self.n, rnd, seconds)
        s.bench.repeater_result(s.rpt, timeout=seconds + 60)
        self.judge(case)

    def judge(self, case):
        s = self.s
        (out, out_done), (inb, in_done) = (s.bench.bursts_result(w) for w in self.watch)
        lost = [d.get("lost") for d in (out_done, in_done) if d.get("complete") is False]
        if lost:
            raise RigError(f"the bench board lost bursts: {lost}")
        if not out:
            raise RigError(f"the SDR bench decoded none of the repeater's output on {s.freq} MHz")
        fs, sc0 = s.bench._api_info(rx=True)["window"]["fs"], out[0]["sc"]
        out, inb = slot_judge.times(out, fs, sc0), slot_judge.times(inb, fs, sc0)
        base = _clock(self.watch[0], out)
        keys, stray = slot_judge.keyings(out)
        ups = sum('"key": true' in x for x in s.rpt.lines)
        if ups and len(keys) > ups:
            raise RigError(f"the repeater's slot marks broke inside a key-up: {len(keys)} runs in {ups} key-ups")
        overs = slot_judge.match(slot_judge.overs(inb), [(c["t0"] - base, c["t1"] - base) for c in s.calls])
        ends = [min(c["t1"] + 1.0, n["t0"]) for c, n in zip(s.calls, s.calls[1:] + [{"t0": float("inf")}])]
        for c, o, end in zip(s.calls, overs, ends):
            got, off = ("not sent", None) if o is None else slot_judge.judge(o, keys, c["ts"])
            wait = ""
            if o is not None:
                self.waits.append(o[0]["at"] + base - c["t0"])
                wait = f", sent {self.waits[-1]:.2f} s after PTT"
            print(f"  TS{c['ts']} {c['what']}: {got}{'' if off is None else f' ({off:+.2f} ms)'}{wait}")
            # Not where another call's voice, or our last over's, can be on the output at PTT
            other = case in (CASES["other_slot"], CASES["after_over"])
            heard = None if other else slot_judge.repeated(out, c["t0"] - base, end - base)
            if heard is not None:
                self.repeats.append(heard)
                print(f"    repeated {heard:.2f} s after PTT")
            label = _voice_by_slot(s.rpt, c["t0"], c["t1"] + 0.8)
            if got == "ok" and label.get(3 - c["ts"], 0) > label.get(c["ts"], 0):
                raise RigError(f"the repeater labels a TS{c['ts']} start {dict(label)}, against its own slot marks")
            self.tally[got] += 1
        print(f"round: {len(keys)} runs of slot marks, {stray} stray, {len(out)} bursts out, {len(inb)} in")


def _up(s, seconds):
    s.start(seconds, beacon=seconds + 60, beacon_len=seconds)
    s.wait_up()


def _keyup(s, what, seconds=CALL_S):
    s.call(seconds, what)


def _mode_change(s, n, rnd, seconds):
    _up(s, seconds)
    for _ in range(n):
        ts = 3 - s.ts
        s.radio.link.dmr_fields(mode="fm")
        time.sleep(rnd.uniform(0.3, 1.5))
        s.radio.link.dmr_fields(mode="dmr", ts=ts)
        s.ts = ts
        delay = rnd.uniform(0.0, 0.3)
        time.sleep(delay)
        _keyup(s, f"{delay:.2f} s after FM to DMR")


def _channel_change(s, n, rnd, seconds):
    _up(s, seconds)
    number = s.radio.core()["channel_number"]
    for _ in range(n):
        s.radio.link.channel_step(1)
        s.radio.wait_for(lambda c: c.get("channel_number") != number, timeout=5, what="the next channel")
        time.sleep(rnd.uniform(0.3, 1.5))
        s.radio.link.channel_step(-1)
        s.radio.wait_for(lambda c: c.get("channel_number") == number, timeout=5, what="back on the test channel")
        s.ts = int(s.radio.view(["dmr"])["dmr.ts"])
        delay = rnd.uniform(0.0, 0.3)
        time.sleep(delay)
        _keyup(s, f"{delay:.2f} s after the channel change")


def _wake(s, n, rnd, seconds):
    period, phase, answer = 9.0, 6.0, 0.6
    at = s.start(seconds, beacon=period, beacon_len=3.0, phase=phase)
    for k in range(n):
        due = at + phase + k * period - answer
        time.sleep(max(0.0, due - 1.0 - time.monotonic()))
        s.set_ts(3 - s.ts)
        time.sleep(max(0.0, due - time.monotonic()))
        _keyup(s, "with the repeater down", 2.5)


def _back(gap):
    """The repeater off for gap s, PTT soon after it is back: only when the radio had its last key-up to lock to"""
    def body(s, n, rnd, seconds):
        s.start(seconds, beacon=3.0 + gap, beacon_len=3.0)
        k, was_up = 0, False
        while len(s.calls) < n:
            k += 1
            on, skipped = _beacon(s.rpt, k, 30)
            if skipped or not was_up:
                was_up = not skipped
                if was_up:
                    s.set_ts(3 - s.ts)
                continue
            time.sleep(max(0.0, on + rnd.uniform(0.0, 0.6) - time.monotonic()))
            _keyup(s, f"{time.monotonic() - on:.2f} s after the repeater came back")
            was_up = False
    return body


def _hang_end(s, n, rnd, seconds):
    s.start(seconds, beacon=9.0, beacon_len=3.0)
    k = 0
    while len(s.calls) < n:
        k += 1
        on, skipped = _beacon(s.rpt, k, 30)
        if skipped:
            continue
        s.set_ts(3 - s.ts)
        delay = rnd.uniform(-0.3, 0.5)
        time.sleep(max(0.0, on + 3.0 + delay - time.monotonic()))
        _keyup(s, f"{delay:+.2f} s from the repeater's drop")


def _after_over(s, n, rnd, seconds):
    _up(s, seconds)
    for k in range(n):
        delay = rnd.uniform(0.0, 0.3)
        time.sleep(delay)
        _keyup(s, f"{delay:.2f} s after the last call")
        if k % 4 == 3:
            s.set_ts(3 - s.ts)


def _other_slot(s, n, rnd, seconds):
    s.set_ts(3 - s.ts)
    voice = [{"slot": 3 - s.ts, "src": 9990099, "dst": 99, "group": True, "start_s": 2.0,
              "superframes": int((seconds - 3) / 0.36)}]
    s.rpt = s.bench.outbound_start(s.freq, s.cc, seconds, voice=voice)
    s.wait_up()
    time.sleep(2.0)
    for _ in range(n):
        time.sleep(rnd.uniform(0.3, 1.0))
        _keyup(s, "with a call on the other slot")


Case = collections.namedtuple("Case", "body seconds may_refuse", defaults=(False,))
CASES = {
    "mode_change": Case(_mode_change, lambda n: 12 + 5 * n),
    "channel_change": Case(_channel_change, lambda n: 12 + 6 * n),
    "wake": Case(_wake, lambda n: 14 + 9 * n),
    "returns": Case(_back(1.3), lambda n: 20 + 20 * n),
    "fade": Case(_back(0.3), lambda n: 20 + 16 * n),
    "hang_end": Case(_hang_end, lambda n: 20 + 18 * n, True),
    "after_over": Case(_after_over, lambda n: 12 + 3 * n),
    "other_slot": Case(_other_slot, lambda n: 12 + 4 * n),
}


@pytest.mark.feature("dmr_voice")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.sdr_rx
@pytest.mark.codeplug_write
@pytest.mark.hil_channels("dmr", "watch")
@pytest.mark.parametrize("case", CASES)
def test_dmr_repeater_start(radio, sdr_bench, pytestconfig, case):
    keyups = pytestconfig.getoption("--slot-keyups")

    def body(s, rnd):
        s.outbound = True       # judged here, not by the repeater's labels
        sdr_bench.need_bursts_cach(s.freq)
        if not sdr_bench.can_watch(s.split):
            skip("bench", f"{s.split} MHz is outside the bench board's receive window")
        if not sdr_bench.hears_while_keyed():
            skip("bench", "the bench board can't decode the radio while it keys the repeater's output")
        limit = sdr_bench.max_key_s(1e6)
        fits = sum(CASES[case].seconds(n) <= limit for n in range(1, ROUND + 1))    # key-ups in one run of the repeater
        if not fits:
            skip("bench", "the bench board's longest key-up is shorter than a round of one")
        tally, waits, repeats = collections.Counter(), [], []
        radio.link.reset()
        left = keyups
        while left > 0:
            n = min(fits, left)
            _Round(s, n, tally, waits, repeats).run(CASES[case], rnd)
            left -= n
        print(f"{case}: {json.dumps(tally)}")
        if waits:
            print(f"PTT to air: median {statistics.median(waits):.2f} s, longest {max(waits):.2f} s, "
                  f"{sum(w > LATE_S for w in waits)} of {len(waits)} over {LATE_S} s")
        if repeats:
            print(f"PTT to the repeater's output: median {statistics.median(repeats):.2f} s, "
                  f"longest {max(repeats):.2f} s, {len(repeats)} of {len(waits)} heard")
        # Where the bursts fell after the slot interrupt, and the receiver restarts: the limits the slot numbers rest on
        for line in diag_lines(radio):
            if line.startswith(("ms ", "ms12 ", "rs i")):
                print(f"radio: {line}")
        bad = {k: v for k, v in tally.items() if k != "ok" and not (k == "not sent" and CASES[case].may_refuse)}
        assert not bad, f"{sum(bad.values())} of {keyups} starts: {bad}"
        assert tally["ok"] > 0, "no start reached the air"
    _session(radio, sdr_bench, pytestconfig, body)
