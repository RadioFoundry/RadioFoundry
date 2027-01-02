# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""YSF DN on the radio (docs/spec/ysf.md 5).

test_ysf_mode_switch: the channel on view becomes YSF by a temporary mode change (the debug link's mode request,
debuglink.md 3.8 op 31); the ysf view section must show the engine running (`ysf.on=1`, no new `begin_fails`).
Undoing the change brings the channel's own mode back with the engine stopped. Nothing is sent.

test_ysf_settings: the YSF DG-IDs (op 45, RAM only) round trip through the ysf view and are put back.

test_ysf_stored_channel (opt-in: --allow-codeplug-write; nothing is sent): the HIL zone's DMR channel is made a stored
YSF channel over the fast codeplug protocol (ysf-codeplug.md 2): its record the safe stand-in (DMR, receive only), a tag of kind 103 with no
system and receive only, transmit DG-ID STORED_TX_DGID and receive DG-ID STORED_RX_DGID. A settings area that is
erased is made new. The radio must read it back as that kind (`ch.kind=103`), run YSF on it (`mode=ysf`, `ysf.on=1`)
with the channel's DG-IDs, not the settings' (`ysf.run.*`), and drop it again once the edit is taken back.

test_ysf_copy_to_vfo (opt-in: --allow-codeplug-write; nothing is sent): the same stored YSF channel, copied to the VFO
(RADIO op 32). The VFO must open in YSF on the channel's receive frequency and run the channel's DG-IDs, now the YSF
settings. The settings and the VFO's frequency, mode, tones, bandwidth and power are put back (skipped when the VFO
has an SFR role, which the copy clears).

test_ysf_channel_saved_in_use (opt-in: --allow-codeplug-write; nothing is sent): the HIL zone's DMR channel made a
stored YSF channel that may transmit, selected, then saved from the radio's channel editor with a new transmit DG-ID
(SAVED_TX_DGID). After the save it must still be that kind, run YSF with the new DG-ID and not be receive only
(`ch.rx_only=0`), without being selected again.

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
voice frames of the test speech (--ambe; VW --imbe), so a listener hears words. [dn] DN, [vw] VW, [vd1] V/D mode 1 (received only, ysf.md 3.6), [dn_pos] DN with the position POS.
The radio must count one call from the callsign with that DG-ID, play it, and take the voice frames on its path
(DN and V/D mode 1: the DMR side's, `ysf.voice`; VW: the full-rate one, `ysf.vw`) with no bad frames (VW: none
concealed either, as every frame the bench sends has a valid pitch code), and with [dn_pos] show the position
(`ysf.gps_lat`, `ysf.gps_lon`).

test_ysf_stored_channel_tx (opt-in: --allow-rf --allow-service-stop --allow-codeplug-write --ysf-mhz MHz): the channel
on view made a stored YSF channel as test_ysf_stored_channel's, but simplex on --ysf-mhz with the tag's transmit flag
(the record stays the receive-only stand-in), then an over of PTT_S at the lowest power decoded off air. Pass criteria
as test_ysf_tx_off_air's, with the channel's transmit DG-ID STORED_TX_DGID.

test_ysf_tx_refused_no_codec (opt-in: --allow-rf --ysf-mhz MHz; runs only on firmware without the DMR voice codec,
dmr.codec=0): DN on the VFO, PTT held 2 s: the radio must never key, say why (`tx_deny=no_codec`: DN's voice is the
DMR vocoder's) and count no call.

test_ysf_rx_speech (opt-in as test_ysf_rx_from_bench, --ambe FILE): a DN call whose voice frames are speech, the first
SPEECH_FRAMES frames of tests/data/voice/test_transmission.ambe. Pass criteria: one call played, the DN voice frames
less RX_LATE; then, unless the modem plays the voice itself (dmr.modem_voice=1), as test_nxdn_rx_speech's on the voice
path: the frames into it, none silent, bad, lost or overflowed, the decoded PCM peaking at PEAK_MIN or more, and the
speaker FIFO without gaps where the radio uses one.

test_ysf_scan_from_bench[zone|dual] (opt-in: --allow-rf --allow-service-stop --allow-codeplug-write --ysf-mhz MHz
--callsign CALL): the channel on view made a stored YSF channel on --ysf-mhz, a zone scan or dual watch with the next
channel started, and the bench keys a DN call to the channel's receive DG-ID, repeated for SCAN_KEY_S, up to
SCAN_CALLS times (more for a zone scan): the scan must hold on that channel.

test_ysf_room_command_tx (opt-in as test_ysf_tx_off_air): on the VFO in YSF, # on Home opens the Rooms page and OK on
Refresh asks the node where it is (ysf.md 9) while the bench decodes. Pass criteria: the radio counts one command, a
status request (`ysf.wx_asked`, `ysf.wx_asked_cmd=0`), and the bench hears one data transmission (DT 1) from the
radio's callsign and radio ID, with two data frames or more and no FICH failure. A node's answer isn't checked here.
"""
import contextlib
import os
import tempfile
import json
import time

import pytest

from rfoundry_hil import as_int, counter_deltas, scan_calls, skip, speech_file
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
DT_DATA = 1                 # FICH DT: data at full rate, a room command (ysf.md 9.1)
VCH_PER_FRAME = 5           # DN voice frames in a communications frame (ysf.md 4.1)
SPEECH_FRAMES = 70          # voice frames of the recording a call carries: as RX_POS_FRAMES, the most FSK4_HEX_MAX holds
PEAK_MIN = 1000             # decoded speech peaks at thousands (test_dmr_voice.py)
FIFO_GAPS_MAX = 2           # silent chunks (4 ms each) the speaker FIFO may get in a call: none expected once primed
SCAN_CALLS = 4              # keyings the bench sends while the scan comes round to the YSF channel (a zone scan: more,
                            # rfoundry_hil.scan_calls)
SCAN_KEY_S = 8.0            # each repeats the call this long: a round of a 16-channel zone with two probes takes 5-6 s
ROOM_ASK_S = 3.0            # a room command's transmission (about 500 ms) and the end of the bench's recording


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
SAVED_TX_DGID = 21          # typed over it in the channel editor (test_ysf_channel_saved_in_use)


def make_ysf(img, number, tx_hz=None):
    """Channel number of img made a stored YSF channel: the stand-in record, then its tag. Receive only on the
    record's frequencies, or with tx_hz a simplex channel there that transmits"""
    import cps_client
    from test_p25 import area_with, bcd_hz, name_check
    from test_nxdn import new_area
    _, a = cps_client.channel_addr(number)
    img[a + 0x18] = 1                   # DMR
    img[a + 0x33] |= 0x04               # receive only: the stand-in, whatever the tag allows
    if tx_hz is not None:
        img[a + 0x10:a + 0x14] = img[a + 0x14:a + 0x18] = bcd_hz(tx_hz)
    tag = bytes([KIND_YSF, 0xFF]) + name_check(img[a:a + 16]).to_bytes(2, "little") \
        + bytes([0x01 if tx_hz is not None else 0])     # flag bit 0: transmit allowed
    lo, hi = cps_client.SETTINGS_AREA
    area = img[lo:hi]
    if cps_client.area_state(area) != "valid":
        area = new_area(hi - lo)
    img[lo:hi] = area_with(area, KEY_CH_TAG + number - 1, tag + bytes([STORED_TX_DGID, STORED_RX_DGID]))


@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("ysf")
@pytest.mark.codeplug_write
def test_ysf_stored_channel(radio):
    old = settings_of(ysf_view(radio))
    if "YSF" not in radio.features():
        skip("not_built", "YSF isn't in the radio's feature list")
    import cps_client
    from test_cps import stored_channel
    probe = radio.codeplug_read()
    lo, hi = cps_client.SETTINGS_AREA
    if cps_client.area_state(probe[lo:hi]) != "valid":
        skip("state", "the codeplug settings area isn't valid: the edit couldn't be taken back")
    number = stored_channel(radio, probe)
    core = radio.core()
    if core.get("am") == "1" or core.get("bcast") == "1":
        skip("state", "the channel is in a listen-only band: no YSF there")
    kind0 = radio.view(["channel"]).get("ch.kind")   # the HIL channel's kind, back after the edit
    with radio.hil_edit(lambda img: make_ysf(img, number)):
        v = radio.wait_for(lambda x: x.get("ch.kind") == str(KIND_YSF) and x.get("ysf.on") == "1", 5.0,
                           sections=("core", "channel", "ysf"), what="the stored YSF channel running")
        assert v.get("mode") == "ysf", v
        assert v.get("ysf.run.tx_dgid") == str(STORED_TX_DGID), v
        assert v.get("ysf.run.rx_dgid") == str(STORED_RX_DGID), v
        assert settings_of(v) == old, "the channel's DG-IDs went into the settings"
    radio.wait_for(lambda x: x.get("ch.kind") == kind0 and x.get("ysf.on") != "1", 5.0,
                   sections=("core", "channel", "ysf"), what="the channel back as it was, YSF stopped")


@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("ysf")
@pytest.mark.feature("vfo")
@pytest.mark.codeplug_write
def test_ysf_copy_to_vfo(radio):
    """Copy to VFO on a stored YSF channel (dmr-voice.md 2.2): the VFO opens in YSF on the channel's receive frequency
    and runs its DG-IDs, which become the YSF settings. The settings and the VFO are put back afterwards."""
    old = settings_of(ysf_view(radio))
    if "VFO" not in radio.features():
        skip("not_built", "built without the VFO")
    import cps_client
    from test_cps import stored_channel
    probe = radio.codeplug_read()
    lo, hi = cps_client.SETTINGS_AREA
    if cps_client.area_state(probe[lo:hi]) != "valid":
        skip("state", "the codeplug settings area isn't valid: the edit couldn't be taken back")
    with radio.vfo_session():
        # The copy writes the channel's bandwidth, power and SFR role into the VFO: those are put back too
        vfo0 = radio.view(["core", "channel", "dmr"])
        if vfo0.get("dmr.sfr_role", "0") != "0":
            skip("state", "the VFO has an SFR role, which the copy would clear")
        number = stored_channel(radio, probe)
        try:
            with radio.hil_edit(lambda img: make_ysf(img, number)):
                ch = radio.wait_for(lambda x: x.get("ch.kind") == str(KIND_YSF) and x.get("ysf.on") == "1", 5.0,
                                    sections=("core", "channel", "ysf"), what="the stored YSF channel running")
                radio.link.vfo_copy()
                v = radio.wait_for(lambda x: x.get("vfo") == "1" and x.get("ysf.on") == "1", 5.0,
                                   sections=("core", "ysf"), what="the VFO open, running YSF")
                assert v.get("mode") == "ysf" and v.get("rx_hz") == ch.get("rx_hz"), \
                    f"the VFO is {v.get('mode')} on {v.get('rx_hz')} Hz, not ysf on {ch.get('rx_hz')}"
                assert (v.get("ysf.run.tx_dgid"), v.get("ysf.run.rx_dgid")) == \
                    (str(STORED_TX_DGID), str(STORED_RX_DGID)), v
                assert settings_of(v)["tx_dgid"] == STORED_TX_DGID and settings_of(v)["rx_dgid"] == STORED_RX_DGID, \
                    "the channel's DG-IDs didn't become the settings the VFO runs on"
        finally:
            radio.link.ysf_settings(**old)
            L = radio.link
            if radio.core().get("vfo") != "1":
                L.vfo(True)
                radio.wait_for(lambda x: x.get("vfo") == "1", what="the VFO")
            L.bandwidth(vfo0.get("ch.bw") == "25k")
            L.power_level(int(vfo0["power"]))
            radio.wait_for(lambda x: x.get("ch.bw") == vfo0.get("ch.bw") and x.get("power") == vfo0["power"],
                           sections=("core", "channel"), what="the VFO's bandwidth and power back")
    radio.wait_for(lambda x: settings_of(x) == old, 2.0, sections=("ysf",), what="the YSF settings put back")


@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("ysf")
@pytest.mark.feature("channel_edit")
@pytest.mark.needs_switch("YSF", "CHANNEL_EDIT")    # each feature without the other's switch: the skip is excused
@pytest.mark.codeplug_write
def test_ysf_channel_saved_in_use(radio):
    """A stored YSF channel that may transmit, saved from the channel editor while it is in use (Channels, OK, held
    OK): it may still transmit. The save is two writes, the stand-in record and then the tag, and only the record's
    makes the radio core read its channel again: read between the two, the channel was receive only until it was
    selected again. Nothing is sent."""
    ysf_view(radio)
    if "YSF" not in radio.features():
        skip("not_built", "YSF isn't in the radio's feature list")
    if "CHANNEL_LIST" not in radio.features():
        skip("not_built", "built without CONFIG_CHANNEL_LIST: no Channels list, so no channel editor")
    import cps_client
    from rfoundry_debug import LONG
    from test_cps import stored_channel
    from test_ui import wait_screen
    probe = radio.codeplug_read()
    lo, hi = cps_client.SETTINGS_AREA
    if cps_client.area_state(probe[lo:hi]) != "valid":
        skip("state", "the codeplug settings area isn't valid: the edit couldn't be taken back")
    number = stored_channel(radio, probe)
    core = radio.core()
    if core.get("am") == "1" or core.get("bcast") == "1":
        skip("state", "the channel is in a listen-only band: no YSF there")
    hz = int(core["rx_hz"])
    kind0 = radio.view(["channel"]).get("ch.kind")
    sections = ("core", "channel", "ysf")

    with radio.hil_edit(lambda img: make_ysf(img, number, hz)):
        v0 = radio.wait_for(lambda x: x.get("ch.kind") == str(KIND_YSF) and x.get("ysf.on") == "1", 5.0,
                            sections=sections, what="the stored YSF channel running")
        assert v0.get("ch.rx_only") == "0", v0
        try:
            radio.press("ok")
            wait_screen(radio, "hub")
            radio.press("5")
            wait_screen(radio, "channels")
            radio.press("ok")
            wait_screen(radio, "channel")
            for _ in range(3):      # Name, Number, Mode, then the transmit DG-ID
                radio.press("down")
            radio.press("ok")
            time.sleep(0.5)
            if radio.screen() == "home":    # the rows are read only there, and OK goes to the channel
                skip("not_built", "built without CONFIG_CHANNEL_EDIT")
            for key in str(SAVED_TX_DGID):
                radio.press(key)
            radio.press("ok")
            radio.press("ok", LONG)
            # The toast first and by itself: it shows for under 2 s, and the write it announces can take longer
            toast = radio.wait_for(lambda x: "Saved" in x.get("ui.toast", ""), sections=("link",),
                                   what="the editor's Saved toast")["ui.toast"]
            assert toast.endswith(f"channel {number}"), f"the editor saved another channel: {toast}"
            v = radio.wait_for(lambda x: x.get("storage.job_busy") == "0", 8.0, sections=("storage", "link"),
                               what="the editor's save of a new transmit DG-ID")
            assert "Couldn't" not in v.get("ui.toast", ""), f"the save failed: {v.get('ui.toast')}"
        finally:
            # Long Back is Home from anywhere. Back alone on a channel with unsaved changes (a save that never ran)
            # asks about them, and Back on that question returns to the channel: go_home would press between the two
            if radio.screen() not in ("home", "hotspot"):
                radio.press("back", LONG)
            radio.go_home()
        time.sleep(1.0)     # the radio core has read whatever the save left it to read
        v = radio.view(list(sections))
        assert v.get("ch.kind") == str(KIND_YSF) and v.get("mode") == "ysf" and v.get("ysf.on") == "1", \
            f"after the save the channel is kind {v.get('ch.kind')}, mode {v.get('mode')}, ysf.on {v.get('ysf.on')}"
        assert v.get("ysf.run.tx_dgid") == str(SAVED_TX_DGID), f"the channel sends DG-ID {v.get('ysf.run.tx_dgid')}"
        assert v.get("ch.rx_only") == "0" and v.get("tx_check") == v0.get("tx_check"), \
            f"after the save: rx_only {v.get('ch.rx_only')}, tx_check {v.get('tx_check')} (was {v0.get('tx_check')})"
    radio.wait_for(lambda x: x.get("ch.kind") == kind0 and x.get("ysf.on") != "1", 5.0,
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
@pytest.mark.parametrize("kind", list(TX_KINDS))
def test_ysf_tx_off_air(radio, sdr_bench, pytestconfig, kind):
    lines, stats, v0, grew = tx_over(radio, sdr_bench, pytestconfig, vw=kind == "vw")
    check_over(lines, stats, grew, v0.get("ysf.callsign"), v0.get("ysf.rid"), TEST_DGID, TX_KINDS[kind])
    if kind == "vw":
        assert grew["vw_tx_encoded"] > 0 and grew["vw_tx_dropped"] == 0, grew


@pytest.mark.feature("ysf")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_rx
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
    with radio.mode_session(hz):
        L = radio.link
        try:
            L.ysf_settings(tx_dgid=tx_dgid, rx_dgid=rx_dgid, vw=vw)
            if radio.core().get("mode") != "ysf":
                L.dmr_fields(mode="ysf")
            try:
                v0 = radio.wait_for(lambda x: all(x.get(k) == w for k, w in want.items()), 3.0,
                                    sections=("core", "ysf", "ysf_rx"), what="YSF")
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
        assert v0.get("tx_hz") == str(hz), f"the radio transmits on {v0.get('tx_hz')}, not {hz}"
        radio.lowest_power()
        if before is not None:
            before()
        v0.update(radio.view(["ysf", "ysf_rx"]))
        lines, stats, grew = key_off_air(radio, sdr_bench, mhz, v0, lambda: radio.ptt_for(PTT_S))
    print(f"\nysf tx ({'VW' if vw else 'DN'}): radio {grew}; decoded {stats}")
    return lines, stats, v0, grew


def key_off_air(radio, sdr_bench, mhz, v0, key, listen_s=PTT_S):
    """key() makes the radio transmit while the bench's 4FSK receiver slices mhz for listen_s and more. Returns
    (ysftool's lines, its stats line, how much the radio's counters grew since the view v0)"""
    with sdr_bench.lease():
        job = sdr_bench.fsk4_rx_start(mhz, listen_s + 4, baud=BAUD, shape="rrc", sync=YSF_SYNC,
                                      sync_len=SYNC_LEN, nominal_dev_hz=DEV_HZ)
        time.sleep(0.5)
        key()
        radio.wait_for(lambda x: x.get("state") != "tx", timeout=3, what="TX ended")
        done = job.wait(listen_s + 20)
    v1 = radio.view(["ysf", "ysf_rx"])
    grew = {k: (as_int(v1.get(f"ysf.{k}")) or 0) - (as_int(v0.get(f"ysf.{k}")) or 0)
            for k in ("tx_calls", "tx_underruns", "vw_tx_encoded", "vw_tx_dropped")}
    lines = ysf_decode(job, done)
    stats = next(x for x in lines if x["ev"] == "stats")
    print(f"\nbench {done.get('summary')}")
    return lines, stats, grew


def check_over(lines, stats, grew, call, rid, dgid, dt):
    """The pass criteria of a voice over decoded off air: one call from call (radio ID rid) to DG-ID dgid with DT dt,
    about as many frames as the over is long, voice handed on, at most MAX_FICH_FAIL FICH failures, one call counted
    and the air never dry"""
    calls = [x for x in lines if x["ev"] in ("call_start", "call_update")]
    assert sum(1 for x in lines if x["ev"] == "call_start") == 1, f"not one call: {calls}"
    last = calls[-1]
    assert last["src"] == call and last["src_id"] == rid, last
    assert last["dgid"] == dgid and last["dt"] == dt, last
    want = int(PTT_S * 1000 / FRAME_MS) - MISSING_FRAMES
    assert stats["call"]["frames"] >= want, f"{stats['call']['frames']} frames, want {want} or more"
    assert (stats["vw_out"] if dt == TX_KINDS["vw"] else stats["voice_out"]) > 0, "no voice frames handed on"
    assert stats["call"]["fich_fail"] <= MAX_FICH_FAIL, stats
    assert grew["tx_calls"] == 1 and grew["tx_underruns"] == 0, grew


# --- Receive, from the bench ---

RX_KINDS = {"dn": ("dn", None), "vw": ("vw", None), "vd1": ("vd1", None), "dn_pos": ("dn", POS)}    # kind, position
RX_KEYS = ("rx_calls", "frames", "voice", "voice_held", "fich_fail", "csd_fail", "dch_fail", "fec_bits", "vch_fixed",
           "vw", "vw_bits", "vw_bad", "vw_frames", "vw_concealed", "vd1", "vd1_bits", "vd1_bad", "voice_switches",
           "voice_waits")


def bench_call(tmp, pytestconfig, call, kind, frames, dgid, pos=None, voice_file=None):
    """One call ysftool.py gen writes (from call to dgid: frames voice frames of kind, pos its position) as the bench's
    4FSK symbols: (the hex, the symbol count). The voice is speech: voice_file, else the test speech for kind"""
    import ysftool
    if voice_file is None:
        voice_file = speech_file(pytestconfig, "--imbe", 11) if kind == "vw" else speech_file(pytestconfig, "--ambe", 9)
    path = os.path.join(tmp, "call.dibits")
    try:
        ysftool.gen(path, call, dgid, frames, kind, pos, voice_file)
    except SystemExit as e:
        pytest.fail(f"ysftool: {e}")
    with open(path, "rb") as f:
        data = f.read()
    n = len(data) * 4
    assert n <= FSK4_HEX_MAX, f"the call holds {n} symbols, past {FSK4_HEX_MAX}"
    return data.hex(), n


def rx_call(radio, sdr_bench, pytestconfig, call, kind, frames, pos=None, voice_file=None, before=None):
    """The VFO on --ysf-mhz in YSF hearing every DG-ID while the bench plays one call (bench_call's, to TEST_DGID).
    before(), when given, runs once YSF runs, ahead of the call. Returns (the view before, after, the last view while
    the call was heard (ysf.rx), the YSF counters' growth)"""
    mhz = rig(pytestconfig, "ysf-mhz")
    hz = round(mhz * 1e6)
    v = ysf_view(radio)
    if (as_int(v.get("ysf.fit")) or 0) & AIR_FIT_RX == 0:
        skip("no_hw", "the radio's air interface can't receive YSF")
    with ysf_on_vfo(radio, v, hz, 0, 0) as v0:
        if before is not None:
            before()
            v0 = radio.view(["core", "ysf", "ysf_rx"])     # before() may reset the counters
        with tempfile.TemporaryDirectory() as tmp, sdr_bench.lease():
            data, n = bench_call(tmp, pytestconfig, call, kind, frames, TEST_DGID, pos, voice_file)
            tx = sdr_bench.tx_start("fsk4", mhz, None, air="ysf", max_s=n / BAUD + 2, symbols=n, hex=data, shape="rrc",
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
    d = {k: (as_int(v1.get("ysf." + k)) or 0) - (as_int(v0.get("ysf." + k)) or 0) for k in RX_KEYS}
    return v0, v1, heard, d


@pytest.mark.feature("ysf")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.parametrize("variant", list(RX_KINDS))
def test_ysf_rx_from_bench(radio, sdr_bench, pytestconfig, variant):
    kind, pos = RX_KINDS[variant]
    frames = RX_POS_FRAMES if pos else RX_VOICE_FRAMES
    call = rig(pytestconfig, "callsign").upper()
    v0, v1, heard, d = rx_call(radio, sdr_bench, pytestconfig, call, kind, frames, pos)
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


# --- A stored channel that transmits, PTT refused without the codec ---

@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("ysf")
@pytest.mark.radio_tx
@pytest.mark.codeplug_write
@pytest.mark.bench_service
@pytest.mark.sdr_rx
def test_ysf_stored_channel_tx(radio, sdr_bench, pytestconfig):
    mhz = rig(pytestconfig, "ysf-mhz")
    hz = round(mhz * 1e6)
    v = ysf_view(radio)
    if "YSF" not in radio.features():
        skip("not_built", "YSF isn't in the radio's feature list")
    if (as_int(v.get("ysf.fit")) or 0) & AIR_FIT_TX == 0:
        skip("no_hw", "the radio's air interface can't transmit YSF")
    if not v.get("ysf.callsign"):
        skip("state", "the radio has no YSF callsign: PTT is refused (ysf.md 5.2)")
    if radio.view(["dmr"]).get("dmr.codec") != "1":
        # The tag's two-octet block sends DN (ysf-codeplug.md 2), whose voice is the DMR vocoder's
        skip("not_built", "no vocoder merged in this firmware (dmr.codec=0): DN's PTT is refused "
                          "(test_ysf_tx_refused_no_codec)")
    if not sdr_bench.can_fsk4_rx():
        skip("bench", f"the bench board {sdr_bench.api_rx} has no 4FSK receive")
    import cps_client
    from test_cps import stored_channel
    probe = radio.codeplug_read()
    lo, hi = cps_client.SETTINGS_AREA
    if cps_client.area_state(probe[lo:hi]) != "valid":
        skip("state", "the codeplug settings area isn't valid: the edit couldn't be taken back")
    number = stored_channel(radio, probe)
    kind0 = radio.view(["channel"]).get("ch.kind")   # the HIL channel's kind, back after the edit
    with radio.hil_edit(lambda img: make_ysf(img, number, hz)):
        v0 = radio.wait_for(lambda x: x.get("ch.kind") == str(KIND_YSF) and x.get("ysf.on") == "1", 5.0,
                            sections=("core", "channel", "ysf", "ysf_rx"), what="the stored YSF channel running")
        assert v0.get("mode") == "ysf" and v0.get("ysf.run.tx_dgid") == str(STORED_TX_DGID), v0
        assert v0.get("rx_hz") == str(hz) and v0.get("tx_hz") == str(hz), \
            f"the channel is on {v0.get('rx_hz')} / {v0.get('tx_hz')}, not {hz}"
        radio.lowest_power()
        lines, stats, grew = key_off_air(radio, sdr_bench, mhz, v0, lambda: radio.ptt_for(PTT_S))
    radio.wait_for(lambda x: x.get("ch.kind") == kind0 and x.get("ysf.on") != "1", 5.0,
                   sections=("core", "channel", "ysf"), what="the channel back as it was, YSF stopped")
    print(f"\nysf stored channel tx: radio {grew}; decoded {stats}")
    dt = TX_KINDS["vw" if v0.get("ysf.run.tx_vw") == "1" else "dn"]
    check_over(lines, stats, grew, v0.get("ysf.callsign"), v0.get("ysf.rid"), STORED_TX_DGID, dt)


@pytest.mark.feature("ysf", optional=True)
@pytest.mark.radio_tx
def test_ysf_tx_refused_no_codec(radio, pytestconfig):
    mhz = rig(pytestconfig, "ysf-mhz")
    hz = round(mhz * 1e6)
    v = ysf_view(radio)
    if radio.view(["dmr"]).get("dmr.codec") == "1":
        skip("not_built", "built with the DMR voice codec: DN's PTT transmits (test_ysf_tx_off_air)")
    # Without a callsign PTT is refused too, but the codec is checked first (radio_sm.c): no_codec either way
    with ysf_on_vfo(radio, v, hz, TEST_DGID, 0, vw=False) as v0:
        # A regression would key: only on the run's YSF frequency, at the lowest power
        assert v0.get("tx_hz") == str(hz), f"the radio transmits on {v0.get('tx_hz')}, not {hz}"
        radio.lowest_power()
        calls0 = as_int(v0.get("ysf.tx_calls")) or 0
        deny = None
        L = radio.link
        L.ptt(True, 3000)
        try:
            end = time.monotonic() + 2.0
            while time.monotonic() < end:
                c = radio.core()
                assert str(c.get("state", "")).lower() != "tx", "PTT keyed DN without the DMR voice codec"
                deny = c.get("tx_deny") or deny
                time.sleep(0.1)
        finally:
            L.ptt(False)
        assert deny == "no_codec", f"tx_deny {deny!r}, not no_codec"
        assert (as_int(radio.view(["ysf"]).get("ysf.tx_calls")) or 0) == calls0, "a YSF call was counted"


# --- Speech from the bench, a scan that stops on YSF ---

@pytest.mark.feature("ysf")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
def test_ysf_rx_speech(radio, sdr_bench, pytestconfig):
    ambe = speech_file(pytestconfig, "--ambe", 9)
    if radio.view(["dmr"]).get("dmr.codec") != "1":
        skip("not_built", "no vocoder merged in this firmware (dmr.codec=0): voice can't play")
    # Whole communications frames: a partly filled last one ends in filler voice frames the radio hands on too
    frames = min(SPEECH_FRAMES, os.path.getsize(ambe) // 9) // VCH_PER_FRAME * VCH_PER_FRAME
    if not frames:
        pytest.fail(f"{ambe}: fewer than {VCH_PER_FRAME} voice frames")
    call = rig(pytestconfig, "callsign").upper()
    keys = ["voice.rx_in", "voice.rx_frames", "voice.rx_concealed", "voice.rx_silence", "voice.rx_lost",
            "voice.rx_overflows", "voice.rx_bad", "voice.rx_underruns"]
    got = {}

    def before():
        radio.reset_counters()
        got["before"] = radio.counters()[1]
        got["audio"] = radio.view(["audio"])

    v0, v1, heard, d = rx_call(radio, sdr_bench, pytestconfig, call, "dn", frames, voice_file=ambe, before=before)
    time.sleep(1.5)                     # playback drains
    vp = counter_deltas(got["before"], radio.counters()[1], keys)
    stats = radio.view(["dmr_stats"])
    print(f"\nysf speech: sent {frames} voice frames; ysf {', '.join(f'{k} +{x}' for k, x in d.items() if x)}; "
          f"voice path: {vp}; peak {stats.get('voice.rx_peak')}, bit errors {stats.get('voice.rx_bit_errors')}")
    assert d["rx_calls"] == 1, f"{d['rx_calls']} calls received, sent one"
    assert heard.get("ysf.played") == "1", "the call wasn't played"
    assert d["voice"] >= frames - RX_LATE, f"{d['voice']} DN voice frames, sent {frames}"
    assert d["fich_fail"] <= MAX_FICH_FAIL and d["dch_fail"] == 0, d
    if radio.view(["dmr"]).get("dmr.modem_voice") == "1":
        # The modem plays the voice itself (radio_air_voice_modem): the frames go to it, past the voice path's
        # counters and its peak
        print("modem voice: the voice path's counters don't see the call")
        return
    assert frames - RX_LATE <= vp["voice.rx_in"] <= frames, f"frames into the voice layer {vp['voice.rx_in']} of {frames}: {vp}"
    assert vp["voice.rx_frames"] >= vp["voice.rx_in"] - 3, f"frames played {vp['voice.rx_frames']}: {vp}"
    for k in ("voice.rx_silence", "voice.rx_bad", "voice.rx_lost", "voice.rx_overflows"):
        assert vp[k] == 0, f"{k} = {vp[k]}: {vp}"
    peak = stats.get("voice.rx_peak")
    assert peak is not None and int(peak) >= PEAK_MIN, \
        f"decoded speech peaks at {peak} (silent output: wrong bits into the decoder?): {vp}"
    # A board whose chip keeps I2S off the speaker in the FM copy plays through its prompt FIFO (gotchas.md 1.14): every
    # block of the call goes there, with no gaps after the first block and none refused
    a0, a1 = got["audio"], radio.view(["audio"])
    fifo = {k: (as_int(a1.get(f"audio.fifo_{k}")) or 0) - (as_int(a0.get(f"audio.fifo_{k}")) or 0)
            for k in ("chunks", "gaps", "full")}
    print(f"speaker FIFO: {fifo}" if fifo["chunks"] else "speaker FIFO: not used on this radio")
    if fifo["chunks"]:
        assert fifo["chunks"] >= vp["voice.rx_frames"] * 5 * 9 // 10, f"FIFO chunks for {vp['voice.rx_frames']} frames: {fifo}"
        assert fifo["gaps"] <= FIFO_GAPS_MAX and fifo["full"] == 0, f"speaker FIFO: {fifo}"


@pytest.mark.hil_channels("dmr", "watch")
@pytest.mark.feature("ysf")
@pytest.mark.feature("scan")
@pytest.mark.needs_switch("YSF")    # "scan" is required on a radio without YSF: its skip there is excused
@pytest.mark.rf
@pytest.mark.codeplug_write
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.parametrize("kind", ["zone", "dual"])
def test_ysf_scan_from_bench(radio, sdr_bench, pytestconfig, kind):
    sdr_bench.need_fsk4_symbols()      # before any codeplug work
    import cps_client
    from test_cps import stored_channel
    mhz = rig(pytestconfig, "ysf-mhz")
    call = rig(pytestconfig, "callsign").upper()
    v = ysf_view(radio)
    if "YSF" not in radio.features():
        skip("not_built", "YSF isn't in the radio's feature list")
    if (as_int(v.get("ysf.fit")) or 0) & AIR_FIT_RX == 0:
        skip("no_hw", "the radio's air interface can't receive YSF")
    if as_int(radio.link.view(["features"]).get("scan.built"), 0) != 1:
        skip("not_built", "built without CONFIG_SCAN")
    probe = radio.codeplug_read()
    lo, hi = cps_client.SETTINGS_AREA
    if cps_client.area_state(probe[lo:hi]) != "valid":
        skip("state", "the codeplug settings area isn't valid: the edit couldn't be taken back")
    number = stored_channel(radio, probe)
    core = radio.core()
    if as_int(core.get("zone_size"), 0) < 2:
        skip("state", "the current zone needs two channels or more to scan")
    held = None
    calls = 0
    with radio.hil_edit(lambda img: make_ysf(img, number, round(mhz * 1e6))):
        radio.wait_for(lambda x: x.get("ch.kind") == str(KIND_YSF) and x.get("ysf.on") == "1", 5.0,
                       sections=("core", "channel", "ysf"), what="the stored YSF channel running")
        if kind == "dual":
            # B: the next position dual watch takes. The radio refuses a trunked or parked channel there
            pos, size = as_int(core.get("zone_pos"), 0), as_int(core.get("zone_size"), 1)
            for step in range(1, size):
                radio.link.scan("dual", (pos + step) % size)
                end = time.monotonic() + 1.0
                while radio.link.view(["features"]).get("scan") != "dual" and time.monotonic() < end:
                    time.sleep(0.1)
                if radio.link.view(["features"]).get("scan") == "dual":
                    break
        else:
            radio.link.scan("zone")
        # a second receiver (dual.both) takes the other channel and the main one stays here: no hold phase, the call
        # playing on this channel is the stop
        calls0 = as_int(radio.link.view(["ysf"]).get("ysf.rx_calls"), 0)
        try:
            radio.wait_for(lambda x: x.get("scan") == kind, 1.0, sections=("features",), what=f"scan={kind}")
            with tempfile.TemporaryDirectory() as tmp, sdr_bench.lease():
                # To the channel's receive DG-ID: a call it filters out would never stop the scan
                data, n = bench_call(tmp, pytestconfig, call, "dn", RX_VOICE_FRAMES, STORED_RX_DGID)
                # The call repeats for a zone round or more (a stop mid-call takes it as a late entry), inside the
                # board's key-up
                key_s = min(SCAN_KEY_S, sdr_bench.max_key_s(SCAN_KEY_S + 2) - 2)
                reps = max(1, int(key_s * BAUD / n))
                calls = scan_calls(kind, as_int(core.get("zone_size"), 0), SCAN_CALLS)
                for _ in range(calls):
                    tx = sdr_bench.tx_start("fsk4", mhz, None, air="ysf", max_s=reps * n / BAUD + 1, symbols=n, hex=data,
                                            shape="rrc", baud=BAUD, dev_hz=DEV_HZ, clip_hz=4064, repeat=reps)
                    while held is None and not tx.req.done.is_set():
                        x = radio.link.view(["core", "features", "ysf"])
                        both = x.get("dual.both") == "1"
                        stop = x.get("scan_phase") == "hold" or (both and (x.get("ysf.rx") == "1" or
                                                                    as_int(x.get("ysf.rx_calls"), 0) > calls0))
                        if stop and x.get("channel_number") == str(number):
                            held = x
                    tx.wait(reps * n / BAUD + 30)
                    if held is not None:
                        break
        finally:
            radio.link.scan("cancel")
            radio.wait_for(lambda x: x.get("scan") == "off", 3.0, sections=("features",), what="scan off")
    assert held is not None, f"the {kind} scan never held on channel {number} in {calls} keyings"
    print(f"\n{kind} scan held on channel {number}: {held.get('ysf.src')} DG-ID {held.get('ysf.dgid')}")


# --- A room command (Rooms page, ysf.md 9) ---

@pytest.mark.feature("ysf")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_rx
@pytest.mark.needs_switch("VFO")
def test_ysf_room_command_tx(radio, sdr_bench, pytestconfig):
    mhz = rig(pytestconfig, "ysf-mhz")
    hz = round(mhz * 1e6)
    v = ysf_view(radio)
    if (as_int(v.get("ysf.fit")) or 0) & AIR_FIT_TX == 0:
        skip("no_hw", "the radio's air interface can't transmit YSF")
    if not v.get("ysf.callsign"):
        skip("state", "the radio has no YSF callsign: a room command is refused (ysf.md 9)")
    if not sdr_bench.can_fsk4_rx():
        skip("bench", f"the bench board {sdr_bench.api_rx} has no 4FSK receive")
    L = radio.link
    with ysf_on_vfo(radio, v, hz, 0, 0) as v0:
        assert v0.get("tx_hz") == str(hz), f"the radio transmits on {v0.get('tx_hz')}, not {hz}"
        radio.lowest_power()
        # Home's # opens Rooms on a YSF channel (user manual, Rooms); its first row, Refresh, asks the node where it is
        L.key("hash")
        try:
            radio.wait_for(lambda x: x.get("ui.screen") == "rooms", 3.0, sections=("link",), what="the Rooms page")
            w0 = radio.view(["ysf", "ysf_rx", "ysf_rooms"])
            lines, stats, grew = key_off_air(radio, sdr_bench, mhz, w0, lambda: L.key("ok"), listen_s=ROOM_ASK_S)
            w1 = radio.view(["ysf_rooms"])
        finally:
            radio.go_home()
    asked = (as_int(w1.get("ysf.wx_asked")) or 0) - (as_int(w0.get("ysf.wx_asked")) or 0)
    calls = [x for x in lines if x["ev"] in ("call_start", "call_update")]
    print(f"\nysf room command: asked +{asked}, command {w1.get('ysf.wx_asked_cmd')}; radio {grew}; decoded {stats}; "
          f"{calls[-1:]}")
    assert asked == 1 and w1.get("ysf.wx_asked_cmd") == "0", f"the radio asked {asked} (command {w1.get('ysf.wx_asked_cmd')})"
    assert sum(1 for x in lines if x["ev"] == "call_start") == 1, f"not one transmission: {calls}"
    last = calls[-1]
    assert last["dt"] == DT_DATA, f"DT {last['dt']}: not data at full rate"
    assert last["src"] == v0.get("ysf.callsign") and last["src_id"] == v0.get("ysf.rid"), last
    # A header, FN 0 and FN 1 at least (ysf.md 9.1): the decoder counts the data frames it took
    assert stats["call"]["data_frames"] >= 2 and stats["call"]["fich_fail"] == 0, stats
