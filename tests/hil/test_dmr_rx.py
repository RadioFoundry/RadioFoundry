# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""DMR receive from the SDR bench's transmitter (opt-in RF: --allow-rf --allow-service-stop). The bench sends two group
calls of 10
superframes each (8 voice LC headers, 60 voice bursts and 3 terminators per call) on the DMR test channel; the radio's
counters must show exactly that.

Tolerances (documented in README.md): voice bursts 120 - 0 / + 0, headers 14..16 (the first header of a call can
fall in the receiver's acquisition), terminators 5..6, CRC errors 0, two calls seen by the call stack. Without modem.*
counters (a baseband that plays the voice, or a build without the board's diagnostics lines, CONFIG_DIAG off), the call
stack's voice bursts are counted instead, 120 with none lost."""
import time

import pytest

from rfoundry_hil import counter_deltas, skip

CALLS, SUPERFRAMES, HEADERS, TERMINATORS = 2, 10, 8, 3
# Voice bursts test_dmr_rx_bs_direct lets the air lose (5 %); the slot bug it guards dropped about 90 %
AIR_LOSS_MAX = 6


@pytest.mark.feature("dmr_voice")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
def test_dmr_rx_counters(radio, sdr_bench, pytestconfig):
    if "DMR" not in radio.features():
        skip("not_built", "built without DMR")
    freq, cc, tg = (pytestconfig.getoption(o) for o in ("--dmr-freq", "--dmr-cc", "--dmr-tg"))
    radio.go_home()
    radio.find_channel(round(freq * 1e6), "dmr")
    cc, tg, private = radio.dmr_call_target(cc, tg)
    time.sleep(1.0)                      # the call stack settles on the channel
    radio.reset_counters()
    _, before = radio.counters()
    with sdr_bench.lease():
        recs = sdr_bench.voice_call(freq, cc, tg, private=private, superframes=SUPERFRAMES, calls=CALLS, headers=HEADERS,
                               terminators=TERMINATORS, gap_ms=500)
    time.sleep(1.5)                      # the last call times out / ends in the radio
    _, after = radio.counters()
    d = counter_deltas(before, after, ["modem.voice", "modem.headers", "modem.terminators", "modem.crc",
                                       "call.rx_calls", "call.rx_dup_dropped", "call.rx_voice_bursts",
                                       "call.rx_lost_frames",
                                       # a call counted twice: joined again by late entry after a gap, or another
                                       # station's call on the channel
                                       "call.rx_late_entries", "call.rx_calls_played"])
    print("bench:", recs[-1:] if recs else "no JSON", "radio deltas:", d)
    if "modem.voice" in after:
        assert d["modem.voice"] == CALLS * SUPERFRAMES * 6, d
        assert CALLS * HEADERS - 2 <= d["modem.headers"] <= CALLS * HEADERS, d
        assert CALLS * TERMINATORS - 1 <= d["modem.terminators"] <= CALLS * TERMINATORS, d
        assert d["modem.crc"] == 0, d
    else:   # no modem counters (a baseband that plays the voice, or no board diagnostics lines): the call stack's count
        assert d["call.rx_voice_bursts"] == CALLS * SUPERFRAMES * 6 and d["call.rx_lost_frames"] == 0, d
    assert d["call.rx_calls"] == CALLS, d


@pytest.mark.feature("dmr_voice")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
def test_dmr_rx_bs_direct(radio, sdr_bench, pytestconfig):
    """Direct mode calls framed with BS sync, one burst every 60 ms and no CACH between them, as a simplex hotspot may
    send (issue 910). The receiver must not number the bursts' slot from the missing CACH: a slot number that changed
    mid-call dropped the rest of the call as the other slot's. One call each, no burst dropped as the other slot's
    and nearly every voice burst played: a few may be lost on the air (rx_lost_frames), as on any bench call."""
    if "DMR" not in radio.features():
        skip("not_built", "built without DMR")
    freq, cc, tg = (pytestconfig.getoption(o) for o in ("--dmr-freq", "--dmr-cc", "--dmr-tg"))
    radio.go_home()
    radio.find_channel(round(freq * 1e6), "dmr")
    cc, tg, private = radio.dmr_call_target(cc, tg)
    time.sleep(1.0)
    _, before = radio.counters()
    with sdr_bench.lease():
        sdr_bench.voice_call(freq, cc, tg, private=private, superframes=SUPERFRAMES, calls=CALLS, headers=3, terminators=TERMINATORS,
                             gap_ms=500, family="bs")
    time.sleep(1.5)
    _, after = radio.counters()
    d = counter_deltas(before, after, ["call.rx_calls", "call.rx_voice_bursts", "call.rx_lost_frames",
                                       "call.rx_late_entries", "call.rx_ts_dropped"])
    print("radio deltas:", d)
    assert d["call.rx_ts_dropped"] == 0, d
    assert d["call.rx_calls"] == CALLS and d["call.rx_late_entries"] == 0, d
    want = CALLS * SUPERFRAMES * 6
    assert d["call.rx_voice_bursts"] >= want - AIR_LOSS_MAX, d


# Each sender after the other kind: a portable (MS sync, keyed for each burst, a call's first header at the carrier
# edge), a hotspot (BS sync after a steady key-up), and a portable's late entry. (family, lead ms, late)
SENDERS = [("ms", 0, None), ("bs", 550, None), ("ms", 0, None), ("bs", 550, None), ("ms", 0, 7), ("bs", 550, None)]
SENDER_SUPERFRAMES = 5


def late_entry_bursts(late, superframes):
    """Voice bursts a late entry can play, counted from the E burst that completes its first embedded LC (B-E of one
    superframe), as the soak counts them"""
    m = 0
    while 6 * m + 1 < late:
        m += 1
    return max(0, 6 * superframes - (6 * m + 4))


@pytest.mark.feature("dmr_voice")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
def test_dmr_rx_sender_change(radio, sdr_bench, pytestconfig):
    """Calls from senders that alternate sync family and key-up shape, each after the other kind's call (a receiver
    that hears one sync family at a time has to find each call's family in time, modem-hrc6000.md 5.3): every call
    seen once, with nearly all of its voice bursts from its start (a late entry: from its first full embedded LC,
    less one superframe)"""
    if "DMR" not in radio.features():
        skip("not_built", "built without DMR")
    freq, cc, tg = (pytestconfig.getoption(o) for o in ("--dmr-freq", "--dmr-cc", "--dmr-tg"))
    radio.go_home()
    radio.find_channel(round(freq * 1e6), "dmr")
    cc, tg, private = radio.dmr_call_target(cc, tg)
    time.sleep(1.0)
    keys = ["call.rx_calls", "call.rx_voice_bursts", "call.rx_late_entries"]
    short = []
    with sdr_bench.lease():
        for i, (family, lead, late) in enumerate(SENDERS):
            _, before = radio.counters()
            sdr_bench.voice_call(freq, cc, tg, private=private, superframes=SENDER_SUPERFRAMES, headers=3, family=family, late=late,
                                 lead_ms=lead, src=3100100 + i)
            time.sleep(1.5)
            _, after = radio.counters()
            d = counter_deltas(before, after, keys)
            # A late entry may also lose a superframe to the receiver's restart (gotchas.md 1.15)
            want = late_entry_bursts(late, SENDER_SUPERFRAMES) - 6 if late else 6 * SENDER_SUPERFRAMES
            print(f"call {i} {family} lead {lead} late {late}: want {want}", d)
            if d["call.rx_calls"] != 1 or d["call.rx_voice_bursts"] < want - AIR_LOSS_MAX:
                short.append((i, family, lead, late, want, d))
    assert not short, short
