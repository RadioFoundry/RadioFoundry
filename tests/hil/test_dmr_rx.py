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
import threading
from concurrent.futures import ThreadPoolExecutor

import pytest

import dmr_burst as B
from hil_config import rig
from rfoundry_hil import board_hil, board_id, counter_deltas, skip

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
    freq = rig(pytestconfig, "dmr-freq")
    radio.go_home()
    cc, tg, private = radio.dmr_vfo(round(freq * 1e6))
    radio.reset_counters()
    _, before = radio.counters()
    with sdr_bench.lease():
        recs = sdr_bench.voice_call(freq, cc, tg, private=private, superframes=SUPERFRAMES, calls=CALLS, headers=HEADERS,
                               terminators=TERMINATORS, gap_ms=500)
    keys = ["modem.voice", "modem.headers", "modem.terminators", "modem.crc", "call.rx_calls", "call.rx_dup_dropped",
            "call.rx_voice_bursts", "call.rx_lost_frames",
            # a call counted twice: joined again by late entry after a gap, or another station's call on the channel
            "call.rx_late_entries", "call.rx_calls_played"]
    after = radio.dmr_call_ended(keys)   # the last call times out / ends in the radio
    d = counter_deltas(before, after, keys)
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
    freq = rig(pytestconfig, "dmr-freq")
    radio.go_home()
    cc, tg, private = radio.dmr_vfo(round(freq * 1e6))
    _, before = radio.counters()
    with sdr_bench.lease():
        sdr_bench.voice_call(freq, cc, tg, private=private, superframes=SUPERFRAMES, calls=CALLS, headers=3, terminators=TERMINATORS,
                             gap_ms=500, family="bs")
    keys = ["call.rx_calls", "call.rx_voice_bursts", "call.rx_lost_frames", "call.rx_late_entries",
            "call.rx_ts_dropped"]
    after = radio.dmr_call_ended(keys)
    d = counter_deltas(before, after, keys)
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
    freq = rig(pytestconfig, "dmr-freq")
    radio.go_home()
    cc, tg, private = radio.dmr_vfo(round(freq * 1e6))
    keys = ["call.rx_calls", "call.rx_voice_bursts", "call.rx_late_entries"]
    short = []
    with sdr_bench.lease():
        for i, (family, lead, late) in enumerate(SENDERS):
            _, before = radio.counters()
            sdr_bench.voice_call(freq, cc, tg, private=private, superframes=SENDER_SUPERFRAMES, headers=3, family=family, late=late,
                                 lead_ms=lead, src=3100100 + i)
            after = radio.dmr_call_ended(keys)
            d = counter_deltas(before, after, keys)
            # A late entry may also lose a superframe to the receiver's restart (gotchas.md 1.15)
            want = late_entry_bursts(late, SENDER_SUPERFRAMES) - 6 if late else 6 * SENDER_SUPERFRAMES
            print(f"call {i} {family} lead {lead} late {late}: want {want}", d)
            if d["call.rx_calls"] != 1 or d["call.rx_voice_bursts"] < want - AIR_LOSS_MAX:
                short.append((i, family, lead, late, want, d))
    assert not short, short


BAD_LC_SUPERFRAMES = 6
BAD_LC_SRC = 3100200


def _check_group_return(samples, tg, other, src):
    # A fade followed by a fresh late entry can play the first group again even with the bug.
    # A real group change within a call leaves all four counters alone.
    start, middle = None, None
    for v in samples:
        call = (v["call.rx_calls"], v["call.rx_calls_resumed"], v["call.rx_end_sync"], v["call.rx_end_fade"])
        if start is not None and call != start:
            skip("inconclusive", "reception broke before a continuous return to the original group could be measured")
        if v.get("call.src") != str(src) or v.get("call.group") != "1":
            continue
        state, dst = v.get("dmr.state"), v.get("call.dst")
        if state == "rx" and dst == str(tg):
            if start is None and v.get("call.late_entry") == "0":
                start = call
            elif middle is not None and int(v["call.rx_voice_bursts"]) >= middle + 18:
                return
        elif start is not None and middle is None and state == "rx_other" and dst == str(other):
            middle = int(v["call.rx_voice_bursts"])
    if middle is None:
        skip("inconclusive", "did not observe the header group playing followed by the intervening group filtered")
    pytest.fail("the original group did not resume for at least three superframes")


@pytest.mark.feature("dmr_voice")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
def test_dmr_rx_group_return(radio, sdr_bench, pytestconfig):
    """One direct call returns to the header group after two superframes with a different embedded group."""
    if "DMR" not in radio.features():
        skip("not_built", "built without DMR")
    freq = rig(pytestconfig, "dmr-freq")
    radio.go_home()
    cc, tg, private = radio.dmr_vfo(round(freq * 1e6))
    setup = radio.view(["dmr", "dmr_call", "dmr_stats"])
    if setup.get("dmr.hear_all") != "0" or setup.get("dmr.hear_all_latch") != "0":
        skip("state", "group return needs digital monitor off")
    if private or not 0 < tg < 0xFFFFFF:
        skip("state", "group return needs an ordinary group talk target")
    counters = ("call.rx_calls", "call.rx_calls_resumed", "call.rx_end_sync", "call.rx_end_fade", "call.rx_voice_bursts")
    if any(key not in setup for key in counters):
        skip("not_built", "group return needs call and voice burst counters")
    src = 3100244
    other = tg + 1 if tg < 0xFFFFFE else 1
    a, b = B.voice_lc(tg, src), B.voice_lc(other, src)
    bursts = [B.burst(B.full_lc(a, B.DT_VOICE_HEADER), B.DT_VOICE_HEADER, cc)] * HEADERS
    bursts += B.voice_bursts(a, cc, 3) + B.voice_bursts(b, cc, 2) + B.voice_bursts(a, cc, 6)
    bursts += [B.burst(B.full_lc(a, B.DT_TERMINATOR), B.DT_TERMINATOR, cc)] * TERMINATORS
    stopped = threading.Event()
    samples = []

    def capture():
        for _ in range(160):
            if stopped.wait(0.08):
                break
            samples.append(radio.view(["dmr", "dmr_call", "dmr_stats"]))

    radio.dmr_call_ended()
    with sdr_bench.lease(), ThreadPoolExecutor(max_workers=1) as pool:
        recording = pool.submit(capture)
        try:
            sdr_bench.dmr_bursts(freq, cc, bursts)
        finally:
            stopped.set()
            recording.result()
    radio.dmr_call_ended()
    _check_group_return(samples, tg, other, src)


@pytest.mark.hil_channels("dmr", "dmr_bad_crc")
@pytest.mark.feature("dmr_voice")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
def test_dmr_rx_bad_embedded_lc(radio, sdr_bench, pytestconfig):
    """A call joined late (no header) whose every embedded LC fails its checksum, as from a sender that computes it
    differently (dmr-voice.md 1): a channel with Accept invalid CRC opens the call once the same LC came twice
    (call.rx_lc_taken) and plays the rest (never on a radio whose DMR chip can't join it: board.toml [hil.limits]
    dmr_bad_lc_joins); a channel without it never opens, nor as the last caller. The same call
    with a good checksum first, on the plain channel, checks the bursts the test builds (tools/bench/dmr_burst.py);
    its sender again last is the same talker after LCs a chip may not keep."""
    if "DMR" not in radio.features():
        skip("not_built", "built without DMR")
    freq = rig(pytestconfig, "dmr-freq")
    keys = ["call.rx_calls", "call.rx_late_entries", "call.rx_voice_bursts", "call.rx_lc_taken"]
    got = {}
    with sdr_bench.lease():
        # Each failed call its own sender, so a call opened on the last call's LC shows in call.src. The last call is
        # the first's sender again, after LCs a chip may not keep (modem-hrc6000.md): the same talker
        for name, key, good, src in (("good LC", "dmr", True, BAD_LC_SRC), ("plain", "dmr", False, BAD_LC_SRC + 1),
                                     ("accept", "dmr_bad_crc", False, BAD_LC_SRC + 2),
                                     ("same talker", "dmr", True, BAD_LC_SRC)):
            radio.hil_channel(key)
            cc, dst, private = radio.dmr_call_target()
            lc = B.voice_lc(dst, src, group=not private)
            cs = None if good else (sum(lc) % 31) ^ 1
            _, before = radio.counters()
            sdr_bench.dmr_bursts(freq, cc, B.voice_bursts(lc, cc, BAD_LC_SUPERFRAMES, cs))
            got[name] = d = counter_deltas(before, radio.dmr_call_ended(keys), keys)
            d["src"] = int(radio.view().get("call.src", 0))
            d["sent"] = src
            print(name, d)
    # Opened at the second superframe's E (the first full LC), or its F with a failed checksum (the second sighting)
    want = 6 * (BAD_LC_SUPERFRAMES - 2) - AIR_LOSS_MAX
    ok = got["good LC"]
    assert ok["call.rx_calls"] == 1 and ok["call.rx_voice_bursts"] >= want and ok["call.rx_lc_taken"] == 0, got
    assert ok["src"] == ok["sent"], got
    same = got["same talker"]
    assert same["call.rx_calls"] == 1 and same["call.rx_voice_bursts"] >= want and same["src"] == same["sent"], got
    assert got["plain"]["call.rx_calls"] == 0 and got["plain"]["call.rx_lc_taken"] == 0, got
    a = got["accept"]
    limits = board_hil(board_id(radio.version().get("board"))).get("limits", {})
    if limits.get("dmr_bad_lc_joins", {}).get("value") == 0:
        print("no late join:", limits["dmr_bad_lc_joins"]["reason"])
        assert a["call.rx_calls"] == 0 and a["call.rx_lc_taken"] == 0, got
        return
    assert a["call.rx_calls"] == 1 and a["call.rx_lc_taken"] >= 1 and a["call.rx_voice_bursts"] >= want, got
    assert a["src"] == a["sent"], got
