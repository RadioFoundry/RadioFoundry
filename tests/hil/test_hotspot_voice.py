# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The hotspot relays voice both ways, with the frames as they are: a bench call's AMBE frames go up to the host in
DMR_DATA2 voice bursts, and a call from the host goes on air with its frames. On a radio whose modem has its own
vocoder the voice goes through the MCU for the hotspot (hal_dmr_modem_t.voice_frames); on the others the stack always
has it.

Opt-in: radio_tx (--allow-rf); the bench sends and receives on --dmr-freq. The hotspot keys at the lowest power
(Radio.hotspot_rf_level). The MMDVM client keeps DTR clear (see test_hotspot.py).

Pass criteria. Up: the bench call's LC header and terminator reach the host, and at least 90 % of the file's frames,
bit for bit, in the file's order. Down: the bench hears one call with the host's source and destination, and at least
90 % of the frames the host sent, bit for bit, in order."""
import os
import struct
import sys
import time

import pytest

from rfoundry_hil import skip
from hil_config import rig

from mmdvm_cmd import GET_VERSION, GET_STATUS, SET_CONFIG, SET_MODE, SET_FREQ, DMR_DATA2
MS_VOICE_SYNC = 0x7F7D5DD57DFD
FILE = os.path.join(os.path.dirname(__file__), "..", "data", "voice", "test_transmission.ambe")
SRC, DST = 3109999, 9


def dmr_burst():
    sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools", "bench"))
    import dmr_burst as m
    return m


def config(cc):
    return bytes([0x80, 0x02, 10, 2, 128, 128, cc, 0, 128, 0, 128, 0, 0, 128, 128] + [0] * 8)


def freq(hz, rf_level):
    return bytes([0]) + struct.pack("<II", hz, hz) + bytes([rf_level]) + struct.pack("<I", hz)


def frames_of(path):
    b = open(path, "rb").read()
    return [b[i:i + 9] for i in range(0, len(b) - 8, 9)]


def bits_of(b):
    return [(x >> (7 - i)) & 1 for x in b for i in range(8)]


def bytes_of(bits):
    return bytes(int("".join(map(str, bits[i:i + 8])), 2) for i in range(0, len(bits), 8))


def voice_frames(burst33):
    """The three 72-bit frames of a voice burst: bits 0-71, 72-107 and 156-191, 192-263 (around the sync)"""
    b = bits_of(burst33)
    return [bytes_of(b[0:72]), bytes_of(b[72:108] + b[156:192]), bytes_of(b[192:264])]


def voice_burst(frames, sync=None):
    """A voice burst of three frames; burst A has the voice sync, B-F an all-zero EMB field (the control byte names
    them)"""
    f = [bits_of(x) for x in frames]
    mid = [(sync >> (47 - i)) & 1 for i in range(48)] if sync else [0] * 48
    return bytes_of(f[0] + f[1][:36] + mid + f[1][36:] + f[2])


def in_order(got, sent):
    """How many of got match sent, frame for frame, in sent's order: the longest common subsequence. Frames that aren't
    sent's, such as a lead-in of silence, are skipped. Greedy matching undercounts: a frame the recording repeats (a
    silence frame) can match a later copy and skip every frame between"""
    prev = [0] * (len(sent) + 1)
    for g in got:
        cur = [0]
        for j, x in enumerate(sent):
            cur.append(prev[j] + 1 if g == x else max(prev[j + 1], cur[j]))
        prev = cur
    return prev[-1]


STATUS_TX = 0x01     # GET_STATUS flags: transmitting (core/hotspot/mmdvm.h MMDVM_STATUS_TX)


def wait_tx_end(link, deadline):
    """Poll GET_STATUS until the radio no longer reports a transmission (its flags byte, the reply's third payload
    byte), or the deadline passes"""
    while time.monotonic() < deadline:
        kind, f = link.request(GET_STATUS, timeout=1.0)
        if kind == "reply" and len(f) > 5 and not f[5] & STATUS_TX:
            return
        time.sleep(0.2)


def start_hotspot(link, hz, cc, rf_level):
    assert link.request(GET_VERSION, timeout=2.0)[0] == "reply"
    assert link.request(SET_CONFIG, config(cc))[0] == "ack"
    assert link.request(SET_FREQ, freq(hz, rf_level))[0] == "ack"
    assert link.request(SET_MODE, bytes([2]))[0] == "ack"


@pytest.mark.feature("hotspot")
@pytest.mark.rf
@pytest.mark.radio_tx
def test_hotspot_voice_up(radio, sdr_bench, pytestconfig):
    if "HOTSPOT" not in radio.features():
        skip("not_built", "built without the hotspot")
    import mmdvm_probe
    mhz, cc = rig(pytestconfig, "dmr-freq"), rig(pytestconfig, "dmr-cc")
    hz = round(mhz * 1e6)
    radio.go_home()
    radio.find_channel(hz, "dmr")
    radio.lowest_power()
    rf_level = radio.hotspot_rf_level()
    sent = frames_of(FILE)
    got, ctl = [], []
    with sdr_bench.lease():
        with radio.released() as port:
            link = mmdvm_probe.Link(port, dtr=False)
            try:
                start_hotspot(link, hz, cc, rf_level)
                job = sdr_bench.voice_call(mhz, cc, DST, ambe=os.path.abspath(FILE), src=SRC, background=True)
                end = time.monotonic() + 12
                while time.monotonic() < end:
                    f = link.read_frame(0.2)
                    if f is None or f[2] != DMR_DATA2 or len(f) < 37:
                        continue
                    ctl.append(f[3])
                    if f[3] == 0x20 or 1 <= f[3] <= 5:
                        got += voice_frames(f[4:37])
                    if f[3] == 0x42:
                        break
                job.wait(30)
            finally:
                link.s.close()
    radio.link.hotspot_exit()
    radio.wait_for(lambda v: v.get("hostlink") == "idle", 5, sections=("hotspot",), what="hotspot left")
    n = in_order(got, sent)
    print(f"up: {len(got)} frames, {n} of the file's {len(sent)} in order; controls {sorted(set(ctl))}")
    assert 0x41 in ctl and 0x42 in ctl, f"header or terminator missing: {sorted(set(ctl))}"
    assert n >= 0.9 * len(sent), f"{n} of {len(sent)} frames came up"


@pytest.mark.feature("hotspot")
@pytest.mark.rf
@pytest.mark.radio_tx
def test_hotspot_voice_down(radio, sdr_bench, pytestconfig):
    if "HOTSPOT" not in radio.features():
        skip("not_built", "built without the hotspot")
    import mmdvm_probe
    db = dmr_burst()
    mhz, cc = rig(pytestconfig, "dmr-freq"), rig(pytestconfig, "dmr-cc")
    hz = round(mhz * 1e6)
    radio.go_home()
    radio.find_channel(hz, "dmr")
    radio.lowest_power()
    rf_level = radio.hotspot_rf_level()
    sent = frames_of(FILE)
    sent += [sent[-1]] * (-len(sent) % 3)
    lc = bytes([0, 0, 0]) + DST.to_bytes(3, "big") + SRC.to_bytes(3, "big")
    header = db.burst(lc + bytes(3), 1, cc)
    term = db.burst(lc + bytes(3), 2, cc)
    bursts = [(0x41, header)] * 3
    for i in range(0, len(sent), 3):
        k = (i // 3) % 6
        bursts.append((0x20 if k == 0 else k, voice_burst(sent[i:i + 3], MS_VOICE_SYNC if k == 0 else None)))
    bursts += [(0x42, term)] * 2
    rdir = sdr_bench.run_dir("hs_down")
    out = sdr_bench.run_path(rdir, "heard")
    with sdr_bench.lease():
        with radio.released() as port:
            link = mmdvm_probe.Link(port, dtr=False)
            try:
                start_hotspot(link, hz, cc, rf_level)
                # Listening starts once the hotspot is set up: started before, the port hand-over and set-up took
                # seconds of the window and the call's last superframe and terminator fell outside it
                lis = sdr_bench.listen_start(mhz, cc, seconds=len(bursts) * 0.06 + 6, ambe_out=out)
                time.sleep(1.0)
                # The host's pace: a burst each 60 ms, a few ahead
                t0 = time.monotonic()
                for i, (c, b) in enumerate(bursts):
                    link.s.write(mmdvm_probe.frame(DMR_DATA2, bytes([c]) + b))
                    due = t0 + max(0, i - 4) * 0.06
                    time.sleep(max(0, due - time.monotonic()))
                # The radio keys up after its prebuffer and sends at the air's pace, so it ends well after the host's
                # last write, and closing the link ends the hotspot's transmission: wait until its status says it has
                # stopped sending
                wait_tx_end(link, t0 + len(bursts) * 0.06 + 10.0)
            finally:
                link.s.close()
        heard = sdr_bench.listen_result(lis)
    radio.link.hotspot_exit()
    radio.wait_for(lambda v: v.get("hostlink") == "idle", 5, sections=("hotspot",), what="hotspot left")
    calls = [r for r in heard if "call" in r]
    print("calls", [{k: c.get(k) for k in ("src", "dst", "voice", "ambe_frames", "ended")} for c in calls])
    assert len(calls) == 1 and calls[0]["src"] == SRC and calls[0]["dst"] == DST, calls
    a = os.path.join(rdir, "heard_1.ambe")
    got = frames_of(a) if os.path.isfile(a) else []
    n = in_order(got, sent)
    near = sorted(min(bin(int.from_bytes(g, "big") ^ int.from_bytes(x, "big")).count("1") for x in sent) for g in got)
    print(f"down: {len(got)} frames heard, {n} of the {len(sent)} sent in order; nearest sent frame (bits) "
          f"median {near[len(near) // 2] if near else '-'}; first heard {[g.hex() for g in got[:4]]}")
    assert n >= 0.9 * len(sent), f"{n} of {len(sent)} frames went on air"
