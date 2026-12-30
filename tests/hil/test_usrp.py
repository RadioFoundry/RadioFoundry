# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""USRP voice over UDP in USB network mode (opt-in: --allow-usb-switch; firmware with CONFIG_NET_USRP,
docs/spec/usb-audio.md 4.2). Each test switches the radio to the network adapter, talks USRP to it with
tools/usrp_client.py from the host's side of the link, and switches it back to serial.

  test_usrp_fm_rx    the FM VFO on NOAA (--noaa-mhz) with the squelch open: keyup frames with audio reach the host,
                     and a keyup 0 frame follows when the squelch closes (a quiet frequency). Nothing transmitted.
                     Optional: it needs NOAA strong enough at the bench
  test_usrp_fm_rx_bench  the same with the bench board's FM transmitter (--allow-rf) on --fm-mhz, a 1 kHz tone: keyup
                     frames with audio while it sends, a keyup 0 frame when its carrier ends and the squelch closes
  test_usrp_dmr_rx   with the SDR bench (--allow-rf: the bench transmits): a bench voice call on the --dmr-freq
                     channel reaches the host as keyup frames of decoded audio for the call's length, in the radio's
                     form (ADPCM type 5, 116 bytes, where the IP link is the UART: no USB_NETWORK; PCM type 0 over
                     USB), the link keeping up (few sequence gaps, few frames the radio couldn't send)
  test_usrp_adpcm_frames  a radio without USB networking, nothing on air: ADPCM and PCM frames from the host with keyup 0 are taken as voice and key
                     nothing; an ADPCM frame one byte short is refused (docs/spec/usrp-adpcm.md 5)
  test_usrp_adpcm_dmr_tx  radio_tx, a radio without USB networking: a 1 kHz tone from the host as ADPCM keys a DMR call on the --dmr-freq channel,
                     lowest power; the bench modem hears one call from the radio's ID, ended by a terminator, with
                     voice in it (not AMBE silence): the audio crossed the ADPCM decoder into the encoder
  test_usrp_pcm_dmr_tx  radio_tx, a radio with USB networking: the same as test_usrp_adpcm_dmr_tx with PCM frames (type 0)
  test_usrp_dmr_tx_soak  radio_tx, either form (the radio's: ADPCM over its UART, PCM over USB): --usrp-seconds of test
                     speech from the host as one DMR call, lowest power. The radio stays up (no reset, no new crash
                     record), its idle task never waits 1.5 s (the hang check is at 3 s), the stream loses almost no
                     frames, and the bench hears one call of that length. While it transmits over a UART host port
                     the radio answers nothing but USRP (host-transmit mode, usrp-adpcm.md 8): the web page and the
                     debug link over UDP time out, and answer again after the unkey; over USB both keep answering
  test_usrp_dmr_rx_soak  either form: a bench DMR call of --usrp-seconds reaches the host as keyup frames in the radio's
                     form, the link keeping up, the radio staying up
  test_usrp_digital_refused  the VFO in P25, NXDN or YSF: keyup frames from the host key nothing (no transmission
                     started, the state never tx) and count as refused (usrp.refused); radio_tx only for a radio that
                     fails, at its lowest power
  test_usrp_fm_tx    radio_tx: the FM VFO on --fm-mhz, lowest power; a 1 kHz tone from the host in the radio's form
                     (ADPCM over its UART, PCM over USB) keys the radio and
                     goes on air (the SDR bench measures it); the radio unkeys on keyup 0, and on its own when the
                     host stops sending (the keyup watchdog)"""
import contextlib
import math
import os
import sys
import time

import pytest

import fm_measure
from rfoundry_hil import skip

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
import usrp_client  # noqa: E402

from test_net_services import network_mode  # noqa: E402
from hil_config import rig


@contextlib.contextmanager
def usrp_session(radio):
    """The radio on the network: yields (debug link over UDP, a USRP peer); radio.link is the UDP link meanwhile so
    the Radio helpers work"""
    radio.go_home()
    if radio.screen() == "hotspot":
        skip("state", "the radio is in hotspot mode")
    serial = radio.link
    with network_mode(radio) as (udp, radio_ip, _):
        if "usrp.peer" not in udp.view(["usrp"]):
            skip("not_built", "built without CONFIG_NET_USRP")
        peer = usrp_client.Peer(radio_ip)
        radio.link = udp
        try:
            yield udp, peer
        finally:
            peer.close()
            radio.link = serial
    # Back on serial: the receive tap is off and the audio stream stopped with it (nothing fills the ring)
    v = usrp_view(radio.link)
    time.sleep(1.0)
    w = usrp_view(radio.link)
    assert v.get("usrp.rx_on") == "0", f"the receive tap stayed on after the network session: {v}"
    assert w["mux.rx_samples"] == v["mux.rx_samples"], f"audio still flows to the host ring: {v} -> {w}"


def usrp_view(link):
    return link.view(["usrp"])


def keyed(rows):
    return [r for r in rows if r[2] and r[3]]


def check_fm_frames(rows, v):
    """5 s of frames with the squelch open: keyup frames, audio in them, few lost"""
    k = keyed(rows)
    print(f"\n{len(rows)} frames in 5 s, {len(k)} with keyup; " + " ".join(f"{n}={v[n]}" for n in sorted(v)))
    assert len(k) >= 200, f"expected about 250 keyup frames in 5 s, got {len(k)}"
    levels = sorted(usrp_client.rms(r[3]) for r in k)
    print(f"audio rms: median {levels[len(levels) // 2]:.0f}, max {levels[-1]:.0f}")
    # A radio whose stream doesn't carry FM receive audio sends the frames as silence (usrp.fm_rx_audio=0)
    if v.get("usrp.fm_rx_audio", "1") == "1":
        assert levels[len(levels) // 2] > 50, "keyup frames but no audio in them"
    pcm = [s for r in k for s in r[3]]
    clipped = sum(1 for s in pcm if abs(s) >= 32767) / len(pcm)
    assert clipped < 0.001, f"{clipped:.1%} of the samples at full scale: the receive gain clips"
    seqs = [r[1] for r in rows]
    gaps = sum(1 for a, b in zip(seqs, seqs[1:]) if b != a + 1)
    assert gaps <= 3, f"{gaps} sequence gaps (frames lost on the link)"
    assert int(v["usrp.peer"].split(".")[0]) != 0, v


def tone_db(pcm, hz, harmonics=(2, 3), fs=8000):
    """The tone's second and third harmonics against it, in dB: clipping anywhere before the host shows here"""
    def amp(f):
        c = sum(v * math.cos(2 * math.pi * f * i / fs) for i, v in enumerate(pcm))
        s = sum(v * math.sin(2 * math.pi * f * i / fs) for i, v in enumerate(pcm))
        return math.hypot(c, s)
    h = math.sqrt(sum(amp(hz * k) ** 2 for k in harmonics))
    return 20 * math.log10(max(h, 1e-9) / max(amp(hz), 1e-9))


def check_closed(rows):
    """The frames once the squelch closed: one keyup 0 frame, then nothing"""
    assert len(keyed(rows)) <= 25 and (not rows or not rows[-1][2]), \
        f"{len(rows)} frames after the squelch closed, the last with keyup {rows[-1][2] if rows else '-'}"


@pytest.mark.feature("net_usrp", optional=True)
@pytest.mark.usb_switch
def test_usrp_fm_rx(radio, pytestconfig):
    if not pytestconfig.getoption("--allow-usb-switch"):
        skip("opt_in", "needs --allow-usb-switch")
    if not {"VFO", "FM"} <= radio.features():
        skip("not_built", "built without the FM VFO")
    hz = round(rig(pytestconfig, "noaa-mhz") * 1e6)
    radio.skip_out_of_band(hz)
    with usrp_session(radio) as (link, peer):
        with radio.vfo_session():
            link.vfo_set(hz)
            radio.wait_for(lambda v: v.get("rx_hz") == str(hz) and v.get("mode") == "fm", what="VFO tuned")
            try:
                radio.wait_for(lambda v: v.get("state") == "rx", 10, interval=0.2, what="NOAA opens the squelch")
            except AssertionError:
                skip("bench", f"NOAA on {hz / 1e6:.3f} MHz doesn't open the squelch here")
            peer.hello()
            rows = peer.receive(5)
            check_fm_frames(rows, usrp_view(link))
            # A quiet frequency: the squelch closes, one keyup 0 frame, then nothing
            link.vfo_set(hz + 25000)
            radio.wait_for(lambda x: x.get("state") == "idle", 5, what="squelch closed")
            check_closed(peer.receive(2))


BENCH_FM_S = 8.0        # the bench's 1 kHz tone: the 5 s window after the squelch opens, under the 10 s key limit


@pytest.mark.feature("net_usrp")
@pytest.mark.usb_switch
@pytest.mark.rf
@pytest.mark.bench_service
def test_usrp_fm_rx_bench(radio, sdr_bench, pytestconfig):
    if not pytestconfig.getoption("--allow-usb-switch"):
        skip("opt_in", "needs --allow-usb-switch")
    if not {"VFO", "FM"} <= radio.features():
        skip("not_built", "built without the FM VFO")
    mhz = rig(pytestconfig, "fm-mhz")
    hz = round(mhz * 1e6)
    program = [{"kind": "tone", "hz": 1000, "s": BENCH_FM_S, "level": 0.6}]
    with usrp_session(radio) as (link, peer):
        with radio.vfo_session():
            link.vfo_set(hz)
            radio.wait_for(lambda v: v.get("rx_hz") == str(hz) and v.get("mode") == "fm", what="VFO tuned")
            peer.hello()
            with sdr_bench.lease():
                tx = sdr_bench.fm_tx_start(mhz, program)
                radio.wait_for(lambda v: v.get("state") == "rx", 3, interval=0.1,
                               what="the bench's carrier opens the squelch")
                rows = peer.receive(5)
                check_fm_frames(rows, usrp_view(link))
                # 1.5 kHz deviation, a usual voice level: the receive audio must carry it without clipping
                thd = tone_db([x for r in keyed(rows)[:50] for x in r[3]], 1000)
                print(f"1 kHz tone: harmonics {thd:.1f} dB")
                assert thd < -26, f"the 1 kHz tone's harmonics at {thd:.1f} dB (5 % is -26): the receive audio clips"
                while tx.poll() is None:          # the rest of the tone, frames read so they don't queue up
                    peer.receive(0.2)
                done = tx.wait(5)
                print(f"bench {done}")
                assert not done.get("cut"), f"the bench cut its transmission: {done}"
            # The carrier gone: the squelch closes, one keyup 0 frame, then nothing
            rows = peer.receive(0.5)
            radio.wait_for(lambda x: x.get("state") == "idle", 5, what="squelch closed")
            check_closed(rows + peer.receive(2))


@pytest.mark.feature("net_usrp")
@pytest.mark.usb_switch
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
def test_usrp_dmr_rx(radio, sdr_bench, pytestconfig):
    if not pytestconfig.getoption("--allow-usb-switch"):
        skip("opt_in", "needs --allow-usb-switch")
    adpcm = "USB_NETWORK" not in radio.features()      # the host link decides (config.h USRP_ADPCM)
    mhz = rig(pytestconfig, "dmr-freq")
    tg = rig(pytestconfig, "dmr-tg")
    ambe = pytestconfig.getoption("--ambe")
    with usrp_session(radio) as (link, peer):
        radio.dmr_vfo(round(mhz * 1e6))
        cc = rig(pytestconfig, "dmr-cc")
        remote = sdr_bench.upload(ambe, "hil_speech.ambe") if ambe else None
        peer.hello()
        v0 = usrp_view(link)
        with sdr_bench.lease():
            import threading
            got = []
            t = threading.Thread(target=lambda: got.extend(peer.receive(14)))
            t.start()
            time.sleep(0.5)
            sdr_bench.voice_call(mhz, cc, tg, superframes=10, ambe=remote)
            t.join()
        v = usrp_view(link)
        k = keyed(got)
        print(f"\n{len(got)} frames, {len(k)} with keyup; " + " ".join(f"{x}={v[x]}" for x in sorted(v)))
        # 10 superframes = 3.6 s of voice: about 180 frames of 20 ms
        assert len(k) >= 120, f"expected about 180 keyup frames for the call, got {len(k)}"
        levels = sorted(usrp_client.rms(r[3]) for r in k)
        assert levels[len(levels) // 2] > 50 if ambe else True, "keyup frames but no decoded audio"
        assert got[-1][2] is False, "no keyup 0 frame after the call"
        # The radio's form, every frame (usrp-adpcm.md 5): ADPCM over its UART, PCM over USB
        want = (usrp_client.adpcm.TYPE_ADPCM, usrp_client.adpcm.ADPCM_LEN) if adpcm \
            else (usrp_client.TYPE_VOICE, usrp_client.adpcm.PCM_LEN)
        forms = {(r[4], r[5]) for r in got}
        assert forms == {want}, f"frames as (type, length) {sorted(forms)}, expected {want}"
        # The link keeps up: on a 115200 baud PPP link ADPCM fits, PCM didn't (#912)
        seqs = [r[1] for r in got]
        gaps = sum(1 for a, b in zip(seqs, seqs[1:]) if b != a + 1)
        busy = int(v["usrp.send_busy"]) - int(v0["usrp.send_busy"]) + overflow_frames(v0, v)
        assert gaps <= 3 and busy <= 5, f"{gaps} sequence gaps, {busy} frames the radio couldn't send"


@pytest.mark.feature("net_usrp")
@pytest.mark.usb_switch
@pytest.mark.radio_tx
@pytest.mark.parametrize("mode", ["p25", "nxdn", "ysf"])
def test_usrp_digital_refused(radio, pytestconfig, mode):
    """Only FM and DMR take the host's audio: in P25, NXDN or YSF a keyup from the host would send the microphone. The
    radio_tx marker is for a radio that fails: there it keys, at its lowest power"""
    if not pytestconfig.getoption("--allow-usb-switch"):
        skip("opt_in", "needs --allow-usb-switch")
    if not {"VFO", mode.upper()} <= radio.features():
        skip("not_built", f"built without the VFO or {mode.upper()}")
    hz = round(rig(pytestconfig, "fm-mhz") * 1e6)
    with usrp_session(radio) as (link, peer):
        with radio.vfo_session():
            link.vfo_set(hz)
            radio.wait_for(lambda v: v.get("rx_hz") == str(hz), what="VFO tuned")
            radio.lowest_power()
            radio._req_until(lambda: link.dmr_fields(mode=mode), lambda v: v.get("mode") == mode, f"{mode} on the VFO")
            peer.adpcm = "USB_NETWORK" not in radio.features()
            peer.hello()
            before = usrp_view(link)
            states = []
            for chunk in range(3):      # 1.5 s of keyup frames, the radio's state read between them
                peer.transmit(usrp_client.tone_frames(1000, 0.5), unkey=chunk == 2)
                states.append(radio.core().get("state"))
            after = usrp_view(link)
    print("states:", states, "usrp:", " ".join(f"{k}={before.get(k)}->{after[k]}" for k in sorted(after)))
    assert "tx" not in states, f"{mode}: the host's keyup keyed the radio: {states}"
    assert int(after["usrp.ptt_downs"]) == int(before["usrp.ptt_downs"]), f"{mode}: a transmission started: {after}"
    assert int(after["usrp.refused"]) > int(before["usrp.refused"]), f"{mode}: the keyup not counted refused: {after}"


@pytest.mark.feature("net_usrp")
@pytest.mark.usb_switch
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_rx
def test_usrp_fm_tx(radio, sdr_bench, pytestconfig):
    if not pytestconfig.getoption("--allow-usb-switch"):
        skip("opt_in", "needs --allow-usb-switch")
    if not {"VFO", "FM"} <= radio.features():
        skip("not_built", "built without the FM VFO")
    mhz = rig(pytestconfig, "fm-mhz")
    hz = round(mhz * 1e6)
    with usrp_session(radio) as (link, peer):
        with radio.vfo_session():
            link.vfo_set(hz)
            radio.wait_for(lambda v: v.get("rx_hz") == str(hz) and v.get("mode") == "fm", what="FM VFO tuned")
            radio.lowest_power()
            # The radio's form (usrp-adpcm.md 5): PCM doesn't fit a 115200 baud link in real time
            peer.adpcm = "USB_NETWORK" not in radio.features()
            peer.hello()
            before = usrp_view(link)
            with sdr_bench.lease():
                job = sdr_bench.fm_over_start(mhz, 10, audio=True)
                time.sleep(1.0)
                peer.transmit(usrp_client.tone_frames(1000, 3.0))      # then keyup 0
                radio.wait_for(lambda v: v.get("state") != "tx", 2, what="unkeyed by keyup 0")
                time.sleep(1.0)
                # The host stops mid-transmission: the keyup watchdog (300 ms) unkeys
                peer.transmit(usrp_client.tone_frames(1000, 1.0), unkey=False)
                # quiet_s: while the host transmits, a radio on a UART link doesn't answer the debug link
                # (usrp-adpcm.md 8), so the watchdog is timed on air
                radio.wait_for(lambda v: v.get("state") != "tx", 3, what="unkeyed by the watchdog", quiet_s=1.5)
                r = sdr_bench.fm_over_result(job)
            after = usrp_view(link)
        print("\n" + fm_measure.describe(r))
        print("usrp:", " ".join(f"{k}={before.get(k)}->{after[k]}" for k in sorted(after)))
        assert int(after["usrp.ptt_downs"]) - int(before["usrp.ptt_downs"]) == 2, after
        assert int(after["usrp.timeouts"]) - int(before["usrp.timeouts"]) == 1, after
        assert int(after["mux.fm_pulls"]) > int(before["mux.fm_pulls"]), "the transmit path never pulled audio"
        assert r["segments"] == 2, f"two transmissions expected: {r['spans']}"
        a, b = r["spans"][1]
        watchdog_s = b - a - 1.0        # past the 1 s of audio
        assert watchdog_s < 0.7, f"the watchdog took {watchdog_s:.2f} s"
        tones = [t[0] for t in r["tones"]]
        assert any(abs(f - 1000) < 15 for f in tones), f"no 1 kHz tone on air: {tones}"
        rms = r["voice"][0].get("rms") if r["voice"] else None
        assert rms is not None and 500 <= rms <= 2500, f"voice band rms deviation out of range: {r['voice']}"
    # After the session, the radio's own FM tones (the same transmit line) still key
    burst = None
    if "FM_TX_TONES" in radio.features():
        with radio.vfo_session():
            radio.link.vfo_set(hz)
            radio.wait_for(lambda v: v.get("rx_hz") == str(hz) and v.get("mode") == "fm", what="FM VFO tuned")
            radio.lowest_power()
            with sdr_bench.lease():
                radio.link.tone_burst(True, 500)
                try:
                    radio.wait_for(lambda v: v.get("tone_burst") == "1", 1.0, sections=("features",),
                                   what="the tone burst after a host session")
                    burst = True
                except AssertionError:
                    burst = False
                finally:
                    radio.link.tone_burst(False)
                radio.wait_for(lambda v: v.get("state") != "tx", 2, what="burst unkeyed")
    assert burst is not False, "tone burst refused after a host session: host audio still holds the line"


def overflow_frames(v0, v):
    """Frames' worth of audio the radio's ring dropped between two views: a link that didn't keep up"""
    return (int(v["mux.rx_overflow"]) - int(v0["mux.rx_overflow"])) // 160


def need_adpcm(radio, pytestconfig):
    if not pytestconfig.getoption("--allow-usb-switch"):
        skip("opt_in", "needs --allow-usb-switch")
    if "USB_NETWORK" in radio.features():
        skip("not_built", "a radio with USB networking sends and takes PCM, not ADPCM (usrp-adpcm.md 5)")


@pytest.mark.feature("net_usrp")
@pytest.mark.usb_switch
def test_usrp_adpcm_frames(radio, pytestconfig):
    need_adpcm(radio, pytestconfig)
    tone = usrp_client.tone_frames(1000, 0.5)       # 25 frames
    with usrp_session(radio) as (link, peer):
        before = usrp_view(link)
        peer.adpcm = True
        for f in tone:
            peer.send(False, f)
            time.sleep(0.02)
        peer.adpcm = False
        for f in tone[:5]:
            peer.send(False, f)
            time.sleep(0.02)
        short = usrp_client.pack(peer.seq, False, tone[0], usrp_client.adpcm.Coder())[:-1]
        peer.send_raw(short)
        peer.seq += 1
        time.sleep(0.5)
        after = usrp_view(link)
        state = link.view(["core"]).get("state")
    d = {k: int(after[k]) - int(before[k]) for k in ("usrp.frames", "usrp.voice", "usrp.bad", "usrp.keys")}
    print("\nusrp:", d)
    assert d["usrp.voice"] == 30, f"30 voice frames sent (25 ADPCM, 5 PCM), the radio took {d['usrp.voice']}"
    assert d["usrp.bad"] == 1, f"the short ADPCM frame: usrp.bad +{d['usrp.bad']}, expected +1"
    assert d["usrp.keys"] == 0 and state != "tx", f"keyup 0 frames keyed the radio: {d}, state {state}"


@pytest.mark.feature("net_usrp")
@pytest.mark.usb_switch
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.bench_modem
def test_usrp_adpcm_dmr_tx(radio, sdr_bench, pytestconfig):
    need_adpcm(radio, pytestconfig)
    dmr_tx_tone(radio, sdr_bench, pytestconfig, adpcm=True)


@pytest.mark.feature("net_usrp")
@pytest.mark.usb_switch
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.bench_modem
def test_usrp_pcm_dmr_tx(radio, sdr_bench, pytestconfig):
    need_pcm(radio, pytestconfig)
    dmr_tx_tone(radio, sdr_bench, pytestconfig, adpcm=False)


def need_pcm(radio, pytestconfig):
    if not pytestconfig.getoption("--allow-usb-switch"):
        skip("opt_in", "needs --allow-usb-switch")
    if "USB_NETWORK" not in radio.features():
        skip("not_built", "a radio without USB networking takes ADPCM, not PCM (usrp-adpcm.md 5)")


def dmr_tx_tone(radio, sdr_bench, pytestconfig, adpcm):
    """A 3 s 1 kHz tone from the host in the given form keys one DMR call the bench hears, with voice in it"""
    mhz, cc = rig(pytestconfig, "dmr-freq"), rig(pytestconfig, "dmr-cc")
    with usrp_session(radio) as (link, peer):
        radio.dmr_vfo(round(mhz * 1e6))
        radio.lowest_power()
        own = int(link.view(["dmr"])["dmr.own_id"])
        if own == 0:
            skip("state", "the radio has no DMR ID (dmr.own_id=0)")
        peer.adpcm = adpcm
        peer.hello()
        before = usrp_view(link)
        with sdr_bench.lease():
            lis = sdr_bench.listen_start(mhz, cc, seconds=8)
            time.sleep(1.0)
            peer.transmit(usrp_client.tone_frames(1000, 3.0, peak=8000))    # then keyup 0
            radio.wait_for(lambda v: v.get("state") != "tx", 3, what="unkeyed by keyup 0")
            heard = sdr_bench.listen_result(lis)
        after = usrp_view(link)
    calls = [r for r in heard if "call" in r]
    print("\nbench heard:", calls)
    print("usrp:", " ".join(f"{k}={before.get(k)}->{after[k]}" for k in sorted(after)))
    assert int(after["usrp.ptt_downs"]) - int(before["usrp.ptt_downs"]) == 1, after
    assert int(after["mux.tx_blocks"]) > int(before["mux.tx_blocks"]), "no DMR block took the host's audio"
    assert len(calls) == 1, f"the bench heard {len(calls)} calls, expected 1"
    k = calls[0]
    assert k.get("src") == own and k.get("ended") == "terminator", k
    voiced = k.get("ambe_frames", 0) - k.get("ambe_silence_frames", 0)
    assert voiced > 50, f"{voiced} AMBE frames with voice in them: the host's audio didn't reach the encoder ({k})"


VOICE = os.path.join(os.path.dirname(__file__), "..", "data", "voice", "ten_second_countdown.pcm")


def speech_frames(seconds):
    """The test speech (tests/data/voice, 8 kHz 16-bit) repeated for seconds, 0.3 s of silence between repeats, in
    160-sample frames"""
    import array
    a = array.array("h")
    with open(VOICE, "rb") as f:
        a.frombytes(f.read())
    if sys.byteorder != "little":
        a.byteswap()
    one = [list(a[i:i + usrp_client.SAMPLES]) for i in range(0, len(a) - usrp_client.SAMPLES + 1, usrp_client.SAMPLES)]
    one += [[0] * usrp_client.SAMPLES] * 15
    n = int(seconds * 50)
    return [one[i % len(one)] for i in range(n)]


def soak_seconds(pytestconfig):
    s = pytestconfig.getoption("--usrp-seconds")
    assert 5 <= s <= 175, f"--usrp-seconds {s}: 5 to 175 (the radio unkeys a host transmission at 180 s)"
    return s


def radio_health(link):
    """(uptime ms, crash records, longest idle gap ms) from the link"""
    v = link.view(["link", "crash", "watchdog"])
    return int(v["uptime_ms"]), int(v.get("crash.count", "0")), int(v.get("watchdog.max_gap_ms", "0"))


def answers(fn, timeout):
    """Whether fn() returned within timeout (False on a time-out or a refused connection)"""
    import threading
    out = []

    def run():
        try:
            fn()
            out.append(True)
        except Exception:
            pass
    t = threading.Thread(target=run, daemon=True)
    t.start()
    t.join(timeout)
    return bool(out)


@pytest.mark.feature("net_usrp")
@pytest.mark.usb_switch
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.bench_modem
def test_usrp_dmr_tx_soak(radio, sdr_bench, pytestconfig):
    if not pytestconfig.getoption("--allow-usb-switch"):
        skip("opt_in", "needs --allow-usb-switch")
    import threading
    import urllib.request
    seconds = soak_seconds(pytestconfig)
    adpcm = "USB_NETWORK" not in radio.features()      # the radio's form (config.h USRP_ADPCM)
    mhz, cc = rig(pytestconfig, "dmr-freq"), rig(pytestconfig, "dmr-cc")
    frames = speech_frames(seconds)
    with usrp_session(radio) as (link, peer):
        radio.dmr_vfo(round(mhz * 1e6))
        radio.lowest_power()
        own = int(link.view(["dmr"])["dmr.own_id"])
        if own == 0:
            skip("state", "the radio has no DMR ID (dmr.own_id=0)")
        radio_ip = peer.radio[0]
        web = "NET_HTTP" in radio.features() or "NET_WEBCTL" in radio.features()
        peer.adpcm = adpcm
        peer.hello()
        link.watchdog_clear_gap()
        up0, crashes0, _ = radio_health(link)
        before = usrp_view(link)
        quiet0 = int(link.view(["net_svc"]).get("net_svc.quiet_drops", "0"))
        mid = {}

        def probe():
            # 3 s in: on a UART host port nothing but USRP answers (host-transmit mode); over USB nothing is held
            # (usrp-adpcm.md 8)
            time.sleep(3.0)
            mid["debug"] = answers(lambda: link.view(["link"]), 4.0)
            if web:
                mid["web"] = answers(lambda: urllib.request.urlopen(f"http://{radio_ip}/status", timeout=3).read(), 4.0)
        with sdr_bench.lease():
            lis = sdr_bench.listen_start(mhz, cc, seconds=int(seconds) + 10)
            time.sleep(1.0)
            t = threading.Thread(target=probe, daemon=True)
            t.start()
            peer.transmit(frames)                               # then keyup 0
            t.join(15)
            radio.wait_for(lambda v: v.get("state") != "tx", 5, what="unkeyed by keyup 0")
            heard = sdr_bench.listen_result(lis, timeout=seconds + 60)
        up1, crashes1, gap = radio_health(link)
        after = usrp_view(link)
        quiet1 = int(link.view(["net_svc"]).get("net_svc.quiet_drops", "0"))
        web_after = answers(lambda: urllib.request.urlopen(f"http://{radio_ip}/status", timeout=3).read(), 4.0) \
            if web else None
    calls = [r for r in heard if "call" in r]
    d = {k: int(after[k]) - int(before[k]) for k in ("usrp.voice", "usrp.lost", "usrp.ptt_downs", "usrp.tx_lost",
                                                     "slip.drops", "slip.overflow", "mux.tx_blocks") if k in after}
    print(f"\n{'ADPCM' if adpcm else 'PCM'} {seconds:g} s: longest idle gap {gap} ms, uptime {up0}->{up1} ms, "
          f"crash records {crashes0}->{crashes1}, usrp {d}, quiet drops +{quiet1 - quiet0}, mid-run {mid}, "
          f"web after {web_after}")
    print("bench heard:", calls)
    assert up1 > up0 and crashes1 == crashes0, "the radio reset during the transmission"
    assert gap < 1500, f"the idle task waited {gap} ms (the hang check is at 3000)"
    assert d["usrp.ptt_downs"] == 1 and d.get("usrp.tx_lost", 0) == 0, d
    assert d["usrp.lost"] <= len(frames) // 100, f"{d['usrp.lost']} of {len(frames)} frames lost"
    # Drops are the jitter buffer's clock correction (pcm_slip.h): one sample each, about 4 a second for a radio
    # whose clock is 500 ppm off the host's. An overflow is a burst the buffer couldn't hold
    assert d.get("slip.drops", 0) <= seconds * 8000 // 1000, f"clock correction past 1000 ppm: {d}"
    assert d.get("slip.overflow", 0) == 0, d
    held = adpcm        # a UART host port holds the other services; USB holds none
    what = "answered" if held else "stopped answering"
    assert mid.get("debug") is not held, f"the debug link over UDP {what} during the host transmission"
    if web:
        assert mid.get("web") is not held, f"the web page {what} during the host transmission"
        assert web_after, "the web page didn't answer after the unkey"
    if held:
        assert quiet1 > quiet0, "no packet counted as dropped in host-transmit mode"
    assert len(calls) == 1, f"the bench heard {len(calls)} calls, expected 1"
    k = calls[0]
    assert k.get("src") == own and k.get("ended") == "terminator", k
    on_air = k.get("ambe_frames", 0) * 0.02
    assert on_air >= seconds * 0.95, f"{on_air:.1f} s on air of {seconds:g} s sent"


@pytest.mark.feature("net_usrp")
@pytest.mark.usb_switch
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
def test_usrp_dmr_rx_soak(radio, sdr_bench, pytestconfig):
    if not pytestconfig.getoption("--allow-usb-switch"):
        skip("opt_in", "needs --allow-usb-switch")
    import threading
    seconds = soak_seconds(pytestconfig)
    adpcm = "USB_NETWORK" not in radio.features()
    mhz, cc, tg = rig(pytestconfig, "dmr-freq"), rig(pytestconfig, "dmr-cc"), rig(pytestconfig, "dmr-tg")
    ambe = pytestconfig.getoption("--ambe")
    superframes = int(seconds / 0.36)
    with usrp_session(radio) as (link, peer):
        radio.dmr_vfo(round(mhz * 1e6))
        remote = sdr_bench.upload(ambe, "hil_speech.ambe") if ambe else None
        peer.hello()
        link.watchdog_clear_gap()
        up0, crashes0, _ = radio_health(link)
        v0 = usrp_view(link)
        with sdr_bench.lease():
            got = []
            t = threading.Thread(target=lambda: got.extend(peer.receive(seconds + 12)))
            t.start()
            time.sleep(0.5)
            sdr_bench.voice_call(mhz, cc, tg, superframes=superframes, ambe=remote)
            t.join()
        up1, crashes1, gap = radio_health(link)
        v = usrp_view(link)
    k = keyed(got)
    want = (usrp_client.adpcm.TYPE_ADPCM, usrp_client.adpcm.ADPCM_LEN) if adpcm \
        else (usrp_client.TYPE_VOICE, usrp_client.adpcm.PCM_LEN)
    forms = {(r[4], r[5]) for r in got}
    seqs = [r[1] for r in got]
    gaps = sum(1 for a, b in zip(seqs, seqs[1:]) if b != a + 1)
    busy = int(v["usrp.send_busy"]) - int(v0["usrp.send_busy"]) + overflow_frames(v0, v)
    expect = superframes * 0.36 * 50
    print(f"\n{'ADPCM' if adpcm else 'PCM'} {superframes * 0.36:.1f} s call: {len(k)} keyup frames of {expect:.0f}, "
          f"{gaps} sequence gaps, {busy} send busy, longest idle gap {gap} ms, uptime {up0}->{up1}")
    assert up1 > up0 and crashes1 == crashes0, "the radio reset during the call"
    assert gap < 1500, f"the idle task waited {gap} ms (the hang check is at 3000)"
    assert forms == {want}, f"frames as (type, length) {sorted(forms)}, expected {want}"
    assert len(k) >= expect * 0.9, f"{len(k)} keyup frames, expected about {expect:.0f}"
    assert got and got[-1][2] is False, "no keyup 0 frame after the call"
    assert gaps <= max(3, len(got) // 200) and busy <= max(5, len(got) // 200), \
        f"{gaps} sequence gaps, {busy} frames the radio couldn't send"
