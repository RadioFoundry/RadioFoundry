# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""YSF DN on the radio (docs/spec/ysf.md 5).

test_ysf_mode_switch: the channel on view becomes YSF by a temporary mode change (the debug link's mode request,
debuglink.md 3.8 op 31); the ysf view section must show the engine running (`ysf.on=1`, no new `begin_fails`).
Undoing the change brings the channel's own mode back with the engine stopped. Nothing is sent.

test_ysf_settings: the YSF DG-IDs (op 44, RAM only) round trip through the ysf view and are put back.

test_ysf_stored_channel (opt-in: --allow-codeplug-write; nothing is sent): the channel on view is made a stored YSF
channel over CPS (ysf-codeplug.md 2): its record the safe stand-in (DMR, receive only), a tag of kind 103 with no
system and receive only, transmit DG-ID STORED_TX_DGID and receive DG-ID STORED_RX_DGID. A settings area that is
erased is made new. The radio must read it back as that kind (`ch.kind=103`), run YSF on it (`mode=ysf`, `ysf.on=1`)
with the channel's DG-IDs, not the settings' (`ysf.run.*`), and drop it again once the backup is written back.

test_ysf_tx_off_air (opt-in: --allow-rf --allow-service-stop --ysf-mhz MHz; the radio transmits, the bench only
receives): the VFO on --ysf-mhz in YSF at the lowest power, transmit DG-ID TEST_DGID, keys for PTT_S through the
debug link while the bench's 4FSK receiver (the rx op, mode fsk4: 4800 baud, root raised cosine, the frame sync
D471C9634D as its 20-symbol sync) slices it. tools/bench/ysftool.py (the firmware's own framer and call layer, built
for the host) decodes the symbols. Pass criteria:
- one call from the radio's callsign (`ysf.callsign`) and radio ID (`ysf.rid`), DG-ID TEST_DGID, DN voice;
- at least as many frames as the over's length gives, less MISSING_FRAMES (100 ms a frame);
- voice frames handed on; at most MAX_FICH_FAIL FICH failures;
- on the radio: ysf.tx_calls one more, no ysf.tx_underruns.
Skipped where the radio's air interface can't transmit YSF (`ysf.fit` without TX) or the radio has no callsign
(`ysf.callsign` empty: PTT is refused, ysf.md 5.2). Parametrized by what PTT sends: [dn] DN (DT 2), [vw] VW (DT 3,
ysf.md 5.5: the full-rate vocoder encodes the mic; `ysf.vw_tx_encoded` grows, no `ysf.vw_tx_dropped`).

test_ysf_tx_position (opt-in as test_ysf_tx_off_air): the position source set to the computer, Send in YSF calls on
and no ambiguity (put back afterwards), the radio given a fix over the debug link's NMEA (the host half of the position
service), then a DN over: the bench's decode must show the call's position (DCH FN 6 and 7, ysf.md 4.2) within
POS_TOL degrees of the fix. Skipped in a build without the host half (`pos.host_built=0`).

test_ysf_rx_from_bench[dn|vw|vd1|dn_pos] (opt-in: --allow-rf --allow-service-stop --ysf-mhz MHz --callsign CALL; the
bench transmits, the radio only receives): the VFO on --ysf-mhz in YSF hearing every DG-ID while the bench plays one
call ysftool.py gen writes from the firmware's own code: --callsign as the caller, DG-ID TEST_DGID, RX_VOICE_FRAMES
voice frames. [dn] DN, [vw] VW, [vd1] V/D mode 1 (received only, ysf.md 3.6), [dn_pos] DN with the position POS.
The radio must count one call from the callsign with that DG-ID, play it, and take the voice frames on its path
(DN and V/D mode 1: the DMR side's, `ysf.voice`; VW: the full-rate one, `ysf.vw`) with no bad frames (VW: none
concealed either, as every frame the bench sends has a valid pitch code), and with [dn_pos] show the position
(`ysf.gps_lat`, `ysf.gps_lon`).
"""
import contextlib
import os
import tempfile
import json
import time

import pytest

from rfoundry_hil import as_int, skip
from hil_config import rig

AIR_FIT_RX, AIR_FIT_TX = 0x1, 0x2
PTT_S = 3.0
FRAME_MS = 100.0
MISSING_FRAMES = 4      # the bench receiver's sync takes a frame or two, the header and terminator end it
MAX_FICH_FAIL = 1
TEST_DGID = 23
YSF_SYNC = "D471C9634D"     # the frame sync, 20 symbols (ysf.md 2)
SYNC_LEN = 20
BAUD, DEV_HZ = 4800, 2700   # ysf_air_mode: 4800 symbols/s, outer deviation
FSK4_HEX_MAX = 8192         # symbols the bench takes in the request itself (fsk4_bench.py)
RX_VOICE_FRAMES = 40        # a call the bench plays: 8 communications frames
RX_POS_FRAMES = 70          # ... with a position: FN 0 to 7, then 0 to 5, so the position (FN 6 and 7) shows for 600 ms
                            # before the call ends, and the call (17 frames with preamble, header and terminator) still
                            # fits FSK4_HEX_MAX
RX_LATE = 10                # voice frames of the call's start a receiver may miss while its sync settles
POS = (33.7490, -84.3880)   # the bench caller's position (a test value)
POS_TOL = 1e-4              # degrees: the position message carries 1e-7 degree less its own rounding (ysf-app.md 3)
TX_KINDS = {"dn": 2, "vw": 3}   # what PTT sends -> its DT


def ysf_view(radio):
    radio.go_home()
    if radio.core().get("hotspot") == "1":
        skip("state", "the radio is in hotspot mode")
    v = radio.view(["ysf"])
    if v.get("ysf.built") != "1":
        skip("not_built", "built without CONFIG_YSF")
    if (as_int(v.get("ysf.fit")) or 0) & (AIR_FIT_RX | AIR_FIT_TX) == 0:
        skip("no_hw", "the radio's air interface doesn't carry YSF")
    return v


def settings_of(v):
    return {"tx_dgid": int(v["ysf.tx_dgid"]), "rx_dgid": int(v["ysf.rx_dgid"]), "vw": v.get("ysf.tx_vw") == "1"}


@pytest.mark.feature("ysf")
def test_ysf_mode_switch(radio):
    v = ysf_view(radio)
    snap = radio.snapshot()
    mode0 = radio.core().get("mode")
    if mode0 == "ysf":
        skip("state", "the channel is YSF already")
    fails0 = as_int(v.get("ysf.begin_fails")) or 0
    try:
        radio.link.dmr_fields(mode="ysf")
        try:
            v = radio.wait_for(lambda x: x.get("mode") == "ysf" and x.get("ysf.on") == "1", 3.0,
                               sections=("core", "ysf"), what="YSF running on the channel")
        except AssertionError:
            v = radio.view(["core", "ysf"])
            if v.get("mode") != "ysf":
                skip("state", f"the radio kept mode {v.get('mode')} (a listen-only band, or the VFO without "
                              "both modes)")
            raise
        assert (as_int(v.get("ysf.begin_fails")) or 0) == fails0, "the engine did not start (begin_fails)"
        print(f"\nysf: DG-ID {v.get('ysf.run.tx_dgid')}/{v.get('ysf.run.rx_dgid')} fit {v.get('ysf.fit')} "
              f"callsign {v.get('ysf.callsign') or '-'} state {v.get('state')}")
        assert radio.core().get("state") in ("idle", "rx")
    finally:
        if snap["vfo"] == "1":      # the VFO's mode is its own: restore() only drops a channel's mode for now
            radio.link.dmr_fields(mode=mode0)
        radio.restore(snap)
    radio.wait_for(lambda x: x.get("mode") == mode0 and x.get("ysf.on") == "0", 3.0, sections=("core", "ysf"),
                   what=f"mode {mode0} back, YSF stopped")
    if mode0 == "dmr" and "DMR" in radio.features():
        radio.wait_for(lambda x: x.get("dmr.active") == "1", 3.0, sections=("dmr",), what="the DMR stack back")


@pytest.mark.feature("ysf")
def test_ysf_settings(radio):
    old = settings_of(ysf_view(radio))
    try:
        radio.link.ysf_settings_update(tx_dgid=12, rx_dgid=34)
        v = radio.wait_for(lambda x: x.get("ysf.rx_dgid") == "34", 2.0, sections=("ysf",), what="settings taken")
        assert v.get("ysf.tx_dgid") == "12", v
        radio.link.ysf_settings_update(rx_dgid=0)
        v = radio.wait_for(lambda x: x.get("ysf.rx_dgid") == "0", 2.0, sections=("ysf",), what="one field changed")
        assert v.get("ysf.tx_dgid") == "12", "a field not given changed"
    finally:
        radio.link.ysf_settings(**old)
    radio.wait_for(lambda x: x.get("ysf.tx_dgid") == str(old["tx_dgid"]) and
                   x.get("ysf.rx_dgid") == str(old["rx_dgid"]), 2.0, sections=("ysf",), what="settings put back")


# --- A stored YSF channel (ysf-codeplug.md 2, channel-modes.md 2) ---

KIND_YSF = 103
KEY_CH_TAG = 0x0400         # codeplug-settings.md 3: channel tags, 0x0400 + channel - 1
STORED_TX_DGID = 17
STORED_RX_DGID = 42


def make_ysf(img, number):
    """Channel number of img made a stored YSF channel, receive only: the stand-in record, then its tag"""
    import cps_client
    from test_p25 import area_with, name_check
    from test_nxdn import new_area
    _, a = cps_client.channel_addr(number)
    img[a + 0x18] = 1                   # DMR
    img[a + 0x33] |= 0x04               # receive only: the stand-in, whatever the tag allows
    tag = bytes([KIND_YSF, 0xFF]) + name_check(img[a:a + 16]).to_bytes(2, "little") + bytes([0])
    lo, hi = cps_client.SETTINGS_AREA
    area = img[lo:hi]
    if cps_client.area_state(area) != "valid":
        area = new_area(hi - lo)
    img[lo:hi] = area_with(area, KEY_CH_TAG + number - 1, tag + bytes([STORED_TX_DGID, STORED_RX_DGID]))


@pytest.mark.feature("ysf")
@pytest.mark.codeplug_write
def test_ysf_stored_channel(radio, backup_dir):
    old = settings_of(ysf_view(radio))
    if "YSF" not in radio.features():
        skip("not_built", "YSF isn't in the radio's feature list")
    import cps_client
    from test_cps import codeplug_edited, pick_channel, read_backup
    regions = cps_client.REGIONS["radio"]      # with the settings area, where the tag goes
    probe, _ = read_backup(radio, backup_dir, "ysfprobe", regions)
    lo, hi = cps_client.SETTINGS_AREA
    if cps_client.area_state(probe[lo:hi]) != "valid":
        skip("state", "the codeplug settings area isn't valid: the restore couldn't take the tag back")
    core = radio.core()
    number = pick_channel(radio, probe)
    if core.get("vfo") == "1" or number != as_int(core.get("channel_number"), 0):
        skip("state", "the radio isn't on a stored channel")
    if core.get("am") == "1" or core.get("bcast") == "1":
        skip("state", "the channel is in a listen-only band: no YSF there")
    with codeplug_edited(radio, backup_dir, lambda img: make_ysf(img, number), "ysf", regions):
        v = radio.wait_for(lambda x: x.get("ch.kind") == str(KIND_YSF) and x.get("ysf.on") == "1", 5.0,
                           sections=("core", "channel", "ysf"), what="the stored YSF channel running")
        assert v.get("mode") == "ysf", v
        assert v.get("ysf.run.tx_dgid") == str(STORED_TX_DGID), v
        assert v.get("ysf.run.rx_dgid") == str(STORED_RX_DGID), v
        assert settings_of(v) == old, "the channel's DG-IDs went into the settings"
    radio.wait_for(lambda x: x.get("ch.kind") == "0" and x.get("ysf.on") != "1", 5.0,
                   sections=("core", "channel", "ysf"), what="the channel back as it was, YSF stopped")


# --- Transmit, decoded off air ---

def ysf_decode(job, done=None):
    """ysftool's JSON lines for an fsk4 rx job's records; done (the job's last record) says why there are none"""
    import ysftool
    recs = [r for r in job.records if any(isinstance(r.get(k), (str, dict)) for k in ("dibits", "syms", "symbols"))]
    if not recs:
        what = (done or {}).get("summary")
        if what and what.get("carrier") is False and not what.get("keyings"):
            raise AssertionError(f"the bench board heard no carrier while the radio keyed: {what}")
        skip("bench", f"the bench board sent no symbols (the fsk4 rx op's records): {what}")
    with tempfile.TemporaryDirectory() as tmp:
        path = os.path.join(tmp, "rx.jsonl")
        with open(path, "w") as f:
            for r in job.records:
                f.write(json.dumps({"rec": r}) + "\n")
        try:
            return ysftool.decode(path, records=True)
        except SystemExit as e:
            pytest.fail(f"ysftool: {e}")


@pytest.mark.feature("ysf")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_rx
@pytest.mark.needs_switch("VFO")
@pytest.mark.parametrize("kind", list(TX_KINDS))
def test_ysf_tx_off_air(radio, sdr_bench, pytestconfig, kind):
    lines, stats, v0, grew = tx_over(radio, sdr_bench, pytestconfig, vw=kind == "vw")
    calls = [x for x in lines if x["ev"] in ("call_start", "call_update")]
    assert sum(1 for x in lines if x["ev"] == "call_start") == 1, f"not one call: {calls}"
    last = calls[-1]
    assert last["src"] == v0.get("ysf.callsign") and last["src_id"] == v0.get("ysf.rid"), last
    assert last["dgid"] == TEST_DGID and last["dt"] == TX_KINDS[kind], last
    want = int(PTT_S * 1000 / FRAME_MS) - MISSING_FRAMES
    assert stats["call"]["frames"] >= want, f"{stats['call']['frames']} frames, want {want} or more"
    if kind == "vw":
        assert stats["vw_out"] > 0, "no VW voice frames handed on"
        assert grew["vw_tx_encoded"] > 0 and grew["vw_tx_dropped"] == 0, grew
    else:
        assert stats["voice_out"] > 0, "no voice frames handed on"
    assert stats["call"]["fich_fail"] <= MAX_FICH_FAIL, stats
    assert grew["tx_calls"] == 1 and grew["tx_underruns"] == 0, grew


@pytest.mark.feature("ysf")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_rx
@pytest.mark.needs_switch("VFO")
def test_ysf_tx_position(radio, sdr_bench, pytestconfig):
    import rfoundry_gps
    from rfoundry_debug import APRS_POS_SRCS
    fix = {"lat": POS[0] + 0.01, "lon": POS[1] - 0.01, "alt_m": 300.0, "sats": 8, "hdop": 0.9}
    if radio.view(["aprs"]).get("pos.host_built") != "1":
        skip("not_built", "the radio takes no position from the computer (CONFIG_POSITION_HOST)")
    s0 = radio.view(["aprs_set"])

    def give_fix():
        fix["utc"] = int(time.strftime("%H%M%S", time.gmtime()))
        for s in rfoundry_gps.fix_to_nmea(fix).splitlines():
            radio.link.aprs_nmea(s.strip())
        radio.wait_for(lambda x: x.get("pos.src") == "host" and x.get("ysf.run.tx_gps") == "1", 4.0,
                       sections=("aprs", "ysf"), what="the computer's position going out with the next DN call")

    # Auto would send a GPS fix or the saved position ahead of the computer's, and an ambiguity would blur it
    L = radio.link
    try:
        L.aprs_set("pos_src", APRS_POS_SRCS["host"])
        L.aprs_set("ambiguity", 0)
        L.aprs_set("ysf_gps", 1)
        lines, stats, v0, grew = tx_over(radio, sdr_bench, pytestconfig, vw=False, before=give_fix)
    finally:
        L.aprs_set("ysf_gps", as_int(s0.get("set.ysf_gps")) or 0)
        L.aprs_set("ambiguity", as_int(s0.get("set.pos_ambiguity")) or 0)
        L.aprs_set("pos_src", as_int(s0.get("set.aprs_pos_src")) or 0)
    calls = [x for x in lines if x["ev"] in ("call_start", "call_update")]
    print(f"position sent: {fix['lat']:.5f} {fix['lon']:.5f}; heard: "
          f"{[(x['lat'], x['lon']) for x in calls if x['pos']][-1:]}")
    pos = [x for x in calls if x["pos"]]
    assert pos, f"no position in the call: {calls[-1:] or stats}"
    assert abs(pos[-1]["lat"] - fix["lat"]) < POS_TOL and abs(pos[-1]["lon"] - fix["lon"]) < POS_TOL, pos[-1]
    assert grew["tx_calls"] == 1, grew


@contextlib.contextmanager
def ysf_on_vfo(radio, v, hz, tx_dgid, rx_dgid, vw=False):
    """The VFO on hz in YSF, sending DG-ID tx_dgid (VW when vw, else DN) and hearing rx_dgid; yields the view (core,
    ysf, ysf_rx) once that runs. v: ysf_view's, whose settings are put back afterwards. VW asked of a radio whose
    vocoder lends no memory for it skips (ysf.md 5.5)"""
    old = settings_of(v)
    want = {"mode": "ysf", "ysf.on": "1", "ysf.run.tx_dgid": str(tx_dgid), "ysf.run.rx_dgid": str(rx_dgid),
            "ysf.run.tx_vw": "1" if vw else "0"}
    with radio.vfo_session():
        L = radio.link
        try:
            L.vfo_set(hz)
            radio.wait_for(lambda x: x.get("rx_hz") == str(hz), what="VFO tuned")
            L.ysf_settings(tx_dgid=tx_dgid, rx_dgid=rx_dgid, vw=vw)
            if radio.core().get("mode") != "ysf":
                L.dmr_fields(mode="ysf")
            try:
                v0 = radio.wait_for(lambda x: all(x.get(k) == w for k, w in want.items()), 3.0,
                                    sections=("core", "ysf", "ysf_rx"), what="YSF on the VFO")
            except AssertionError:
                x = radio.view(["ysf"])
                if vw and x.get("ysf.tx_vw") == "1" and x.get("ysf.run.tx_vw") == "0" and \
                        x.get("ysf.run.tx_dgid") == str(tx_dgid):
                    skip("no_hw", "the radio sends DN only: its vocoder lends no memory for VW (ysf.md 5.5)")
                raise
            yield v0
        finally:
            L.ysf_settings(**old)


def tx_over(radio, sdr_bench, pytestconfig, vw, before=None):
    """The VFO on --ysf-mhz in YSF at the lowest power sending DN (or VW) with DG-ID TEST_DGID, keyed for PTT_S while
    the bench's 4FSK receiver slices it; before(), when given, runs once YSF runs, ahead of the PTT. Returns (ysftool's
    lines for it, its stats line, the view before, the radio's counters' growth)"""
    mhz = rig(pytestconfig, "ysf-mhz")
    hz = round(mhz * 1e6)
    v = ysf_view(radio)
    if (as_int(v.get("ysf.fit")) or 0) & AIR_FIT_TX == 0:
        skip("no_hw", "the radio's air interface can't transmit YSF")
    if not v.get("ysf.callsign"):
        skip("state", "the radio has no YSF callsign: PTT is refused (ysf.md 5.2)")
    if not sdr_bench.can_fsk4_rx():
        skip("bench", f"the bench board {sdr_bench.api_rx} has no 4FSK receive")
    with ysf_on_vfo(radio, v, hz, TEST_DGID, 0, vw) as v0:
        assert v0.get("tx_hz") == str(hz), f"the VFO transmits on {v0.get('tx_hz')}, not {hz}"
        radio.lowest_power()
        if before is not None:
            before()
        v0.update(radio.view(["ysf", "ysf_rx"]))
        with sdr_bench.lease():
            job = sdr_bench.fsk4_rx_start(mhz, PTT_S + 4, baud=BAUD, shape="rrc", sync=YSF_SYNC,
                                          sync_len=SYNC_LEN, nominal_dev_hz=DEV_HZ)
            time.sleep(0.5)
            radio.ptt_for(PTT_S)
            radio.wait_for(lambda x: x.get("state") != "tx", timeout=3, what="TX ended")
            done = job.wait(PTT_S + 20)
        v1 = radio.view(["ysf", "ysf_rx"])
    grew = {k: (as_int(v1.get(f"ysf.{k}")) or 0) - (as_int(v0.get(f"ysf.{k}")) or 0)
            for k in ("tx_calls", "tx_underruns", "vw_tx_encoded", "vw_tx_dropped")}
    lines = ysf_decode(job, done)
    stats = next(x for x in lines if x["ev"] == "stats")
    print(f"\nysf tx ({'VW' if vw else 'DN'}): radio {grew}; bench {done.get('summary')}; decoded {stats}")
    return lines, stats, v0, grew


# --- Receive, from the bench ---

RX_KINDS = {"dn": ("dn", None), "vw": ("vw", None), "vd1": ("vd1", None), "dn_pos": ("dn", POS)}    # kind, position


@pytest.mark.feature("ysf")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.needs_switch("VFO")
@pytest.mark.parametrize("variant", list(RX_KINDS))
def test_ysf_rx_from_bench(radio, sdr_bench, pytestconfig, variant):
    import ysftool
    kind, pos = RX_KINDS[variant]
    frames = RX_POS_FRAMES if pos else RX_VOICE_FRAMES
    mhz = rig(pytestconfig, "ysf-mhz")
    call = rig(pytestconfig, "callsign").upper()
    hz = round(mhz * 1e6)
    v = ysf_view(radio)
    if (as_int(v.get("ysf.fit")) or 0) & AIR_FIT_RX == 0:
        skip("no_hw", "the radio's air interface can't receive YSF")
    with ysf_on_vfo(radio, v, hz, 0, 0) as v0:
        with tempfile.TemporaryDirectory() as tmp, sdr_bench.lease():
            path = os.path.join(tmp, "call.dibits")
            try:
                ysftool.gen(path, call, TEST_DGID, frames, kind, pos)
            except SystemExit as e:
                pytest.fail(f"ysftool: {e}")
            with open(path, "rb") as f:
                data = f.read()
            n = len(data) * 4
            assert n <= FSK4_HEX_MAX, f"the call holds {n} symbols, past {FSK4_HEX_MAX}"
            tx = sdr_bench.tx_start("fsk4", mhz, None, max_s=n / BAUD + 2, symbols=n, hex=data.hex(), shape="rrc",
                                    baud=BAUD, dev_hz=DEV_HZ, clip_hz=4064)
            # The call's flags (played, VW) and the caller's position show while it is heard only: the last view
            # during the call that has it. The ysf section alone holds them, so each poll is one quick request
            heard = {}
            end = time.monotonic() + n / BAUD + 1.0
            while time.monotonic() < end and not tx.over.is_set():
                x = radio.view(["ysf"])
                if x.get("ysf.rx") == "1":
                    heard = x
                time.sleep(0.1)
            tx.wait(n / BAUD + 30)
        time.sleep(0.6)
        v1 = radio.view(["core", "ysf", "ysf_rx"])
    keys = ("rx_calls", "frames", "voice", "voice_held", "fich_fail", "csd_fail", "dch_fail", "fec_bits", "vch_fixed",
            "vw", "vw_bits", "vw_bad", "vw_frames", "vw_concealed", "vd1", "vd1_bits", "vd1_bad", "voice_switches",
            "voice_waits")
    d = {k: (as_int(v1.get("ysf." + k)) or 0) - (as_int(v0.get("ysf." + k)) or 0) for k in keys}
    print(f"\nysf {variant} from the bench: " + ", ".join(f"{k} +{x}" for k, x in d.items() if x) +
          f"; src {v1.get('ysf.src')} dgid {v1.get('ysf.dgid')}; during the call: played {heard.get('ysf.played')} "
          f"rx_vw {heard.get('ysf.rx_vw')} not_dn {heard.get('ysf.not_dn')} gps {heard.get('ysf.gps')} "
          f"{heard.get('ysf.gps_lat')} {heard.get('ysf.gps_lon')}")
    if kind == "vw" and heard.get("ysf.not_dn") == "1":
        skip("no_hw", "the radio shows VW calls without playing them: its vocoder lends no memory for VW (ysf.md 5.5)")
    assert d["rx_calls"] == 1, f"{d['rx_calls']} calls received, sent one"
    assert v1.get("ysf.src") == call, f"the caller {v1.get('ysf.src')!r}, sent {call}"
    assert v1.get("ysf.dgid") == str(TEST_DGID), f"DG-ID {v1.get('ysf.dgid')}, sent {TEST_DGID}"
    assert heard, "the radio never showed the call as heard (ysf.rx) while the bench sent it"
    assert heard.get("ysf.played") == "1", "the call wasn't played"
    assert heard.get("ysf.not_dn") == "0", "the call is shown as one the radio can't play"
    assert d["fich_fail"] <= MAX_FICH_FAIL, d
    want = frames - RX_LATE
    if kind == "vw":
        assert heard.get("ysf.rx_vw") == "1", "the call isn't shown as VW"
        assert d["vw"] >= want, f"{d['vw']} VW voice frames, sent {frames}"
        assert d["vw_bad"] == 0, d
        # Every frame the bench sends carries a valid pitch code: a concealed one is late or refused by the radio
        assert d["vw_concealed"] == 0, f"{d['vw_concealed']} VW frames concealed: {d}"
    elif kind == "vd1":
        assert d["vd1"] >= want, f"{d['vd1']} V/D mode 1 voice frames, sent {frames}"
        assert d["vd1_bad"] == 0, d
    else:
        assert d["voice"] >= want, f"{d['voice']} DN voice frames, sent {frames}"
    if pos is not None:
        assert heard.get("ysf.gps") == "1", "no position shown for the caller"
        lat, lon = float(heard["ysf.gps_lat"]), float(heard["ysf.gps_lon"])
        assert abs(lat - pos[0]) < POS_TOL and abs(lon - pos[1]) < POS_TOL, f"position {lat} {lon}, sent {pos}"
