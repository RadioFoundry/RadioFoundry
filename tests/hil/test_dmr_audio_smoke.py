# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""DMR audio smoke: real audio both ways, on every radio with DMR, every bench pass (opt-in RF: --allow-rf; README.md "Default
bench pass"). The speech is tests/data/voice/test_transmission.ambe, or the --ambe FILE / $RFOUNDRY_HIL_AMBE given.

Frame counters can't see audio. A modem that hands over the same stale voice bytes every burst (the HR_C7000
voice-access flag on the wrong slot: the DM-1801 Pro played every call silent, 2026-10-22) or a stuck encoder passes
every frame, lost and duplicate count. These tests look at the audio itself.

Skips and failures. Only a missing radio or SDR bench, or a run without --allow-rf, skips (with a reason that starts
"DMR AUDIO NOT CHECKED"), and so do a firmware built without DMR and a modem that plays the voice itself
(dmr.modem_voice=1: no frame reaches the voice layer; test_dmr_voice counts its bursts), except the deviation, wide
offset and strong signal tests, which judge such a radio by its voice bursts (below). Once the radio, its DMR and
the bench are there, anything else that keeps the check from running fails: a speech file that isn't 9-byte frames,
no vocoder merged (dmr.codec=0), firmware without the view keys or the test signal. The deviation and wide offset
tests also skip on a bench board that can't do what they need (below). The radio listens in the DMR VFO on --dmr-freq
(Radio.dmr_vfo), its color code and talk target set to the ones the bench calls, so no codeplug channel is needed.

test_dmr_audio_rx: the bench sends the speech recording as one call. Pass: the call is played (call.rx_calls_played
+1), at least 90 % of the frames sent reach the voice layer (voice.rx_in; the recording padded to whole superframes;
counting every frame is test_dmr_voice's job), the decoded audio peaks at PEAK_MIN or more (voice.rx_peak), the frames are the recording's and not one frame repeated
(voice.rx_repeats at most the recording's own repeats plus the padding plus 2 % of the frames), and the FEC corrected
at most 2 bits a frame on average (the stale RAM signature is exactly 3 a frame).

test_dmr_audio_rx_offset: the same call with the bench carrier OFFSET_HZ below and above the channel, one call each,
and the same pass criteria. A receiver whose DMR decoding falls off on one side of its channel fails here (the UV380
family's receive gain and offset, docs/spec/hardware-dm1701.md 5.5 and 5.13).

test_dmr_audio_rx_deviation: the same call from a transmitter DEV_LOW and DEV_HIGH of the standard's deviation, near
the receiver's sensitivity (the bench level set so the radio reads about RSSI_DBM; deviation is a level at the
demodulator's output, and near sensitivity a receiver has no level to spare). Pass: at least 95 % of the frames reach the
voice layer and the FEC corrects at most BITS_DEV a frame, both ways. The window between the two is narrow: a receive
audio gain 1 dB high corrects a bit or more a frame from a transmitter that over-deviates, 1-2 dB low loses sync to one
that under-deviates (docs/spec/dmr-voice.md, "Receive level"). Skips when the bench can't scale its deviation (info
feature dev_scale) or bring its level near RSSI_DBM at the radio.

test_dmr_audio_rx_strong: the same call with the bench level set so the radio reads about each of STRONG_DBM, as
from a nearby simplex radio. A simplex transmitter keys one 30 ms burst every 60 ms, and the receiver's AGC sees the
carrier come and go with each: an AGC that settles too slowly overloads the first symbols of every burst and costs a
bit or more a frame however strong the signal (a repeater's continuous carrier hides it). Pass: at least 95 % of the
frames and at most BITS_STRONG corrected a frame at every level. A level the bench can't bring the radio near is left
out, and the test skips when none is reached (a bench coupled too loosely for strong signals).

test_dmr_audio_rx_strong_peer: a second radio (--strong-peer-port) a few meters away sends the voice test signal as one
PEER_S call at its lowest power, the call the radio plays, as from a nearby simplex radio. An SDR bench seldom reaches
such levels at the radio. A receiver whose gain or frequency control runs off on the bursts plays the first second, then
its signal strength falls by tens of dB and the call is lost. Pass: the radio reads PEER_STRONG_DBM or more in the call
(else it fails: move the peer closer), plays the call with at least 95 % of the frames sent decoded without error and
its audio peak at least PEAK_MIN (a radio whose modem plays the voice: 95 % of the voice bursts), and the signal
strength in the call's second half stays within PEER_FALL_DB of its first second. Opt-in: skips without
--strong-peer-port, or when the peer's TX inhibit is on or it can't send the voice test signal.

test_dmr_audio_rx_offset_wide: the same call with the bench carrier OFFSET_WIDE_HZ below and above the channel at
RSSI_DBM, as from a handheld or repeater that far off frequency, and the pass criteria of test_dmr_audio_rx. They are
loose on purpose: a receiver whose window is centered on its channel has room to spare there, and one tuned off center
by a fixed offset, or with a receive gain that clips, loses the call on one side (docs/spec/dmr-voice.md, "Receive
level"). When the bench can't bring its level near RSSI_DBM, it runs at the bench's own level and warns: a receive
gain that clips loses the carrier at any level.

On a radio whose modem plays the voice itself (dmr.modem_voice=1) the deviation, wide offset and strong signal tests
count the call's voice bursts instead (no frame, bit count or audio reaches the host side): the call heard, and at least the share of
the frames sent above (95 % or 90 %) in bursts of three, at most EXTRA_BURSTS more than were sent (the driver paces
the bursts by time to the terminator, which near sensitivity can come a burst or two late; a missed one adds dozens).

test_dmr_audio_tx (marker radio_tx): the radio keys TX_S seconds at its lowest power with the voice layer's test
signal in place of the mic (RADIO op 33: a tone whose pitch changes every frame), the bench modem records the call.
Pass: the bench heard a call from the radio's ID with at least 30 frames a second of PTT, at most 15 % of them the
AMBE silence frame and at most 10 % equal to the frame before, at least a tenth of them distinct (the test signal
repeats its cycle); the radio's encoder made as many frames with at most 10 % repeats. Then the bench plays the recorded call back to the radio as in
test_dmr_audio_rx: the radio's own decoder must find audio in what it sent (rx_peak at least PEAK_MIN). The mic level
the board delivered during the over (voice.tx_mic_peak) is printed: with a speaker-mic cable that cuts the mic it is
0, and that alone doesn't fail. The test signal is turned off in a finally block (it is RAM only).
"""
import contextlib
import os
import time
import warnings

import pytest

from rfoundry_hil import DebugLinkError, counter_deltas, skip, speech_file
from hil_config import rig

PRIME = 3                   # AMBE_VOICE_PRIME in core/dmr/ambe/ambeVoice.h
PEAK_MIN = 1000             # decoded speech peaks at thousands; the stale voice RAM gave 6
BIT_ERRORS_PER_FRAME = 2.0  # stale voice RAM: exactly 3 a frame; the DM-1801 Pro on the bench: about 1
TX_S = 3.0
OFFSET_HZ = 500             # bench carrier offset: a small share of the 12.5 kHz channel
OFFSET_WIDE_HZ = 2500       # a transmitter well off frequency (the bench's limit): inside a centered receive window
# Pass limits leave room for receivers less good than the best measured. For reference, a good one near sensitivity:
# - at OFFSET_WIDE_HZ: every frame and 0.25-0.5 corrected bits a frame both ways (DM-1701); a receiver tuned 875 Hz
#   off center lost the call on one side, and full AF gain lost frames from about 2 kHz;
# - at DEV_LOW / DEV_HIGH: every frame and 0.05-0.6 bits a frame (DM-1701); 1 dB too much AF gain gives 1.1-1.5 at
#   DEV_HIGH, 2 dB too little loses frames at DEV_LOW.
DEV_LOW, DEV_HIGH = 0.85, 1.15  # transmitters 15 % under and over the standard's deviation
RSSI_DBM = -100             # the level the deviation and wide offset tests aim for: some 20 dB over the sensitivity of a DMR radio
BITS_DEV = 0.8              # FEC corrections a frame near sensitivity: 0.6 or less inside the window, 1-1.5 past its edge
STRONG_DBM = (-75, -55)     # strong simplex signals at the radio
PEER_STRONG_DBM = -40       # the peer test's level at the radio: a radio a few meters away at its lowest power
PEER_S = 8.0                # the peer's call
PEER_FALL_DB = 12           # the signal strength's fall in a steady call, first second to second half, at most
BITS_STRONG = 0.2           # a settled AGC: 0.01 or less a frame; a slow one 1-1.5 (DM-1701)
EXTRA_BURSTS = 3            # modem-voice radios: bursts counted past those sent (80 of 78 seen at -2500 Hz, -103 dBm)
STATS_KEYS = ("voice.rx_peak", "voice.rx_repeats", "voice.tx_repeats", "voice.tx_mic_peak", "voice.tx_test")

pytestmark = [pytest.mark.audio_smoke]


def frame_repeats(frames):
    """Frames equal to the one before."""
    return sum(1 for a, b in zip(frames, frames[1:]) if a == b)


def read_frames(path):
    data = open(path, "rb").read()
    return [data[i:i + 9] for i in range(0, len(data) - len(data) % 9, 9)]


def dmr_channel(radio, pytestconfig, modem_ok=False):
    """Put the radio in the DMR VFO at --dmr-freq and work out the call that reaches its speaker. Returns
    (freq, cc, dst, private, own_id). Fails (not skips) when the radio has DMR but can't play a call. modem_ok: a
    radio whose modem plays the voice itself goes on (the test counts its bursts) instead of skipping."""
    if "DMR" not in radio.features():
        skip("not_built", "DMR AUDIO NOT CHECKED: firmware built without DMR")
    freq = rig(pytestconfig, "dmr-freq")
    radio.go_home()
    cc, dst, private = radio.dmr_vfo(round(freq * 1e6), note="DMR AUDIO NOT CHECKED: ")
    d = radio.view(["dmr"])
    modem = d.get("dmr.modem_voice") == "1"
    if modem and not modem_ok:
        skip("no_hw", "DMR AUDIO NOT CHECKED: the modem plays the voice itself (dmr.modem_voice=1, "
                      "docs/spec/modem-sct.md 7): no frame reaches the voice layer to check")
    if not modem and d.get("dmr.codec") != "1":
        pytest.fail("no vocoder merged in this firmware (dmr.codec=0): DMR voice plays and sends nothing. Merge the "
                    "radio's codec (docs/user) before the bench pass")
    stats = radio.view(["dmr", "dmr_stats"])
    missing = [k for k in STATS_KEYS if k not in stats]
    if missing and not modem:
        pytest.fail(f"firmware without the view keys {missing}: the audio checks can't run (an older build?)")
    own = int(d.get("dmr.own_id", 0))
    print(f"channel at {freq} MHz: cc {cc}, own ID {own}, talk target {d.get('dmr.target_id')}"
          f"{' (private)' if d.get('dmr.target_private') == '1' else ''} -> the bench calls "
          f"{'private ' if private else 'TG '}{dst}")
    return freq, cc, dst, private, own


def bench_call(radio, sdr_bench, freq, cc, dst, private, remote, offset_hz=0):
    """The bench sends the .ambe file remote (on the bench) as one call, its carrier offset_hz from freq; returns the
    radio's counter deltas and its dmr_stats view after the call."""
    radio.reset_counters()
    _, before = radio.counters()
    with sdr_bench.lease():
        sdr_bench.voice_call(freq, cc, dst, calls=1, ambe=remote, private=private, offset_hz=offset_hz)
    time.sleep(2.0)                      # playback drains (the queue holds 160 ms)
    _, after = radio.counters()
    keys = ["voice.rx_in", "voice.rx_frames", "voice.rx_repeats", "voice.rx_bit_errors", "voice.rx_bad",
            "voice.rx_lost", "call.rx_calls", "call.rx_calls_played", "call.rx_voice_bursts", "call.rx_lost_frames",
            "modem.voice"]
    return counter_deltas(before, after, keys), radio.view(["dmr_stats"])


def check_played(d, stats, sent, allowed_repeats, what, bit_errors=True, min_in=0.9):
    """The audio checks on one played call: a list of failure strings. bit_errors: judge the FEC corrections too (not
    for a recording the bench modem made off air, which carries the bit errors it heard). min_in: the share of the
    frames sent that must reach the voice layer."""
    bad = []
    if d["call.rx_calls_played"] < 1:
        bad.append(f"{what}: the call was not played (call.rx_calls {d['call.rx_calls']}, played "
                   f"{d['call.rx_calls_played']}): filtered out?")
    if d["voice.rx_in"] < min_in * sent:   # every frame counted is test_dmr_voice's job; here enough to judge audio
        bad.append(f"{what}: frames into the voice layer {d['voice.rx_in']} of {sent} sent (at least "
                   f"{100 * min_in:.0f} %)")
    peak = int(stats.get("voice.rx_peak", 0))
    if peak < PEAK_MIN:
        bad.append(f"{what}: decoded audio peaks at {peak} < {PEAK_MIN}: silent output (stale or wrong voice bits)")
    if d["voice.rx_repeats"] > allowed_repeats:
        bad.append(f"{what}: {d['voice.rx_repeats']} of {d['voice.rx_in']} frames repeat the one before (at most "
                   f"{allowed_repeats}): the same voice bytes again and again")
    good = max(1, d["voice.rx_in"] - d["voice.rx_bad"])
    if bit_errors and d["voice.rx_bit_errors"] > BIT_ERRORS_PER_FRAME * good:
        bad.append(f"{what}: {d['voice.rx_bit_errors']} bits corrected in {good} frames (at most "
                   f"{BIT_ERRORS_PER_FRAME:g} a frame)")
    return bad


def check_bursts(d, sent, what, min_in):
    """The checks on one call to a radio whose modem plays the voice itself (dmr.modem_voice=1), from its voice bursts
    (three frames each): a list of failure strings. min_in: the share of the frames sent that must arrive."""
    bad = []
    bursts, want = d["call.rx_voice_bursts"], sent // 3
    if d["call.rx_calls"] < 1:
        bad.append(f"{what}: no call heard (call.rx_calls {d['call.rx_calls']})")
    if bursts < min_in * want:
        bad.append(f"{what}: voice bursts {bursts} of {want} sent (at least {100 * min_in:.0f} %)")
    if bursts > want + EXTRA_BURSTS:
        bad.append(f"{what}: voice bursts {bursts}, {want} sent: the call's end missed?")
    return bad


def _bench_lease(request):
    """A bench lease when an SDR bench is configured (the peer transmits on a frequency it may be watching), else
    nothing: the peer test needs no bench, but a configured one must answer."""
    try:
        bench = request.getfixturevalue("sdr_bench")
    except pytest.skip.Exception:       # no bench configured; a configured one that fails stops the run (RigError)
        return contextlib.nullcontext()
    return bench.lease()


def heard(stats):
    """Voice frames the radio has taken in (a dmr_stats view): into the voice layer, or three a voice burst when its
    modem plays the voice itself"""
    return max(int(stats.get("voice.rx_in", 0)), 3 * int(stats.get("call.rx_voice_bursts", 0)))


def padded(frames):
    return 18 * -(-frames // 18)         # the bench_tx job pads a call to whole superframes with silence


def speech(pytestconfig, sdr_bench):
    """The speech file on the bench: (frames sent, repeats allowed, the bench's path)."""
    ambe = speech_file(pytestconfig, "--ambe", 9)
    frames = read_frames(ambe)
    sent = padded(len(frames))
    allowed = frame_repeats(frames) + (sent - len(frames)) + 2 + len(frames) // 50
    return sent, allowed, sdr_bench.upload(ambe, "hil_audio_smoke.ambe")


@pytest.mark.rf
@pytest.mark.bench_service
def test_dmr_audio_rx(radio, sdr_bench, pytestconfig):
    freq, cc, dst, private, _ = dmr_channel(radio, pytestconfig)
    ambe = speech_file(pytestconfig, "--ambe", 9)
    frames = read_frames(ambe)
    sent = padded(len(frames))
    allowed = frame_repeats(frames) + (sent - len(frames)) + 2 + len(frames) // 50
    remote = sdr_bench.upload(ambe, "hil_audio_smoke.ambe")
    d, stats = bench_call(radio, sdr_bench, freq, cc, dst, private, remote)
    print(f"sent {sent} frames ({len(frames)} in the file, {frame_repeats(frames)} repeats there); radio: {d}, "
          f"rx_peak {stats.get('voice.rx_peak')}")
    bad = check_played(d, stats, sent, allowed, "bench speech")
    assert not bad, "; ".join(bad)


@pytest.mark.rf
@pytest.mark.bench_service
def test_dmr_audio_rx_offset(radio, sdr_bench, pytestconfig):
    freq, cc, dst, private, _ = dmr_channel(radio, pytestconfig)
    sent, allowed, remote = speech(pytestconfig, sdr_bench)
    bad = []
    for off in (-OFFSET_HZ, OFFSET_HZ):
        d, stats = bench_call(radio, sdr_bench, freq, cc, dst, private, remote, offset_hz=off)
        good = max(1, d["voice.rx_in"] - d["voice.rx_bad"])
        print(f"carrier {off:+d} Hz: {d['voice.rx_bit_errors'] / good:.2f} bits a frame, radio {d}, "
              f"rx_peak {stats.get('voice.rx_peak')}")
        bad += check_played(d, stats, sent, allowed, f"carrier {off:+d} Hz")
    assert not bad, "; ".join(bad)


def quiet(radio, timeout=8.0):
    """Wait until the radio stops counting voice frames: a call that starts while it still follows the last one comes in
    at another slot timing"""
    t0, last, still = time.monotonic(), None, 0
    while time.monotonic() - t0 < timeout:
        n = heard(radio.view(["dmr_stats"]))
        still = still + 1 if n == last else 0
        last = n
        if still >= 3:
            return
        time.sleep(0.2)


def rssi_in_call(radio, sdr_bench, freq, cc, dst, private, remote):
    """The radio's RSSI during a call of remote at the bench's current level (None: no call was heard)"""
    quiet(radio)
    before = heard(radio.view(["dmr_stats"]))
    with sdr_bench.lease():
        job = sdr_bench.voice_call(freq, cc, dst, calls=1, ambe=remote, private=private, background=True)
        rssi = None
        t0 = time.monotonic()
        while time.monotonic() - t0 < 6.0:
            time.sleep(0.3)
            if heard(radio.view(["dmr_stats"])) > before + 10:
                rssi = int(radio.core().get("rssi_dbm", 0))
                break
        job.kill()
    quiet(radio)
    return rssi


_near_level = {}                    # (radio, freq, RSSI): the bench level near_level found, for the next test


def near_level(radio, sdr_bench, freq, cc, dst, private, remote, target):
    """Sets the bench level so the radio reads about target dBm: one call to read the radio's RSSI, then the level
    moved by the difference, checked once more. A level found for this radio, frequency and target earlier in the run
    is used again. False when it can't (a board without power_dbm, or one that can't reach the level)."""
    key = (radio.uid or radio.port, freq, target)
    if key in _near_level:
        sdr_bench.power_dbm = _near_level[key]
        return True
    level = -40.0
    for _ in range(3):
        sdr_bench.power_dbm = level
        rssi = rssi_in_call(radio, sdr_bench, freq, cc, dst, private, remote)
        if rssi is None:
            level += 20                     # nothing heard: too weak to start a call
            continue
        print(f"bench {level:+.0f} dBm: radio RSSI {rssi} dBm")
        if abs(rssi - target) <= 4:
            _near_level[key] = level
            return True
        level += target - rssi
    return False


def near_sensitivity(radio, sdr_bench, freq, cc, dst, private, remote, what):
    """near_level at RSSI_DBM; skips when the bench can't get there"""
    if not near_level(radio, sdr_bench, freq, cc, dst, private, remote, RSSI_DBM):
        skip("bench", f"{what} NOT CHECKED: the bench level doesn't bring the radio near {RSSI_DBM} dBm "
                      "(a board without power_dbm?)")


@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.feature("dmr_voice")
def test_dmr_audio_rx_offset_wide(radio, sdr_bench, pytestconfig):
    freq, cc, dst, private, _ = dmr_channel(radio, pytestconfig, modem_ok=True)
    modem = radio.view(["dmr"]).get("dmr.modem_voice") == "1"
    sent, allowed, remote = speech(pytestconfig, sdr_bench)
    saved = sdr_bench.power_dbm
    try:
        # Without the level, still the window at the bench's own level: a receiver that clips an off-frequency carrier
        # loses it at any level
        level = f"{RSSI_DBM} dBm"
        if not near_level(radio, sdr_bench, freq, cc, dst, private, remote, RSSI_DBM):
            sdr_bench.power_dbm = saved
            level = "the bench's own level"
            warnings.warn(f"wide offset checked at {level}: the bench level doesn't bring the radio near {RSSI_DBM} dBm")
        bad = []
        for off in (-OFFSET_WIDE_HZ, OFFSET_WIDE_HZ):
            quiet(radio)
            d, stats = bench_call(radio, sdr_bench, freq, cc, dst, private, remote, offset_hz=off)
            what = f"carrier {off:+d} Hz at {level}"
            if modem:
                print(f"carrier {off:+d} Hz: {d['call.rx_voice_bursts']} of {sent // 3} voice bursts, radio {d}")
                bad += check_bursts(d, sent, what, 0.9)
                continue
            good = max(1, d["voice.rx_in"] - d["voice.rx_bad"])
            per = d["voice.rx_bit_errors"] / good
            print(f"carrier {off:+d} Hz: {d['voice.rx_in']} of {sent} frames, {per:.2f} bits a frame, radio {d}")
            bad += check_played(d, stats, sent, allowed, what)
        assert not bad, "; ".join(bad)
    finally:
        sdr_bench.power_dbm = saved


@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.feature("dmr_voice")
def test_dmr_audio_rx_strong(radio, sdr_bench, pytestconfig):
    freq, cc, dst, private, _ = dmr_channel(radio, pytestconfig, modem_ok=True)
    modem = radio.view(["dmr"]).get("dmr.modem_voice") == "1"
    sent, allowed, remote = speech(pytestconfig, sdr_bench)
    saved = sdr_bench.power_dbm
    try:
        bad, done = [], []
        for target in STRONG_DBM:
            if not near_level(radio, sdr_bench, freq, cc, dst, private, remote, target):
                print(f"{target} dBm: the bench level doesn't bring the radio there, left out")
                continue
            quiet(radio)
            d, stats = bench_call(radio, sdr_bench, freq, cc, dst, private, remote)
            what = f"simplex speech at {target} dBm"
            done.append(target)
            if modem:
                # an AGC that overloads on each burst loses frames here, and the bursts show it
                print(f"{target} dBm: {d['call.rx_voice_bursts']} of {sent // 3} voice bursts, radio {d}")
                bad += check_bursts(d, sent, what, 0.95)
                continue
            good = max(1, d["voice.rx_in"] - d["voice.rx_bad"])
            per = d["voice.rx_bit_errors"] / good
            print(f"{target} dBm: {d['voice.rx_in']} of {sent} frames, {per:.2f} bits a frame, radio {d}")
            if per > BITS_STRONG:
                bad.append(f"{what}: {per:.2f} bits corrected a frame (at most {BITS_STRONG:g}): the receiver's AGC "
                           "doesn't settle on each burst?")
            bad += check_played(d, stats, sent, allowed, what, bit_errors=False, min_in=0.95)
        if not done:
            skip("bench", f"DMR RX STRONG NOT CHECKED: the bench level doesn't bring the radio near {STRONG_DBM} dBm "
                          "(coupled too loosely, or a board without power_dbm)")
        assert not bad, "; ".join(bad)
    finally:
        sdr_bench.power_dbm = saved


@pytest.mark.rf
@pytest.mark.strong_peer
@pytest.mark.feature("dmr_voice", optional=True)
def test_dmr_audio_rx_strong_peer(radio, pytestconfig, request):
    peer_port = pytestconfig.getoption("--strong-peer-port")
    if not peer_port:
        skip("opt_in", "DMR RX STRONG PEER NOT CHECKED: needs a second radio a few meters away (--strong-peer-port)")
    from rfoundry_hil import Radio
    from hil_config import tx_allowed
    freq, cc, dst, private, _ = dmr_channel(radio, pytestconfig, modem_ok=True)
    if not tx_allowed(pytestconfig, freq):
        pytest.fail(f"{freq} MHz is not one of the rig's transmit frequencies (tx_mhz): the peer can't send there")
    modem = radio.view(["dmr"]).get("dmr.modem_voice") == "1"
    peer = Radio(peer_port)
    try:
        p = peer.view(["dmr", "dmr_stats", "radio_set"])
        if p.get("set.tx_inhibit", "0") != "0":
            skip("state", "DMR RX STRONG PEER NOT CHECKED: the peer's TX inhibit is on (set.tx_inhibit=1)")
        if p.get("dmr.modem_voice") == "1" or p.get("dmr.codec") != "1" or "voice.tx_test" not in p:
            skip("state", "DMR RX STRONG PEER NOT CHECKED: the peer can't send the voice test signal (its modem plays "
                          "the voice, no vocoder merged, or an older build)")
        snap = peer.snapshot()
        try:
            _strong_peer_call(radio, peer, request, freq, cc, dst, private, modem)
        finally:
            for step in (lambda: peer.link.ptt(False), lambda: peer.link.voice_test(False),
                         peer.tx_gate_end, lambda: peer.restore(snap), peer.dmr_vfo_put_back):
                with contextlib.suppress(Exception):
                    step()
    finally:
        peer.close()


def _strong_peer_call(radio, peer, request, freq, cc, dst, private, modem):
    """test_dmr_audio_rx_strong_peer's call and checks"""
    peer.go_home()
    peer.dmr_vfo(round(freq * 1e6), cc, tg=dst, private=private, note="DMR RX STRONG PEER NOT CHECKED: ")
    peer.lowest_power(absolute=True)
    peer.tx_gate(True)
    peer.link.voice_test(True)
    assert peer.view(["dmr"]).get("voice.tx_test") == "1", "the peer's voice test signal didn't turn on"
    quiet(radio)
    radio.reset_counters()
    _, before = radio.counters()
    _, p_before = peer.counters()
    samples = []                        # (seconds since the radio first heard the call, RSSI dBm)
    with _bench_lease(request):
        t0 = time.monotonic()
        heard_at = None
        try:
            peer.link.ptt(True)
        except DebugLinkError as e:     # a key-up can lose the reply on a cable line shared with the PTT: keyed anyway
            if e.status is not None:    # a refusal, not a lost reply
                raise
        try:
            while time.monotonic() - t0 < PEER_S:
                time.sleep(0.2)
                c = radio.core()
                if heard_at is None and c.get("state") == "rx":
                    heard_at = time.monotonic()
                if heard_at is not None:
                    if "rssi_dbm" not in c:
                        pytest.fail("the radio's core view has no rssi_dbm (an older build?)")
                    samples.append((time.monotonic() - heard_at, int(c["rssi_dbm"])))
        finally:
            with contextlib.suppress(DebugLinkError):
                peer.link.ptt(False)
        peer.wait_for(lambda v: v.get("state") != "tx", timeout=3, what="the peer's TX ended")
    time.sleep(2.0)                     # playback drains
    _, after = radio.counters()
    _, p_after = peer.counters()
    keys = ["voice.rx_in", "voice.rx_bad", "call.rx_calls", "call.rx_calls_played", "call.rx_voice_bursts"]
    d = counter_deltas(before, after, keys)
    sent = counter_deltas(p_before, p_after, ["voice.tx_frames"])["voice.tx_frames"]
    first = [r for t, r in samples if t <= 1.0]
    late = sorted(r for t, r in samples if t >= (PEER_S - 1.0) / 2)
    print(f"peer sent {sent} frames; radio {d}; RSSI {samples}")
    if sent < 30 * (PEER_S - 1.0):
        pytest.fail(f"the peer sent {sent} frames, not a call of {PEER_S:g} s")
    if not first:
        pytest.fail(f"the radio never heard the peer's call: {d}")
    top = max(first)
    if top < PEER_STRONG_DBM:
        pytest.fail(f"DMR RX STRONG PEER NOT REACHED: the radio reads {top} dBm at most, under {PEER_STRONG_DBM} "
                    "dBm. Move the peer closer: a weaker signal can't show this fault")
    what = f"the peer's call at {top} dBm"
    bad = []
    if modem:
        bad += check_bursts(d, sent, what, 0.95)
    else:
        if d["call.rx_calls_played"] != 1:
            bad.append(f"{what}: {d['call.rx_calls_played']} calls played of {d['call.rx_calls']} heard (one expected)")
        good = d["voice.rx_in"] - d["voice.rx_bad"]
        if good < 0.95 * sent:
            bad.append(f"{what}: good frames into the voice layer {good} of {sent} sent (at least 95 %)")
        peak = int(after.get("voice.rx_peak", 0))
        if peak < PEAK_MIN:
            bad.append(f"{what}: decoded audio peaks at {peak} < {PEAK_MIN}: silent output")
    if not late:
        bad.append(f"{what}: no signal strength reading in the call's second half (heard {samples[0][0]:.1f} s late?)")
    elif late[len(late) // 2] < top - PEER_FALL_DB:
        bad.append(f"{what}: the signal strength fell to {late[len(late) // 2]} dBm in the call's second half "
                   f"(more than {PEER_FALL_DB} dB): the receiver's gain or frequency ran off")
    assert not bad, "; ".join(bad)


@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.feature("dmr_voice")
def test_dmr_audio_rx_deviation(radio, sdr_bench, pytestconfig):
    freq, cc, dst, private, _ = dmr_channel(radio, pytestconfig, modem_ok=True)
    modem = radio.view(["dmr"]).get("dmr.modem_voice") == "1"
    sent, allowed, remote = speech(pytestconfig, sdr_bench)
    if not sdr_bench.has("dev_scale"):
        skip("bench", "DMR RX DEVIATION NOT CHECKED: the bench board can't scale its deviation (info feature dev_scale)")
    saved = (sdr_bench.power_dbm, sdr_bench.dev_scale)
    try:
        near_sensitivity(radio, sdr_bench, freq, cc, dst, private, remote, "DMR RX DEVIATION")
        bad = []
        for dev in (DEV_LOW, DEV_HIGH):
            sdr_bench.dev_scale = dev
            quiet(radio)
            d, stats = bench_call(radio, sdr_bench, freq, cc, dst, private, remote)
            what = f"deviation x{dev:g} at {RSSI_DBM} dBm"
            if modem:
                print(f"deviation x{dev:g}: {d['call.rx_voice_bursts']} of {sent // 3} voice bursts, radio {d}")
                bad += check_bursts(d, sent, what, 0.95)
                continue
            good = max(1, d["voice.rx_in"] - d["voice.rx_bad"])
            per = d["voice.rx_bit_errors"] / good
            print(f"deviation x{dev:g}: {d['voice.rx_in']} of {sent} frames, {per:.2f} bits a frame, radio {d}")
            if per > BITS_DEV:
                bad.append(f"{what}: {per:.2f} bits corrected a frame (at most {BITS_DEV:g})")
            bad += check_played(d, stats, sent, allowed, what, bit_errors=False, min_in=0.95)
        assert not bad, "; ".join(bad)
    finally:
        sdr_bench.power_dbm, sdr_bench.dev_scale = saved


@pytest.mark.radio_tx
@pytest.mark.bench_service
def test_dmr_audio_tx(radio, sdr_bench, pytestconfig, tmp_path):
    freq, cc, dst, private, own = dmr_channel(radio, pytestconfig)
    if own == 0:
        pytest.fail("the radio has no DMR ID (dmr.own_id=0): it can't transmit DMR")
    radio.lowest_power()
    rdir = sdr_bench.run_dir("hil_audio_smoke_tx")
    radio.reset_counters()
    _, before = radio.counters()
    try:
        radio.link.voice_test(True)
        assert radio.view(["dmr"]).get("voice.tx_test") == "1", "the voice test signal didn't turn on"
        with sdr_bench.lease():
            # The bench board sends the file back into the local run directory
            lis = sdr_bench.listen_start(freq, cc, seconds=TX_S + 6,
                                         ambe_out=sdr_bench.run_path(rdir, "heard"))
            radio.ptt_for(TX_S)
            radio.wait_for(lambda v: v.get("state") != "tx", timeout=3, what="TX ended")
            heard = sdr_bench.listen_result(lis)
    finally:
        radio.link.voice_test(False)
    _, after = radio.counters()
    tx = counter_deltas(before, after, ["voice.tx_frames", "voice.tx_repeats", "call.tx_calls"])
    mic_peak = radio.view(["dmr"]).get("voice.tx_mic_peak")
    calls = sorted((r for r in heard if "call" in r and r.get("src") == own), key=lambda r: -r.get("ambe_frames", 0))
    print(f"radio: {tx}, mic peak during the over {mic_peak} (0: no mic, e.g. a speaker-mic cable that cuts it)")
    print(f"bench heard: {[{k: r.get(k) for k in ('call', 'src', 'dst', 'voice', 'ambe_frames', 'ambe_silence_frames', 'ended')} for r in heard if 'call' in r]}")
    min_frames = int(30 * TX_S)
    assert tx["call.tx_calls"] == 1, f"the radio didn't make one TX call: {tx}"
    assert tx["voice.tx_frames"] >= min_frames, f"the encoder made {tx['voice.tx_frames']} frames in {TX_S} s"
    assert tx["voice.tx_repeats"] <= tx["voice.tx_frames"] // 10, \
        f"the encoder repeated {tx['voice.tx_repeats']} of {tx['voice.tx_frames']} frames with the test signal: stuck"
    assert calls, f"the bench modem heard no call from the radio's ID {own}"
    c = calls[0]
    assert any(f.endswith(".ambe") for f in c.get("files", [])), f"the bench recorded no AMBE for the call: {c}"
    local = os.path.join(rdir, f"heard_{c['call']}.ambe")
    remote = sdr_bench.upload(local, os.path.basename(local))
    frames = read_frames(local)
    n = len(frames)
    rep, distinct, silence = frame_repeats(frames), len(set(frames)), c.get("ambe_silence_frames", 0)
    print(f"on air: {n} frames, {distinct} distinct, {rep} repeat the one before, {silence} AMBE silence")
    bad = []
    if n < min_frames:
        bad.append(f"the bench heard {n} frames of a {TX_S} s over (at least {min_frames})")
    if silence > 0.15 * n:
        bad.append(f"{silence} of {n} frames on air are AMBE silence: the test signal didn't reach the air")
    if rep > n // 10:
        bad.append(f"{rep} of {n} frames on air repeat the one before: the same voice bytes sent again and again")
    if distinct < n // 10:                # the test signal repeats its cycle, so frames recur, but not few of them
        bad.append(f"only {distinct} distinct frames of {n} on air")
    assert not bad, "; ".join(bad)

    # The radio's own decoder on what it sent: the bench plays the recording back
    sent = padded(n)
    d, stats = bench_call(radio, sdr_bench, freq, cc, dst, private, remote)
    print(f"played back {sent} frames: radio {d}, rx_peak {stats.get('voice.rx_peak')}")
    bad = check_played(d, stats, sent, rep + (sent - n) + 2 + n // 50, "the radio's own over, played back",
                        bit_errors=False)
    assert not bad, "; ".join(bad)
