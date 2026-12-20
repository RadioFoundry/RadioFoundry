# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""
Slot timing through a duplex repeater, under the conditions that can upset it (ETSI TS 102 361-1 5.1.1, aligned
timing; docs/spec/dmr-modem.md). A subscriber on TSx must send under the outbound's TSx every time: whether it woke the
repeater or found it up, after a timeslot or channel change, a long idle, a reboot, or an outbound that dropped and
came back on a new slot phase, and all through a long call.

Opt-in like test_dmr_tx_split_repeater (--allow-rf, --allow-codeplug-write, --split-tx-mhz): the test channel's TX
frequency is set to --split-tx-mhz over CPS (backed up, restored and verified afterwards) and the bench modem is a
duplex repeater on the pair (the bench_repeater job: input --split-tx-mhz, output --dmr-freq). Its idle receiver doesn't
hear a radio's BS_Dwn_Act on this bench, so it is kept up by its beacon (a local wake-up with the hang time as long as
the beacon) or answers a wake-up on a timer.

Every call is judged by the voice bursts the repeater's input heard while the radio was keyed (the events' arrival on
the host): at least half of what the call's length should give (quick_rekey's second calls 80 %: a wake-up costs about
0.7 s), and at least 90% of them on the radio's timeslot. A
call on the other slot, or one the repeater couldn't put on its slot grid, fails the scenario. Calls alternate
between TS1 and TS2 (a temporary override, cleared afterwards) unless the scenario needs the channel's own.

| Scenario | The repeater | The radio |
|---|---|---|
| up_ts_changes | up all along | 10 calls, the timeslot changed 0-3 s before each key-up |
| long_idle | up all along | 80 s idle listening to the outbound, then a call on each slot |
| rekey | 4 s beacons 0.5 s apart: the outbound drops and comes back on a new phase | keys 0.2-0.8 s after a rekey, 6 times |
| channel_change | up all along | to the next channel for 2-5 s and back, keys within 0.5 s, 4 times |
| long_call | up all along | a 25 s call on each slot |
| boot | up all along | restarted, keys as soon as the link answers, then again once settled |
| wake_ts | down at each key-up, answers 0.6 s after it | the timeslot changed 1 s before, 5 calls |
| mixed_gaps | wakes and drops on the radio's own traffic | 36 calls: back to back, 0.1-4 s apart, and 5-9 s apart so it drops; both slots |
| quick_rekey | woken by the first call of each pair, drops between pairs | 6 pairs: a 2.5 s call, then a 1.5 s one keyed 0-0.05 s after it, which finds the repeater up: no wake-up |

test_dmr_repeater_burst_offset (the same options, and the SDR bench): where in the slot the radio's inbound bursts
fall. On a bench board (--bench-api) the reference is the board's idle outbound with no repeater behind it, and the
bursts come from the receive board (--bench-api-rx, a second board: the first can't hear while it transmits). The centers of the inbound and outbound bursts are aligned, the inbound slots 30 ms after the outbound ones (ETSI
TS 102 361-1 4.1), and the 1 ms the standard allows is for propagation and drift (10.2.3.1.3), not for the radio's own
error. With the repeater up all along, the SDR bench decodes both sides of an 8 s call (burst start from the sync
correlation, one sample clock): the median of each inbound burst's offset from the nearest outbound burst plus 30 ms
must be within OFFSET_MAX_MS, over at least 50 bursts. The HR_C7000 radios set it with tx_pre_on
(docs/spec/modem-hrc7000.md 2.1).

test_dmr_repeater_inbound_fec (the same options and bench as the burst offset): the radio's voice through a repeater
must be as clean as on a simplex channel. A radio that listens to the outbound between its own bursts (the modem's
tx_listen_split) retunes its synthesizer twice a burst and receives there, and its bursts must still reach the
repeater clean (issue 609: 4-5 % BER on a duplex hotspot against 0.2 % before). With the board's idle outbound up all
along, a call of up to 6 s: the receive board decodes the radio's inbound bursts, and the AMBE bits its FEC corrected
must be at most INBOUND_FEC_MAX of those sent, with no frame past correction. A radio that doesn't listen reads 0
here. One whose modem followed the outbound's timing while it listened read 0.01-0.12 % on a 50 kHz split (1.3 % on
18.5 MHz): its bursts stepped by half a symbol every few seconds, and the burst at a step carried the errors (the
board's receiver forgives more than a hotspot's). With the timing held, a wide split can still leave single bits in a
burst's first frame while the carrier settles after the retune (0.05 % on 15.4 MHz). call.rx_in_tx shows whether the
radio heard the outbound between its bursts.
Use a split like a real repeater's (several MHz) when the receive board can be tuned there: the synthesizer's step is
part of what is tested.

Both SDR tests key the board's outbound once for the whole call: as long as the board allows (info tx.max_key_s, 10 s
on some boards) and at most OUTBOUND_S. The call fits in what is left of it after the radio locks to it. A board can't
decode the radio while it keys the outbound, so they need a second board for receiving (--bench-api-rx) or a full
duplex one.
"""
import bisect
import collections
import json
import random
import statistics
import time

import pytest

from rfoundry_hil import skip
from test_dmr_tx import _dmr_tx_setup, _wait_line
from hil_config import rig

VOICE_PER_S = 1 / 0.060         # one voice burst per 60 ms frame on our slot
OFFSET_MAX_MS = 0.25            # the inbound burst against the outbound + 30 ms (test_dmr_repeater_burst_offset)
AMBE_BITS_PER_BURST = 3 * 72   # three AMBE+2 frames in a voice burst
INBOUND_FEC_MAX = 0.0005       # AMBE bits corrected in the radio's inbound voice (test_dmr_repeater_inbound_fec),
                               # of all bits sent: only the protected ones show a correction, so the true BER is higher
OUTBOUND_S = 20.0               # the board's idle outbound for the SDR tests, at most (its max_key_s may be shorter)
CALL_MIN_S = 4.0                # the shortest call the SDR tests judge (about 66 voice bursts)


def _voice_by_slot(rpt, t0, t1):
    """Voice bursts the repeater's input heard between t0 and t1 (time.monotonic(), by the events' arrival)."""
    got = collections.Counter()
    for line, at in zip(list(rpt.lines), list(rpt.stamps)):
        if not t0 <= at <= t1:
            continue
        try:
            rx = json.loads(line).get("rx")
        except ValueError:
            continue
        if rx and "voice" in rx:
            got[rx["slot"]] += 1
    return got


class _Session:
    """The split channel, one bench repeater run, and the calls made through it."""

    def __init__(self, radio, sdr_bench, pytestconfig):
        self.radio, self.bench = radio, sdr_bench
        self.split = pytestconfig.getoption("--split-tx-mhz")
        self.freq, self.cc, _, d = _dmr_tx_setup(radio, pytestconfig, channel=True)   # a stored channel made split
        self.ts = int(d["dmr.ts"])
        self.calls = []
        self.outbound = False       # the bench's outbound alone, no repeater input to judge the calls by
        self.woken = []             # quick_rekey: the pairs whose second call woke a repeater that was up

    def start(self, seconds, beacon, beacon_len, phase=1.0):
        self.rpt = self.bench.repeater_start(self.split, self.freq, self.cc, seconds=seconds,
                                             extra=f"--beacon {beacon} --beacon-len {beacon_len} --beacon-phase {phase}")
        return _wait_line(self.rpt, "beacon every", 20)

    def wait_up(self, timeout=15):
        self.radio.wait_for(lambda x: x.get("dmr.repeater_up") == "1", timeout=timeout, sections=("dmr",),
                            what="the radio hearing the repeater's outbound")

    def set_ts(self, ts):
        self.radio.link.dmr_fields(ts=ts)
        self.ts = ts

    def call(self, seconds, what, share=0.5, watch=False):
        """A call of seconds on the radio's timeslot; PTT re-armed every second (the debug link's hold is 10 s). share:
        of the voice the length should give, what the repeater must hear. watch: polls the phase, True if it woke."""
        radio = self.radio
        t0, rearm, woke = time.monotonic(), 1.0, False
        radio.link.ptt(True, 3000)
        try:
            while time.monotonic() - t0 < seconds:
                if watch:
                    woke |= radio.view(["dmr"]).get("dmr.phase") == "tx_wakeup"
                    time.sleep(0.03)
                else:
                    time.sleep(min(1.0, max(0.0, seconds - (time.monotonic() - t0))))
                if rearm <= time.monotonic() - t0 < seconds:
                    radio.link.ptt(True, 3000)
                    rearm += 1.0
        finally:
            radio.link.ptt(False)
        t1 = time.monotonic()
        radio.wait_for(lambda x: x.get("state") != "tx", timeout=5, what="TX ended")
        self.calls.append({"ts": self.ts, "t0": t0, "t1": t1, "s": seconds, "what": what, "share": share})
        return woke

    def judge(self):
        self.bench.repeater_result(self.rpt, timeout=180)
        if self.outbound:
            return
        bad = []
        for k, c in enumerate(self.calls):
            got = _voice_by_slot(self.rpt, c["t0"], c["t1"] + 0.8)
            n, want = sum(got.values()), c["s"] * VOICE_PER_S
            ok = n >= c["share"] * want and got.get(c["ts"], 0) >= 0.9 * n
            print(f"call {k + 1} TS{c['ts']} {c['s']:.1f} s ({c['what']}): repeater input {dict(got)}"
                  f"{'' if ok else '  <- FAIL'}")
            if not ok:
                bad.append(f"call {k + 1} on TS{c['ts']} ({c['what']}): {dict(got)}")
        keys = [json.loads(x).get("key") for x in self.rpt.lines if x.startswith("{") and '"key"' in x]
        print(f"repeater transmitter: {keys.count(True)} key-ups, {keys.count(False)} drops")
        assert self.calls, "no call was made"
        assert not bad, f"{len(bad)} of {len(self.calls)} calls short or not on the radio's slot: {bad}"
        assert not self.woken, f"second calls of pairs {self.woken} woke a repeater that was up"


def _session(radio, sdr_bench, pytestconfig, backup_dir, body):
    split = pytestconfig.getoption("--split-tx-mhz")
    if not split:
        skip("opt_in", "give the split channel's TX frequency: --split-tx-mhz MHz (one you may transmit on)")
    if abs(split - rig(pytestconfig, "dmr-freq")) < 0.0125:
        skip("opt_in", "--split-tx-mhz must differ from --dmr-freq")
    if radio.view().get("set.tx_inhibit") == "1":
        skip("state", "the radio's TX inhibit is on (set.tx_inhibit=1)")
    import cps_client
    from test_cps import codeplug_edited
    s = _Session(radio, sdr_bench, pytestconfig)
    number = int(radio.core()["channel_number"])
    tx_hz = round(split * 1e6)
    with codeplug_edited(radio, backup_dir, lambda img: cps_client.set_channel_tx(img, number, tx_hz), "split"):
        radio.wait_for(lambda x: x.get("tx_hz") == str(tx_hz), timeout=5, what="the channel's TX frequency")
        radio.lowest_power()
        try:
            with sdr_bench.lease():
                body(s, random.Random(250))
                s.judge()
        finally:
            radio.link.clear_temporary()


def _up_all_along(s, seconds):
    """The repeater keyed for the whole run: one beacon as long as the run."""
    s.start(seconds, beacon=seconds + 60, beacon_len=seconds)
    s.wait_up()


def _up_ts_changes(s, rnd):
    _up_all_along(s, 80)
    for delay in (0.0, 0.05, 0.1, 0.2, 0.3, 0.4, 0.8, 1.5, 2.2, 3.0):
        s.set_ts(3 - s.ts)
        time.sleep(delay)
        s.call(1.5, f"key-up {delay:.2f} s after the timeslot change")
        time.sleep(1.0)


def _long_idle(s, rnd):
    _up_all_along(s, 120)
    time.sleep(80)
    for _ in range(2):
        s.call(2.0, "after 80 s idle on the outbound")
        s.set_ts(3 - s.ts)
        time.sleep(1.0)


def _beacon(rpt, n, timeout):
    """(arrival, skipped) of the bench repeater's beacon n: skipped when its transmitter was already up."""
    tag, end = f'"beacon": {n},', time.monotonic() + timeout
    while time.monotonic() < end:
        for line, at in zip(list(rpt.lines), list(rpt.stamps)):
            if tag in line:
                return at, '"skipped"' in line
        time.sleep(0.05)
    raise AssertionError(f"no beacon {n} from the bench repeater in {timeout} s")


def _rekey(s, rnd):
    # Beacons 4.5 s apart, 4 s long: the outbound is down about 0.5 s between two, and comes back on its own phase.
    # The radio keys into a beacon only when the one before was on air too (it was locked to that one). A call holds
    # the transmitter for the hang time after it, so the next beacon is skipped
    at = s.start(130, beacon=4.5, beacon_len=4.0)
    n, prev_on = 0, False
    while len(s.calls) < 6:
        n += 1
        on, skipped = _beacon(s.rpt, n, 30)
        if skipped or not prev_on:
            prev_on = not skipped
            if prev_on:
                s.set_ts(3 - s.ts)      # changed during the beacon the radio locks to
            continue
        time.sleep(max(0.0, on + rnd.uniform(0.2, 0.8) - time.monotonic()))
        s.call(1.2, f"{time.monotonic() - on:.2f} s after a rekey (beacon {n}, {on - at:.1f} s in)")
        prev_on = False


def _channel_change(s, rnd):
    _up_all_along(s, 80)
    number = s.radio.core()["channel_number"]
    for k in range(4):
        s.radio.link.channel_step(1)
        s.radio.wait_for(lambda c: c.get("channel_number") != number, timeout=5, what="the next channel")
        time.sleep(rnd.uniform(2.0, 5.0))
        s.radio.link.channel_step(-1)
        s.radio.wait_for(lambda c: c.get("channel_number") == number, timeout=5, what="back on the test channel")
        delay = rnd.uniform(0.0, 0.5)
        time.sleep(delay)
        # 2.5 s: right after a channel change a key-up can wait up to about 0.8 s for the slot (modem-sct.md 5)
        s.call(2.5, f"key-up {delay:.2f} s after coming back from the next channel")
        time.sleep(1.0)


def _long_call(s, rnd):
    _up_all_along(s, 75)
    for _ in range(2):
        s.call(25.0, "a 25 s call")
        s.set_ts(3 - s.ts)
        time.sleep(2.0)


def _boot(s, rnd):
    _up_all_along(s, 90)
    for settle in (0.0, 4.0):
        s.radio.link.reboot(0, s.radio.link.chip()["token"])
        s.radio.link.close()
        time.sleep(2.0)
        s.radio.reconnect(20.0)
        s.radio.wait_for(lambda c: c.get("state") not in (None, "tx"), timeout=15, what="the radio after the restart")
        s.radio.lowest_power()
        s.ts = int(s.radio.view(["dmr"])["dmr.ts"])        # the override is gone with the restart
        time.sleep(settle)
        s.call(2.0, f"keyed {settle:.0f} s after the restart")
        time.sleep(1.0)


def _wake_ts(s, rnd):
    # The repeater is down at each key-up and keys its outbound 0.6 s after it, as if it had heard the wake-up; a
    # beacon lasts its hang time, so it is down again well before the next (test_dmr_tx_split_repeater, WAKE_ANSWER_S)
    period, phase, answer = 14.0, 6.0, 0.6
    at = s.start(phase + 5 * period + 4, beacon=period, beacon_len=3.0, phase=phase)
    for k in range(5):
        due = at + phase + k * period - answer
        time.sleep(max(0.0, due - 1.0 - time.monotonic()))
        assert s.radio.view(["dmr"]).get("dmr.repeater_up") == "0", "the repeater is up before its answer"
        s.set_ts(3 - s.ts)
        time.sleep(max(0.0, due - time.monotonic()))
        # long enough that the wake-up's share of it (up to two attempts) leaves half the voice the check asks for
        s.call(2.5, "woke the repeater, timeslot changed 1 s before")


def _mixed_gaps(s, rnd):
    # No beacon comes (its first is after the run): the repeater keys only on the radio's wake-up, and a beacon length
    # is its hang time, so 3 s. Back-to-back calls, close ones at varied gaps and ones the repeater drops between, mixed
    gaps = [0.0] * 12 + [rnd.uniform(0.1, 4.0) for _ in range(12)] + [rnd.uniform(5.0, 9.0) for _ in range(12)]
    rnd.shuffle(gaps)
    s.start(sum(gaps) + 36 * 4.0 + 20, beacon=9000, beacon_len=3.0, phase=9000)
    for k, gap in enumerate(gaps):
        time.sleep(gap)
        s.call(2.5, f"{gap:.2f} s after the last call")
        s.calls[-1]["what"] += f", tx_error {s.radio.view(['dmr']).get('dmr.tx_error')}"
        if k % 3 == 2:
            s.set_ts(3 - s.ts)


def _quick_rekey(s, rnd):
    # No beacon: the first call of each pair wakes the repeater, the second is keyed as the first ends. The repeater
    # is still echoing the first; a radio deaf through its own over must listen for it, not wake it again (0.7 s)
    s.start(6 * 15 + 30, beacon=9000, beacon_len=3.0, phase=9000)
    woken = []
    for k in range(6):
        s.call(2.5, "first of a pair, woke the repeater")   # 2.5 s: room for the wake-up, as in wake_ts
        gap = (0.0, 0.05)[k % 2]
        time.sleep(gap)
        if s.call(1.5, f"keyed {gap:.2f} s after the first", share=0.8, watch=True):
            woken.append(k + 1)
            s.calls[-1]["what"] += ", woke the repeater"
        time.sleep(4.0)     # the repeater drops (3 s hang): every pair starts with a wake-up
    s.woken = woken         # judged with the calls


SCENARIOS = {"up_ts_changes": _up_ts_changes, "long_idle": _long_idle, "rekey": _rekey,
             "channel_change": _channel_change, "long_call": _long_call, "boot": _boot, "wake_ts": _wake_ts, "mixed_gaps": _mixed_gaps,
             "quick_rekey": _quick_rekey}


@pytest.mark.feature("dmr_voice")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.codeplug_write
# The boot scenario restarts the radio, so it needs --allow-reboot (marker reboot) like the other restarts
@pytest.mark.hil_channels("dmr", "watch")
@pytest.mark.parametrize("scenario", [pytest.param(k, marks=pytest.mark.reboot) if k == "boot" else k for k in SCENARIOS])
def test_dmr_repeater_slots(radio, sdr_bench, pytestconfig, backup_dir, scenario):
    _session(radio, sdr_bench, pytestconfig, backup_dir, SCENARIOS[scenario])


def burst_offsets_ms(inbound, outbound):
    """Each inbound burst's offset in ms from the nearest outbound burst 30 ms before it (records with `t`, the sync's
    time in s on one clock; None before the receiver's clock is anchored, left out). The outbound has a burst every
    30 ms while it is up, so an offset is within +-15 ms; one with no outbound burst within 5 ms (the outbound missed
    one) is left out."""
    out = sorted(r["t"] for r in outbound if r.get("t") is not None)
    offs = []
    for r in inbound:
        if r.get("t") is None:
            continue
        t = r["t"] - 0.030
        k = bisect.bisect_left(out, t)
        near = [out[j] for j in (k - 1, k) if 0 <= j < len(out)]
        if near:
            d = (t - min(near, key=lambda v: abs(v - t))) * 1e3
            if abs(d) < 5.0:
                offs.append(d)
    return offs


def _outbound_up(s, freqs):
    """The board's idle outbound keyed once for the whole call, the radio locked to it: returns (time.monotonic())
    a second before the outbound ends, for _call_len(). Skips where the bench can't run it."""
    for f in freqs:
        if not s.bench.can_watch(f):
            skip("bench", f"the bench board can't decode bursts on {f} MHz (outside its window)")
    if not s.bench.hears_while_keyed():
        skip("bench", "the bench board can't decode the radio while it keys the outbound: give a second board "
                      "(--bench-api-rx) or a full duplex one")
    seconds = s.bench.max_key_s(OUTBOUND_S)
    s.rpt, s.outbound = s.bench.outbound_start(s.freq, s.cc, seconds), True
    # From the start: outbound_start() returns once the board keyed, after any wait behind another session's job
    end = time.monotonic() + seconds - 1.0
    s.wait_up()
    _call_len(end, CALL_MIN_S)
    return end


def _call_len(end, want):
    """The call's length, up to want s and ending by end (_outbound_up()); taken again right before the call, as the
    set-up since then shortens it. Skips under CALL_MIN_S."""
    left = end - time.monotonic()
    if left < CALL_MIN_S:
        skip("bench", f"the outbound (the board's longest key-up) has {left:.1f} s left after the radio locked to it: "
                      f"under the {CALL_MIN_S:g} s call these tests need")
    return min(want, left)


@pytest.mark.feature("dmr_voice")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.sdr_rx
@pytest.mark.codeplug_write
def test_dmr_repeater_burst_offset(radio, sdr_bench, pytestconfig, backup_dir):
    def body(s, rnd):
        # The board's idle outbound is the reference (a half-duplex board runs no repeater), and the radio's bursts
        # are judged by the SDR alone
        end = _outbound_up(s, (s.split, s.freq))
        watch_s = _call_len(end, 8.0) + 6
        ins = s.bench.bursts_start(s.split, watch_s, cc=s.cc)
        outs = s.bench.bursts_start(s.freq, watch_s, cc=s.cc)
        call_s = _call_len(end, 8.0)
        s.call(call_s, "burst offset")
        inbound, in_done = s.bench.bursts_result(ins)
        outbound, out_done = s.bench.bursts_result(outs)
        print(f"inbound {len(inbound)} bursts ({in_done}), outbound {len(outbound)} ({out_done})")
        # A watch that lost bursts on the bench board (done.complete false: its front end, decoder or queue fell
        # behind, done.lost says where) can't judge the radio; a burst missing from a complete watch wasn't on the air
        lost = [f"{name} {d.get('lost')}" for name, d in (("inbound", in_done), ("outbound", out_done))
                if d.get("complete") is False]
        if lost:
            skip("bench", f"the bench board lost bursts: {'; '.join(lost)}")
        if not outbound:
            # The radio heard the outbound (wait_up), so the SDR bench missed it: no reference to time against
            skip("bench", f"the SDR bench decoded none of the repeater's outbound on {s.freq} MHz")
        offs = burst_offsets_ms(inbound, outbound)
        print(f"matched {len(offs)}")
        want = 0.375 * call_s * VOICE_PER_S
        assert len(offs) >= want, f"only {len(offs)} inbound bursts matched to the outbound ({call_s:.1f} s is about " \
                                  f"{call_s * VOICE_PER_S:.0f})"
        med = statistics.median(offs)
        print(f"inbound vs outbound + 30 ms: median {med:+.3f} ms, min {min(offs):+.3f}, max {max(offs):+.3f}")
        assert abs(med) <= OFFSET_MAX_MS, f"the inbound bursts are {med:+.3f} ms off the outbound's (+-{OFFSET_MAX_MS} ms)"
    _session(radio, sdr_bench, pytestconfig, backup_dir, body)


def _ambe_errors(b):
    """(AMBE data bits the bench corrected, frames past correction) in one voice burst's fec record."""
    f = b.get("fec") or {}
    c, bad = f.get("ambe_corrected") or 0, f.get("ambe_bad") or 0
    return (sum(c) if isinstance(c, list) else c), (sum(bad) if isinstance(bad, list) else bad)


@pytest.mark.feature("dmr_voice")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.sdr_rx
@pytest.mark.codeplug_write
def test_dmr_repeater_inbound_fec(radio, sdr_bench, pytestconfig, backup_dir):
    def body(s, rnd):
        # The outbound is up all along, so a radio that listens between its bursts (tx_listen_split) does so for the
        # whole call: what it sends must be as clean as on a simplex channel
        end = _outbound_up(s, (s.split,))
        _, before = radio.counters()
        ins = s.bench.bursts_start(s.split, _call_len(end, 6.0) + 6, cc=s.cc)
        call_s = _call_len(end, 6.0)
        s.call(call_s, "inbound FEC")
        inbound, done = s.bench.bursts_result(ins)
        _, after = radio.counters()
        if done.get("complete") is False:
            skip("bench", f"the bench board lost bursts: {done.get('lost')}")
        voice = [b for b in inbound if str(b.get("kind", "")).startswith("VOICE_")]
        errs = [_ambe_errors(b) for b in voice]
        bits = AMBE_BITS_PER_BURST * len(voice)
        corrected, bad = sum(e[0] for e in errs), sum(e[1] for e in errs)
        rate = corrected / bits if bits else 0.0
        by_kind = collections.defaultdict(int)
        for b, e in zip(voice, errs):
            by_kind[b["kind"][-1]] += e[0]
        cfo = sorted(b["cfo_hz"] for b in voice if "cfo_hz" in b)
        listened = after.get("call.rx_in_tx", 0) - before.get("call.rx_in_tx", 0)
        print(f"{len(voice)} voice bursts on {s.split} MHz: {corrected} AMBE bits corrected ({rate:.2%}), {bad} frames "
              f"past correction; by burst A-F {dict(sorted(by_kind.items()))}; carrier offset median "
              f"{statistics.median(cfo) if cfo else 0:+.0f} Hz, {cfo[0] if cfo else 0:+.0f} to "
              f"{cfo[-1] if cfo else 0:+.0f}; call.rx_in_tx +{listened} (bursts heard while sending)")
        print(f"per burst: {[e[0] for e in errs]}")
        assert len(voice) >= 0.6 * call_s * VOICE_PER_S, \
            f"only {len(voice)} voice bursts from us on {s.split} MHz ({call_s:.1f} s is about {call_s * VOICE_PER_S:.0f})"
        assert rate <= INBOUND_FEC_MAX and bad == 0, \
            f"{rate:.2%} of the AMBE bits corrected and {bad} frames past correction through the repeater (at most " \
            f"{INBOUND_FEC_MAX:.2%}, none past correction)"
    _session(radio, sdr_bench, pytestconfig, backup_dir, body)

