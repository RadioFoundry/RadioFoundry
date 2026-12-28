# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""dPMR peer to peer voice on the radio (docs/spec/dpmr.md).

test_dpmrtool_selftest (no radio): the bench tool both ways, through the soft modem, with the levels it refuses.

test_dpmr_mode_switch, test_dpmr_settings (nothing is sent): the channel made dPMR by a temporary mode change runs the
engine, and the settings go round.

test_dpmr_tx_off_air[cid|ids] (opt-in: --allow-rf --allow-service-stop --dpmr-mhz MHz; the radio transmits, the bench
only receives): the VFO on --dpmr-mhz in dPMR at the lowest power, one over of PTT_S keyed while the bench board's FM
discriminator records the channel. tools/bench/dpmrtool.py disc (the firmware's own soft modem, framer and call
layer, built for the host) must find one header with the radio's channel code, one call with its addresses, the
over's frames, voice frames, an end frame, at most MAX_CRC_FAIL failed fields, and a fitted outer level within
DEV_TOL of dPMR's (2400 symbols/s, 1050 Hz: the soft modem locks to nothing else). The radio's counters must show one
call and no underrun.

test_dpmr_rx_from_bench[cid|ids] (opt-in: the same; the bench transmits, the radio only receives): the bench's fsk4
transmitter plays a call dpmrtool.py gen writes; the radio must count one call with its addresses and play its voice.
test_dpmr_rx_other_code (the same opt-ins): the same call under another channel code is not taken.

Not here, and open until someone has one: a call to and from a dPMR radio of another make (dpmr.md 9).
"""
import array
import os
import tempfile
import time

import pytest

from rfoundry_hil import as_int, skip, speech_file
from hil_config import rig

AIR_FIT_RX, AIR_FIT_TX = 0x01, 0x02     # hal_air.h
BAUD, DEV_HZ = 2400, 1050               # TS 102 490 12.2
SHAPE = "nxdn"          # the bench's 4FSK pulse: root raised cosine times the shaper, as the profile's (dpmr.md 9)
FSK4_HEX_MAX = 8192     # symbols the bench takes in the request itself (fsk4_bench.py)
PTT_S = 3.0
READY_S = 20.0
FRAME_MS = 80.0
MISSING_FRAMES = 6      # the superframe the over ends in is filled, the header ahead of the first
MAX_CRC_FAIL = 1
DEV_TOL = 0.2           # the fitted level against dpmrtool's reading of the nominal pulse
RX_VOICE_FRAMES = 96    # 1.9 s
TEST_CC = 21
OTHER_CC = 22
TEST_CID = 7
TEST_OWN = 0x1B91FD     # the dialed number 1234567
TEST_CALLED = 0xAAFDBB  # 7654321
FORMS = {"cid": dict(csf=False, cid=TEST_CID, called=0, own=0), "ids": dict(csf=True, cid=1, called=TEST_CALLED, own=TEST_OWN)}


def dpmr_view(radio):
    radio.go_home()
    if radio.core().get("hotspot") == "1":
        skip("state", "the radio is in hotspot mode")
    v = radio.view(["dpmr"])
    if v.get("dpmr.built") != "1":
        skip("not_built", "built without CONFIG_DPMR")
    if (as_int(v.get("dpmr.fit")) or 0) & (AIR_FIT_RX | AIR_FIT_TX) == 0:
        skip("no_hw", "the radio's air interface carries no dPMR")
    return v


def settings_of(v):
    return {"csf": v.get("dpmr.csf") == "1", "cc": int(v["dpmr.cc"]) if v.get("dpmr.cc_set") == "1" else None,
            "open": v.get("dpmr.open") == "1", "cid": int(v["dpmr.cid"]), "called": int(v["dpmr.called"]),
            "own": int(v["dpmr.own"])}


def addresses(form):
    """(own, called) on air for a form of FORMS: a Common ID's address is both"""
    f = FORMS[form]
    return (f["own"], f["called"]) if f["csf"] else ((f["cid"] << 16) | 0xFFFF,) * 2


def test_dpmrtool_selftest():
    import dpmrtool
    assert dpmrtool.selftest() == 0


@pytest.mark.feature("dpmr")
def test_dpmr_mode_switch(radio):
    v = dpmr_view(radio)
    snap = radio.snapshot()
    mode0 = radio.core().get("mode")
    if mode0 == "dpmr":
        skip("state", "the channel is dPMR already")
    fails0 = as_int(v.get("dpmr.begin_fails")) or 0
    try:
        radio.link.dmr_fields(mode="dpmr")
        try:
            v = radio.wait_for(lambda x: x.get("mode") == "dpmr" and x.get("dpmr.on") == "1", 3.0,
                               sections=("core", "dpmr"), what="dPMR running on the channel")
        except AssertionError:
            v = radio.view(["core", "dpmr"])
            if v.get("mode") != "dpmr":
                skip("state", f"the radio kept mode {v.get('mode')} (a listen-only band, or the VFO without "
                              "both modes)")
            raise
        assert (as_int(v.get("dpmr.begin_fails")) or 0) == fails0, "the engine did not start (begin_fails)"
        print(f"\ndpmr: channel code {v.get('dpmr.run.cc')} (auto {v.get('dpmr.run.cc_auto')}) fit {v.get('dpmr.fit')} "
              f"state {v.get('state')}")
        assert radio.core().get("state") in ("idle", "rx")
    finally:
        if snap["vfo"] == "1":      # the VFO's mode is its own: restore() only drops a channel's mode for now
            radio.link.dmr_fields(mode=mode0)
        radio.restore(snap)
    radio.wait_for(lambda x: x.get("mode") == mode0 and x.get("dpmr.on") == "0", 3.0, sections=("core", "dpmr"),
                   what=f"mode {mode0} back, dPMR stopped")
    if mode0 == "dmr" and "DMR" in radio.features():
        radio.wait_for(lambda x: x.get("dmr.active") == "1", 3.0, sections=("dmr",), what="the DMR stack back")


@pytest.mark.feature("dpmr")
def test_dpmr_settings(radio):
    old = settings_of(dpmr_view(radio))
    try:
        radio.link.dpmr_settings_update(csf=True, cc=33, called=TEST_CALLED, own=TEST_OWN)
        v = radio.wait_for(lambda x: x.get("dpmr.called") == str(TEST_CALLED), 2.0, sections=("dpmr",),
                           what="settings taken")
        assert v.get("dpmr.csf") == "1" and v.get("dpmr.cc_set") == "1" and v.get("dpmr.cc") == "33" and \
            v.get("dpmr.own") == str(TEST_OWN)
        assert v.get("dpmr.cid") == str(old["cid"]), "a field not given changed"
    finally:
        radio.link.dpmr_settings(**old)
    radio.wait_for(lambda x: x.get("dpmr.called") == str(old["called"]), 2.0, sections=("dpmr",),
                   what="settings put back")


def dpmr_decode(job, cc):
    """dpmrtool's JSON lines for an rx job's disc stream, averaged down to at most 10 samples a symbol"""
    import dpmrtool
    pcm = job.pcm.get("disc")
    if not pcm:
        skip("bench", "the bench board sent no discriminator stream (the rx op's disc)")
    srate, full = None, None
    for st in (job.header or {}).get("streams", []):
        if st.get("name") == "disc":
            srate, full = st.get("rate", (job.header or {}).get("rate")), st.get("full")
    if not srate or not full:
        skip("bench", f"the bench board gave no rate or full scale for its disc stream: {job.header}")
    srate = int(round(float(srate)))
    k = -(-srate // (BAUD * 10))
    if k > 1:
        a = array.array("h", pcm[:len(pcm) // 2 * 2])
        pcm = array.array("h", (sum(a[i:i + k]) // k for i in range(0, len(a) - k + 1, k))).tobytes()
        srate //= k
    with tempfile.TemporaryDirectory() as tmp:
        raw = os.path.join(tmp, "disc.raw")
        with open(raw, "wb") as f:
            f.write(pcm)
        try:
            return dpmrtool.disc(raw, srate, cc=cc, full=full)
        except SystemExit as e:
            pytest.fail(f"dpmrtool: {e}")


def on_vfo(radio, hz, form, cc):
    """The VFO on hz in dPMR with a form of FORMS and channel code cc; the view once it runs"""
    L = radio.link
    L.vfo_set(hz)
    radio.wait_for(lambda x: x.get("rx_hz") == str(hz), what="VFO tuned")
    L.dpmr_settings(cc=cc, open=False, **FORMS[form])
    if radio.core().get("mode") != "dpmr":
        L.dmr_fields(mode="dpmr")
    return radio.wait_for(lambda x: x.get("mode") == "dpmr" and x.get("dpmr.on") == "1" and
                          x.get("dpmr.run.cc") == str(cc), READY_S, sections=("core", "dpmr"), what="dPMR on the VFO")


@pytest.mark.feature("dpmr")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_rx
@pytest.mark.parametrize("form", list(FORMS))
@pytest.mark.needs_switch("VFO")
def test_dpmr_tx_off_air(radio, sdr_bench, pytestconfig, form):
    import dpmrtool
    mhz = rig(pytestconfig, "dpmr-mhz")
    hz = round(mhz * 1e6)
    v = dpmr_view(radio)
    if (as_int(v.get("dpmr.fit")) or 0) & AIR_FIT_TX == 0:
        skip("no_hw", "the radio's air interface can't transmit dPMR")
    if not sdr_bench.can_fm_rx():
        skip("bench", f"the bench board {sdr_bench.api_rx} has no FM receive")
    old = settings_of(v)
    with radio.vfo_session():
        try:
            v0 = on_vfo(radio, hz, form, TEST_CC)
            assert v0.get("tx_hz") == str(hz), f"the VFO transmits on {v0.get('tx_hz')}, not {hz}"
            radio.lowest_power()
            with sdr_bench.lease():
                job = sdr_bench.fm_rx_start(mhz, PTT_S + 4, bw=16000, streams="disc")
                time.sleep(0.5)
                radio.ptt_for(PTT_S)
                radio.wait_for(lambda x: x.get("state") != "tx", timeout=3, what="TX ended")
                done = job.wait(PTT_S + 20)
            if done.get("gap_samples"):
                skip("bench", f"the bench board lost samples (gap_samples {done['gap_samples']})")
            v1 = radio.view(["dpmr"])
        finally:
            radio.link.dpmr_settings(**old)
    m = dpmrtool.summary(dpmr_decode(job, TEST_CC))
    print(f"\ndpmr off air ({form}): {dpmrtool.summary_text(m)}; syncs FS1 {m['fs1']} FS2 {m['fs2']} FS3 {m['fs3']}")
    own, called = addresses(form)
    assert m["calls"] == 1, f"{m['calls']} calls"
    assert m["headers"] == 1 and m["header_cc"] == TEST_CC, f"header channel code {m['header_cc']}, the radio's {TEST_CC}"
    assert not m["late"], "the call was joined late: its header was not read"
    assert m["own"] == own and m["called"] == called, \
        f"call {m['own']:#x} -> {m['called']:#x}, the radio's {own:#x} -> {called:#x}"
    want = PTT_S * 1000 / FRAME_MS
    assert m["frames"] >= want - MISSING_FRAMES, f"{m['frames']} frames in a {PTT_S} s over (about {want:.0f})"
    assert m["voice"] > 0, "no voice frames handed on"
    assert m["ends"] == 1, f"{m['ends']} end frames"
    assert m["crc_fail"] <= MAX_CRC_FAIL, f"{m['crc_fail']} header or control channel fields failed"
    assert m["dev_hz"] is not None, "no level fitted"
    nominal = DEV_HZ * dpmrtool.DEV_READS
    assert abs(m["dev_hz"] - nominal) <= DEV_TOL * nominal, \
        f"fitted outer level {m['dev_hz']:.0f} Hz, {nominal:.0f} for {DEV_HZ} Hz of deviation with the profile's pulse"
    grew = {k: (as_int(v1.get(f"dpmr.{k}")) or 0) - (as_int(v0.get(f"dpmr.{k}")) or 0) for k in ("tx_calls", "tx_underruns")}
    assert grew["tx_calls"] == 1, f"the radio counted {grew['tx_calls']} dPMR calls"
    assert grew["tx_underruns"] == 0, "the air ran dry during the call"


def rx_call(radio, sdr_bench, pytestconfig, form, sent_cc):
    """The VFO on --dpmr-mhz in dPMR (channel code TEST_CC) while the bench plays one call under sent_cc with the
    form's addresses. Returns the view's core and dpmr sections before and after"""
    import dpmrtool
    mhz = rig(pytestconfig, "dpmr-mhz")
    hz = round(mhz * 1e6)
    v = dpmr_view(radio)
    if (as_int(v.get("dpmr.fit")) or 0) & AIR_FIT_RX == 0:
        skip("no_hw", "the radio's air interface can't receive dPMR")
    old = settings_of(v)
    own, called = addresses(form)
    with radio.vfo_session():
        try:
            v0 = on_vfo(radio, hz, form, TEST_CC)
            with tempfile.TemporaryDirectory() as tmp, sdr_bench.lease():
                path = os.path.join(tmp, "call.dibits")
                try:
                    # The bench is the other station: it calls the radio's own address from the one the radio calls
                    dpmrtool.gen(path, cc=sent_cc, called=own, own=called, frames=RX_VOICE_FRAMES, lead=BAUD // 4,
                                 voice_file=speech_file(pytestconfig, "--ambe", 9))
                except SystemExit as e:
                    pytest.fail(f"dpmrtool: {e}")
                with open(path, "rb") as f:
                    data = f.read()
                n = len(data) * 4
                assert n <= FSK4_HEX_MAX, f"the call holds {n} symbols, past {FSK4_HEX_MAX}"
                tx = sdr_bench.tx_start("fsk4", mhz, None, air="nxdn", max_s=n / BAUD + 2, symbols=n, hex=data.hex(),
                                        shape=SHAPE, baud=BAUD, dev_hz=DEV_HZ, clip_hz=4064)
                tx.wait(n / BAUD + 30)
            time.sleep(0.6)
            v1 = radio.view(["core", "dpmr"])
        finally:
            radio.link.dpmr_settings(**old)
    keys = ("rx_calls", "frames", "voice", "voice_held", "hi_fail", "cch_fail", "cc_rejects", "fec_bits", "ends", "rx_chunks")
    print(f"\ndpmr from the bench ({form}, channel code {sent_cc}): "
          + ", ".join(f"{k} {v0.get('dpmr.' + k)}->{v1.get('dpmr.' + k)}" for k in keys
                      if v0.get("dpmr." + k) != v1.get("dpmr." + k)))
    return v0, v1


@pytest.mark.feature("dpmr")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.parametrize("form", list(FORMS))
@pytest.mark.needs_switch("VFO")
def test_dpmr_rx_from_bench(radio, sdr_bench, pytestconfig, form):
    v0, v1 = rx_call(radio, sdr_bench, pytestconfig, form, TEST_CC)
    own, called = addresses(form)

    def grew(k):
        return (as_int(v1.get("dpmr." + k)) or 0) - (as_int(v0.get("dpmr." + k)) or 0)
    assert grew("rx_calls") == 1, "no call received"
    assert v1.get("dpmr.src") == str(called) and v1.get("dpmr.dst") == str(own), \
        f"the call {v1.get('dpmr.src')} -> {v1.get('dpmr.dst')}, sent {called} -> {own}"
    assert v1.get("dpmr.played") == "1", "the call was not played"
    assert grew("voice") >= RX_VOICE_FRAMES - 16, f"{grew('voice')} voice frames of {RX_VOICE_FRAMES} handed on"
    assert grew("ends") == 1, f"{grew('ends')} end frames"


@pytest.mark.feature("dpmr")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.needs_switch("VFO")
def test_dpmr_rx_other_code(radio, sdr_bench, pytestconfig):
    v0, v1 = rx_call(radio, sdr_bench, pytestconfig, "cid", OTHER_CC)
    assert v1.get("dpmr.rx_calls") == v0.get("dpmr.rx_calls"), "a call of another channel code was taken"
    assert (as_int(v1.get("dpmr.cc_rejects")) or 0) > (as_int(v0.get("dpmr.cc_rejects")) or 0), \
        "no frame of the other channel code was seen: the bench's call did not arrive"
