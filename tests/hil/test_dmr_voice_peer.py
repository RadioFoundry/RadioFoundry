# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""DMR voice between two RadioFoundry radios, with no bench: the --peer-port radio and the --radio-port radio on the
same DMR channel at --dmr-freq, each keying TX_S of the voice test signal at its lowest power while the other
decodes. A second radio with an HR_C6000 or HR_C7000 is a receiver the bench doesn't have to be, so an owner of two
radios can check voice both ways on a new board before it ever sees the bench (docs/testing/mduv380-bringup.md 7
and 8).

The receiver must play one call (call.rx_calls_played), take nearly every burst (the sender's call.tx_calls and
voice.tx_frames say how many), lose none, decode audio that peaks as speech does (voice.rx_peak) and not repeat a
frame (voice.rx_repeats): the same bar as test_dmr_audio_smoke's bench call, judged against what the sender's
encoder made rather than a file. How the call ended is printed, not judged: a terminator burst missed at the end
closes the call by time-out, as it would on the air. The channels on both radios must agree on color code, slot and talk target, or the
receiver drops the call before the voice layer sees it (dmr-voice.md 3): the test skips (state) when they don't,
naming both.

Both radios keep their channel, power and zone: the radio fixture restores the radio under test, the test restores
the peer from its snapshot."""
import time

import pytest

from hil_config import rig
from rfoundry_hil import Radio, counter_deltas, skip
from test_dmr_audio_smoke import TX_S, check_played, dmr_channel, find_dmr_channel

LOST_MAX = 2            # bursts lost in TX_S at a meter: an antenna-to-antenna pair loses none
IN_MIN = 0.85           # share of the sender's frames that must reach the receiver's voice layer

RX_KEYS = ["voice.rx_in", "voice.rx_frames", "voice.rx_repeats", "voice.rx_bit_errors", "voice.rx_bad",
           "voice.rx_lost", "call.rx_calls", "call.rx_calls_played", "call.rx_voice_bursts", "call.rx_lost_frames",
           "call.rx_end_term"]
TX_KEYS = ["voice.tx_frames", "voice.tx_repeats", "call.tx_calls"]


def _peer(pytestconfig):
    port = pytestconfig.getoption("--peer-port")
    if not port:
        skip("opt_in", "needs a second RadioFoundry radio (--peer-port)")
    return Radio(port)


def _channel_facts(r):
    d, c = r.view(["dmr"]), r.view(["channel"])
    return {"cc": c.get("ch.color_code"), "ts": c.get("ch.timeslot"), "target": d.get("dmr.target_id"),
            "private": d.get("dmr.target_private")}


def _pair(radio, peer, pytestconfig):
    """Both radios on the DMR channel at --dmr-freq, at their lowest power; (freq, the shared channel facts)."""
    freq, _, _, _, own = dmr_channel(radio, pytestconfig)
    if own == 0:
        pytest.fail("the radio has no DMR ID (dmr.own_id=0): it can't transmit DMR")
    if "DMR" not in peer.features():
        skip("state", "the peer's firmware is built without DMR")
    if peer.view(["dmr"]).get("dmr.codec") != "1":
        skip("state", "the peer has no vocoder merged (dmr.codec=0): it can neither send nor play voice")
    if int(peer.view(["dmr"]).get("dmr.own_id", 0)) == 0:
        skip("state", "the peer has no DMR ID (dmr.own_id=0)")
    peer.go_home()
    find_dmr_channel(peer, round(freq * 1e6))
    a, b = _channel_facts(radio), _channel_facts(peer)
    if a != b:
        skip("state", f"the two channels on {freq} MHz differ: radio {a}, peer {b}; the receiver would drop the "
                      "call. Program both with the same color code, slot and talk target")
    radio.lowest_power()
    peer.lowest_power()
    return freq, a


def _over(sender, receiver, what):
    """sender keys TX_S of the test signal; the receiver's counter deltas, its dmr_stats view and the sender's deltas."""
    receiver.reset_counters()
    sender.reset_counters()
    _, rx_before = receiver.counters()
    _, tx_before = sender.counters()
    try:
        sender.link.voice_test(True)
        assert sender.view(["dmr"]).get("voice.tx_test") == "1", f"{what}: the voice test signal didn't turn on"
        sender.ptt_for(TX_S)
        sender.wait_for(lambda v: v.get("state") != "tx", timeout=3, what=f"{what}: TX ended")
    finally:
        sender.link.voice_test(False)
    time.sleep(2.0)                      # the receiver's playback drains (the queue holds 160 ms)
    _, rx_after = receiver.counters()
    _, tx_after = sender.counters()
    d = counter_deltas(rx_before, rx_after, RX_KEYS)
    tx = counter_deltas(tx_before, tx_after, TX_KEYS)
    stats = receiver.view(["dmr_stats"])
    print(f"{what}: sent {tx}, received {d}, rx_peak {stats.get('voice.rx_peak')}")
    assert tx["call.tx_calls"] == 1, f"{what}: the sender didn't make one TX call: {tx}"
    assert tx["voice.tx_frames"] >= 30 * TX_S, f"{what}: the sender's encoder made {tx['voice.tx_frames']} frames"
    return d, stats, tx


def _judge(d, stats, tx, what):
    bad = check_played(d, stats, tx["voice.tx_frames"], tx["voice.tx_repeats"] + 2 + tx["voice.tx_frames"] // 50,
                       what, min_in=IN_MIN)
    if d["call.rx_calls"] != 1:
        bad.append(f"{what}: {d['call.rx_calls']} calls received, not 1")
    if d["call.rx_lost_frames"] > LOST_MAX:
        bad.append(f"{what}: {d['call.rx_lost_frames']} bursts lost of {d['call.rx_voice_bursts']} (at most "
                   f"{LOST_MAX} at a meter)")
    assert not bad, "\n".join(bad)


@pytest.mark.feature("dmr_voice")
@pytest.mark.second_radio
@pytest.mark.rf
def test_peer_call_is_played(radio, pytestconfig):
    """The --peer-port radio keys TX_S of the test signal; the radio under test plays the call: receive."""
    peer = _peer(pytestconfig)
    snap = peer.snapshot()
    try:
        _, facts = _pair(radio, peer, pytestconfig)
        d, stats, tx = _over(peer, radio, f"peer -> radio on cc {facts['cc']} ts {facts['ts']}")
        _judge(d, stats, tx, "peer -> radio")
    finally:
        peer.restore(snap)
        peer.close()


@pytest.mark.feature("dmr_voice")
@pytest.mark.second_radio
@pytest.mark.rf
@pytest.mark.radio_tx
def test_own_call_reaches_peer(radio, pytestconfig):
    """The radio under test keys TX_S of the test signal; the --peer-port radio plays the call: transmit, judged by
    another radio's receiver."""
    peer = _peer(pytestconfig)
    snap = peer.snapshot()
    try:
        _, facts = _pair(radio, peer, pytestconfig)
        d, stats, tx = _over(radio, peer, f"radio -> peer on cc {facts['cc']} ts {facts['ts']}")
        _judge(d, stats, tx, "radio -> peer")
    finally:
        peer.restore(snap)
        peer.close()
