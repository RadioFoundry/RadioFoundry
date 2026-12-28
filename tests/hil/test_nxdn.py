# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""NXDN conventional on the radio (docs/spec/nxdn.md 6).

test_nxdn_mode_switch: the channel on view becomes NXDN by a temporary mode change (the debug link's mode request,
debuglink.md 3.8 op 31); the nxdn view section must show the engine running (`nxdn.on=1`, no new `begin_fails`).
Undoing the change brings the channel's own mode back with the engine stopped. Nothing is sent.

test_nxdn_settings: the NXDN settings (op 43, RAM only) round trip through the nxdn view and are put back.

test_nxdn_stored_channel (opt-in: --allow-codeplug-write; nothing is sent): the channel on view is made a stored NXDN
channel over CPS (nxdn-codeplug.md 2): its record the safe stand-in (DMR, receive only, no contact, its own unit ID
STORED_UNIT), a tag of kind 4 with no system and receive only, 4800 bit/s, selective squelch, RX RAN STORED_RAN and TX
RAN STORED_TX_RAN, and, where the codeplug has none, the radio-wide unit ID record RADIO_UNIT (1); a radio-wide
record of the user's stays as it is. A settings area that is erased is made new. The
radio must read it back as that kind (`ch.kind=4`), run NXDN on it (`mode=nxdn`, `nxdn.on=1`) with the channel's
parameters, not the settings' (`nxdn.run.*`: the rate, both RANs, the unit ID the channel's own, a group call to group
1, `rx_gid` 1), and drop it again once the edit is taken back. Skipped where the settings area is neither valid
nor erased.

test_nxdn_stored_channel_tx (opt-in: --allow-rf --allow-service-stop --allow-codeplug-write --nxdn-mhz MHz; the radio
transmits): the same channel made one that transmits, simplex on --nxdn-mhz, keyed once at the lowest power and
decoded off air as in test_nxdn_tx_off_air: one group call at 4800 bit/s with RAN STORED_TX_RAN from STORED_UNIT to
group 1, the channel's parameters and not the settings'.

test_nxdn_tx_off_air[9600|4800] (opt-in: --allow-rf --allow-service-stop --nxdn-mhz MHz; the radio transmits, the bench
only receives): the VFO on --nxdn-mhz in NXDN at the lowest power, at that rate, RAN TEST_RAN, unit TEST_UNIT calling
group TEST_GROUP, keys for PTT_S through the debug link while the bench board records its FM discriminator (the rx
op's disc stream). tools/bench/nxdntool.py disc (the firmware's own soft modem, framer and call layer, built for the
host) decodes it, the stream averaged down to the modem's rate first (at most 10 samples a symbol). The bench's 4FSK
slicer (mode fsk4) is not used: at 2400 baud it loses frames of an over the discriminator decodes clean. Pass criteria:
- one call, RAN TEST_RAN, from TEST_UNIT to group TEST_GROUP;
- at least as many frames as the over's length gives, less MISSING_MS (a frame is 80 ms at 4800 bit/s, 40 ms at 9600);
- voice frames handed on; the call's release heard; at most MAX_CRC_FAIL SACCH and FACCH1 CRC failures from the call's
  first frame to its release. The recording is longer than the call, and the decoder takes some of the static around it
  for frames: those are printed, not counted;
- on the radio: nxdn.tx_calls one more, no nxdn.tx_underruns.
Skipped where the radio's air interface can't transmit the rate (`nxdn.fit4800` / `nxdn.fit9600` without TX).

test_nxdn_rx_from_bench[9600|4800] (opt-in: --allow-rf --allow-service-stop --nxdn-mhz MHz; the bench transmits, the
radio only receives): the VFO on --nxdn-mhz in NXDN at that rate, any
RAN and group, while the bench's fsk4 transmitter plays a call nxdntool.py gen writes (RAN TEST_RAN, TEST_UNIT to group
TEST_GROUP, RX_VOICE_FRAMES voice frames). On the radio: one reception more (nxdn.rx_calls) from that unit to that
group (nxdn.src, nxdn.dst) with that RAN. Skipped where the radio's air interface can't receive the rate (the fit
without RX: a provider whose receiver needs a 24-symbol sync has none for NXDN's 10-symbol FSW).

test_nxdn_rx_offset[RATE--500|RATE-500] (the same opt-ins): test_nxdn_rx_from_bench's call with the bench's carrier
RX_OFFSET_HZ below and above --nxdn-mhz (the fsk4 transmitter's offset_hz), the same pass criteria. A bench board
whose done record doesn't give the offset back skips (bench).

test_nxdn_rx_trunked_channel (the same opt-ins): test_nxdn_rx_from_bench's call at 4800 bit/s with every LICH
marked RTCH (nxdntool.py gen --rtch), as a trunked system's voice channel sends it. On the radio: one reception more
from that unit to that group.

test_nxdn_rx_after_lost_copy (the same opt-ins; the bench transmits, the radio only receives): a provider that takes
the receive copy by interrupt (`airp.halves`) must recover when no half comes (modem-hrc7000.md 3.3). With NXDN at
4800 bit/s on the VFO, the copy's interrupt is turned off through CHIP_REG (debuglink.md 3.24: the interrupt
controller's mask, or the modem chip's own enable) and left off, so no half reaches the provider and nothing in the
test turns it on again. Within RECOVER_S the provider must have set the copy up again (`airp.copy_restarts` one more
or more), turned the interrupt on itself, kept the first loss's words (`airp.copy_lost_regs`), and the halves must
come again; then the bench's call must be received as in test_nxdn_rx_from_bench. A firmware without the recovery
stays deaf until the session closes. Skipped on a chip family without a known register (LOST_COPY), on a provider
without the copy, and when the register is not the copy's on this board (the bit not set while the copy runs, or
halves still coming with the bit turned off); the interrupt is turned on at the end whatever happened.

test_nxdn_rx_speech[9600|4800] (the same opt-ins; the bench transmits, the radio only receives): the same call with
speech as its voice frames, at most the first SPEECH_FRAMES frames of tests/data/voice/test_transmission.ambe (104
frames: 64 of them at 9600 bit/s, all at 4800) or of the --ambe FILE given (9-byte frames), which the bench tool carries without looking inside. On the radio:
one reception more; at least all but SPEECH_LATE of the frames into the voice path (voice.rx_in), none counted silent,
bad, lost or overflowed, and the decoded PCM peaking at PEAK_MIN or more (voice.rx_peak): the radio's vocoder decoded speech, not noise. What the
speaker plays is not measured. Skipped without a vocoder in the firmware (dmr.codec=0).

test_nxdn_scan_from_bench[zone|dual] (opt-in: --allow-rf --allow-service-stop --allow-codeplug-write --nxdn-mhz MHz;
the bench transmits, the radio only receives): the channel on view made a stored NXDN channel on --nxdn-mhz, a zone
scan or dual watch with the zone's next channel started (nxdn.md 6.4, radio-features.md 2.1), and the bench's calls
at 4800 bit/s with RAN STORED_RAN to group 1, up to SCAN_CALLS of them (more for a big zone), until the scan holds on that channel
(`scan_phase=hold`). Skipped without CONFIG_SCAN, in a zone of one channel, or where the air interface can't receive
4800 bit/s.
"""
import array
import os
import tempfile
import time

import pytest

from rfoundry_hil import DebugLinkError, as_int, counter_deltas, scan_until_held, skip, speech_file
from rfoundry_debug import CHIP_HRC7000, CHIP_STM32F4, CPKV_SYSTEM, DebugLink
from hil_config import rig, tx_allowed
import hil_zone

AIR_FIT_RX, AIR_FIT_TX = 0x1, 0x2
RX_VOICE_FRAMES = 40
RX_OFFSET_HZ = 500      # the bench's carrier off the channel, as test_dmr_audio_rx_offset's
FSK4_HEX_MAX = 8192     # symbols the bench takes in the request itself (fsk4_bench.py)
PTT_S = 3.0
READY_S = 20.0          # NXDN running and its modem ready (nxdn.ready): a modem that restarts its chip for NXDN takes seconds
SPEECH_FRAMES = {"9600": 64, "4800": 136}   # voice frames of the recording that fit FSK4_HEX_MAX symbols with the lead
SPEECH_LATE = 8         # voice frames of a call's start a receiver may miss before its VCALL is in
PEAK_MIN = 1000         # decoded speech peaks at thousands (test_dmr_voice.py)
FRAME_SYMS = 192
MISSING_MS = 320        # the decoder's sync takes a frame or two to find the carrier, the release frame ends it
MAX_CRC_FAIL = 1
MODEM_LATE = 12         # voice frames of an over a modem's encoder may miss: the header ahead of the voice, its start
TEST_RAN = 5
TEST_UNIT = 1234
TEST_GROUP = 77
RATES = {"9600": (4800, 2400), "4800": (2400, 1050)}    # bit/s -> (symbols/s, outer deviation Hz, TS 1-A table 3.3-1)
SHAPE = "nxdn"          # the bench's 4FSK pulse (and matched filter): RRC times the shaper, TS 1-A 3.4
# What stops the receive copy's interrupt, by chip family: (CHIP_REG chip and page, None for an SoC register; the
# register; its bit; True when setting the bit stops it). The provider's watchdog must undo it
LOST_COPY = {
    CHIP_HRC7000: (None, 0x17000008, 1 << 29, True),    # PIC_MASK: the modem's system interrupt masked
    CHIP_STM32F4: ((1, 4), 0x81, 0x02, False),          # the HR_C6000 as CHIP_REG chip 1, page 4 0x81 bit 1 (the FM
                                                        # receive RAM's interrupt); a board numbering its chips
                                                        # otherwise skips by the checks before and after the write
}
RECOVER_S = 1.5         # the provider's 200 ms without a half, with room for the debug link's polls


def nxdn_view(radio):
    radio.go_home()
    if radio.core().get("hotspot") == "1":
        skip("state", "the radio is in hotspot mode")
    v = radio.view(["nxdn"])
    if v.get("nxdn.built") != "1":
        skip("not_built", "built without CONFIG_NXDN")
    if ((as_int(v.get("nxdn.fit4800")) or 0) | (as_int(v.get("nxdn.fit9600")) or 0)) & 0x3 == 0:
        skip("no_hw", "the radio's air interface carries no NXDN rate")
    return v


def settings_of(v):
    return {"rate9600": v.get("nxdn.rate") == "9600", "rx_ran": int(v["nxdn.rx_ran"]), "tx_ran": int(v["nxdn.tx_ran"]),
            "rx_gid": int(v["nxdn.rx_gid"]), "unit_call": v.get("nxdn.unit_call") == "1",
            "tx_dst": int(v["nxdn.tx_dst"]), "unit_id": int(v["nxdn.unit_id"]),
            "emergency": v.get("nxdn.tx_emergency") == "1"}


@pytest.mark.feature("nxdn_scrambler")
def test_nxdn_scrambler_built(radio):
    """The advertised feature is present alongside the NXDN engine; no key or radio state is changed."""
    if "NXDN_SCRAMBLER" not in radio.features():
        skip("not_built", "built without CONFIG_NXDN_SCRAMBLER")
    assert radio.view(["nxdn"]).get("nxdn.built") == "1"


@pytest.mark.feature("nxdn")
def test_nxdn_mode_switch(radio):
    v = nxdn_view(radio)
    snap = radio.snapshot()
    mode0 = radio.core().get("mode")
    if mode0 == "nxdn":
        skip("state", "the channel is NXDN already")
    fails0 = as_int(v.get("nxdn.begin_fails")) or 0
    try:
        radio.link.dmr_fields(mode="nxdn")
        try:
            v = radio.wait_for(lambda x: x.get("mode") == "nxdn" and x.get("nxdn.on") == "1", 3.0,
                               sections=("core", "nxdn"), what="NXDN running on the channel")
        except AssertionError:
            v = radio.view(["core", "nxdn"])
            if v.get("mode") != "nxdn":
                skip("state", f"the radio kept mode {v.get('mode')} (a listen-only band, or the VFO without "
                              "both modes)")
            raise
        assert (as_int(v.get("nxdn.begin_fails")) or 0) == fails0, "the engine did not start (begin_fails)"
        print(f"\nnxdn: rate {v.get('nxdn.rate')} RAN {v.get('nxdn.rx_ran')}/{v.get('nxdn.tx_ran')} "
              f"fit {v.get('nxdn.fit')} state {v.get('state')}")
        assert radio.core().get("state") in ("idle", "rx")
    finally:
        if snap["vfo"] == "1":      # the VFO's mode is its own: restore() only drops a channel's mode for now
            radio.link.dmr_fields(mode=mode0)
        radio.restore(snap)
    radio.wait_for(lambda x: x.get("mode") == mode0 and x.get("nxdn.on") == "0", 3.0, sections=("core", "nxdn"),
                   what=f"mode {mode0} back, NXDN stopped")
    if mode0 == "dmr" and "DMR" in radio.features():
        radio.wait_for(lambda x: x.get("dmr.active") == "1", 3.0, sections=("dmr",), what="the DMR stack back")


@pytest.mark.feature("nxdn")
def test_nxdn_settings(radio):
    old = settings_of(nxdn_view(radio))
    try:
        radio.link.nxdn_settings_update(rx_ran=9, rx_gid=4321, unit_call=True, tx_dst=555)
        v = radio.wait_for(lambda x: x.get("nxdn.rx_gid") == "4321", 2.0, sections=("nxdn",), what="settings taken")
        assert v.get("nxdn.rx_ran") == "9" and v.get("nxdn.unit_call") == "1" and v.get("nxdn.tx_dst") == "555"
        assert v.get("nxdn.tx_ran") == str(old["tx_ran"]), "a field not given changed"
    finally:
        radio.link.nxdn_settings(**old)
    radio.wait_for(lambda x: x.get("nxdn.rx_gid") == str(old["rx_gid"]), 2.0, sections=("nxdn",),
                   what="settings put back")


# --- A stored NXDN channel (nxdn-codeplug.md, channel-modes.md 2) ---

KIND_NXDN = 4
KEY_CH_TAG = 0x0400         # codeplug-settings.md 3: channel tags, 0x0400 + channel - 1
KEY_UNIT = 0x0A00 + KIND_NXDN   # the radio-wide record (channel-modes.md 5.5)
STORED_RAN = 9
STORED_TX_RAN = 5
STORED_UNIT = 2345          # the channel's own
# The radio-wide record's, written only where the codeplug has none (hil_zone.HARNESS_RADIO_WIDE): the channel's own
# comes first
RADIO_UNIT = int.from_bytes(hil_zone.HARNESS_RADIO_WIDE[KEY_UNIT], "little")
# The channel record (codeplug.md)
CH_LFLAG1, LFLAG1_ID, CH_DMR_ID, CH_RX_GROUP, CH_CONTACT = 0x26, 0x80, 0x27, 0x2B, 0x2E


def new_area(size):
    """An empty valid settings area (codeplug-settings.md 2.1): the header, no entries, the rest erased"""
    import zlib
    head = b"RFKV" + bytes([1, 16]) + (0).to_bytes(2, "little") + zlib.crc32(b"").to_bytes(4, "little") + bytes(4)
    return head + b"\xff" * (size - len(head))


def make_nxdn(img, number, tx_hz=None, *, system=0xFF, cipher_key=None):
    """Channel number of img made a stored NXDN channel: the stand-in record, then its tag. Receive only on the
    record's frequencies, or with tx_hz a simplex channel there that transmits. The radio-wide unit ID record only
    where the codeplug has none: a user's stays as it is"""
    import cps_client
    from test_p25 import area_with, bcd_hz, name_check
    _, a = cps_client.channel_addr(number)
    img[a + 0x18] = 1                   # DMR
    img[a + 0x33] |= 0x04               # receive only: the stand-in, whatever the tag allows
    if tx_hz is not None:
        img[a + 0x10:a + 0x14] = img[a + 0x14:a + 0x18] = bcd_hz(tx_hz)
    img[a + CH_CONTACT:a + CH_CONTACT + 2] = bytes(2)                  # no contact and no RX group list: group 1
    img[a + CH_RX_GROUP] = 0
    img[a + CH_LFLAG1] |= LFLAG1_ID
    img[a + CH_DMR_ID:a + CH_DMR_ID + 3] = STORED_UNIT.to_bytes(3, "big")
    tag = bytes([KIND_NXDN, system]) + name_check(img[a:a + 16]).to_bytes(2, "little") \
        + bytes([0x01 if tx_hz is not None else 0])     # flag bit 0: transmit allowed
    block = bytes([0x05, STORED_RAN, 0x80 | STORED_TX_RAN])            # 4800 bit/s, selective, RX and TX RAN
    if cipher_key is not None:
        block += bytes(cipher_key)
    lo, hi = cps_client.SETTINGS_AREA
    area = img[lo:hi]
    if cps_client.area_state(area) != "valid":
        area = new_area(hi - lo)
    area = area_with(area, KEY_CH_TAG + number - 1, tag + block)
    if KEY_UNIT not in hil_zone.area_entries(area):
        area = area_with(area, KEY_UNIT, hil_zone.HARNESS_RADIO_WIDE[KEY_UNIT])
    img[lo:hi] = area


@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("nxdn")
@pytest.mark.codeplug_write
def test_nxdn_stored_channel(radio):
    nxdn_view(radio)
    if "NXDN" not in radio.features():
        skip("not_built", "NXDN isn't in the radio's feature list")
    import cps_client
    from test_cps import stored_channel
    probe = radio.codeplug_read()
    lo, hi = cps_client.SETTINGS_AREA
    if cps_client.area_state(probe[lo:hi]) != "valid":
        skip("state", "the codeplug settings area isn't valid: the edit couldn't be taken back")
    number = stored_channel(radio, probe)
    core = radio.core()
    if core.get("am") == "1" or core.get("bcast") == "1":
        skip("state", "the channel is in a listen-only band: no NXDN there")
    kind0 = radio.view(["channel"]).get("ch.kind")   # the HIL channel's kind, back after the edit
    with radio.hil_edit(lambda img: make_nxdn(img, number)):
        v = radio.wait_for(lambda x: x.get("ch.kind") == str(KIND_NXDN) and x.get("nxdn.on") == "1", 5.0,
                           sections=("core", "channel", "nxdn"), what="the stored NXDN channel running")
        assert v.get("mode") == "nxdn", v
        assert v.get("nxdn.run.rate") == "4800", v
        assert v.get("nxdn.run.rx_ran") == str(STORED_RAN) and v.get("nxdn.run.tx_ran") == str(STORED_TX_RAN), v
        assert v.get("nxdn.run.unit_id") == str(STORED_UNIT), v
        assert v.get("nxdn.run.unit_call") == "0" and v.get("nxdn.run.tx_dst") == "1", v
        assert v.get("nxdn.run.rx_gid") == "1", v
    radio.wait_for(lambda x: x.get("ch.kind") == kind0 and x.get("nxdn.on") != "1", 5.0,
                   sections=("core", "channel", "nxdn"), what="the channel back as it was, NXDN stopped")


@pytest.mark.feature("nxdn_aes")
@pytest.mark.radio_tx
@pytest.mark.codeplug_write
def test_nxdn_aes_missing_key_refuses_ptt(radio, pytestconfig):
    """A transmit-enabled NXDN channel names a valid system but an absent AES key."""
    import cps_client
    from test_cps import stored_channel
    from test_p25 import area_with

    if "NXDN_AES" not in radio.features():
        skip("not_built", "built without CONFIG_NXDN_AES")
    mhz = rig(pytestconfig, "nxdn-mhz")
    if not tx_allowed(None, mhz):
        skip("opt_in", f"--nxdn-mhz {mhz:.5f} MHz isn't in tx_mhz")
    hz = round(mhz * 1e6)
    view = nxdn_view(radio)
    if (as_int(view.get("nxdn.fit4800")) or 0) & AIR_FIT_TX == 0:
        skip("no_hw", "the radio can't transmit NXDN at the test channel's rate of 4800 bit/s")
    system = 251
    system_key = CPKV_SYSTEM + system
    if radio.link.cpkv_get(system_key) is not None:
        skip("state", "the test system slot is already in use")
    probe = radio.codeplug_read()
    lo, hi = cps_client.SETTINGS_AREA
    if cps_client.area_state(probe[lo:hi]) != "valid":
        skip("state", "the codeplug settings area isn't valid")
    number = stored_channel(radio, probe)

    def edit(img):
        make_nxdn(img, number, hz, system=system, cipher_key=(3, 63))
        img[lo:hi] = area_with(img[lo:hi], system_key, DebugLink.system_record(KIND_NXDN, "HIL NXDN AES", b""))

    with radio.hil_edit(edit):
        before = radio.wait_for(
            lambda v: v.get("ch.kind") == str(KIND_NXDN) and v.get("nxdn.on") == "1", 5.0,
            sections=("core", "channel", "nxdn"), what="the stored NXDN AES channel running",
        )
        assert as_int(before.get("tx_hz")) == hz, before
        radio.lowest_power()
        radio.link.ptt(True, 1500)
        try:
            after = radio.wait_for(
                lambda v: v.get("tx_deny") == "refused", 1.0,
                sections=("core", "nxdn"), what="the NXDN engine refusing PTT",
            )
            assert after.get("state", "").lower() != "tx", after
            assert after["nxdn.tx_calls"] == before["nxdn.tx_calls"], after
        finally:
            radio.link.ptt(False)


def nxdn_decode(job, rate):
    """nxdntool's JSON lines for an rx job's disc stream, averaged down to at most 10 samples a symbol"""
    import nxdntool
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
    k = -(-srate // (RATES[rate][0] * 10))
    if k > 1:
        a = array.array("h", pcm[:len(pcm) // 2 * 2])
        pcm = array.array("h", (sum(a[i:i + k]) // k for i in range(0, len(a) - k + 1, k))).tobytes()
        srate //= k
    with tempfile.TemporaryDirectory() as tmp:
        raw = os.path.join(tmp, "disc.raw")
        with open(raw, "wb") as f:
            f.write(pcm)
        try:
            return nxdntool.run(["disc", raw, "--rate", srate, "--full", full] + (["--9600"] if rate == "9600" else []))
        except SystemExit as e:
            pytest.fail(f"nxdntool: {e}")


@pytest.mark.feature("nxdn")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_rx
@pytest.mark.parametrize("rate", list(RATES))
def test_nxdn_tx_off_air(radio, sdr_bench, pytestconfig, rate):
    mhz = rig(pytestconfig, "nxdn-mhz")
    hz = round(mhz * 1e6)
    v = nxdn_view(radio)
    if (as_int(v.get(f"nxdn.fit{rate}")) or 0) & AIR_FIT_TX == 0:
        skip("no_hw", f"the radio's air interface can't transmit NXDN at {rate} bit/s")
    if not sdr_bench.can_fm_rx():
        skip("bench", f"the bench board {sdr_bench.api_rx} has no FM receive")
    old = settings_of(v)
    with radio.mode_session(hz):
        L = radio.link
        try:
            L.nxdn_settings(rate9600=rate == "9600", rx_ran=0, tx_ran=TEST_RAN, rx_gid=0, unit_call=False,
                            tx_dst=TEST_GROUP, unit_id=TEST_UNIT)
            if radio.core().get("mode") != "nxdn":
                L.dmr_fields(mode="nxdn")
            v = radio.wait_for(lambda x: x.get("mode") == "nxdn" and x.get("nxdn.on") == "1" and
                               x.get("nxdn.rate") == rate and x.get("nxdn.ready", "1") == "1", READY_S, sections=("core", "nxdn"),
                               what=f"NXDN at {rate} bit/s")
            assert v.get("tx_hz") == str(hz), f"the radio transmits on {v.get('tx_hz')}, not {hz}"
            radio.lowest_power()
            over = key_over(radio, sdr_bench, mhz, rate, v)
        finally:
            L.nxdn_settings(**old)
    check_over(over, rate, TEST_RAN, TEST_UNIT, TEST_GROUP)


def key_over(radio, sdr_bench, mhz, rate, v0):
    """One over of PTT_S at rate, the bench's FM discriminator recorded on mhz. Returns (the job, how much the radio's
    nxdn.tx_calls, nxdn.tx_underruns, nxdn.modem_tx_frames and nxdn.tx_filler grew since the view v0, and whether its
    modem encodes the voice: dmr.modem_voice)"""
    with sdr_bench.lease():
        job = sdr_bench.fm_rx_start(mhz, PTT_S + 4, bw=16000, streams="disc")
        time.sleep(0.5)
        radio.ptt_for(PTT_S)
        radio.wait_for(lambda x: x.get("state") != "tx", timeout=3, what="TX ended")
        done = job.wait(PTT_S + 20)
    if done.get("gap_samples"):
        skip("bench", f"the bench board lost samples (gap_samples {done['gap_samples']})")
    v = radio.view(["nxdn", "dmr"])
    grew = tuple((as_int(v.get(f"nxdn.{k}")) or 0) - (as_int(v0.get(f"nxdn.{k}")) or 0)
                 for k in ("tx_calls", "tx_underruns", "modem_tx_frames", "tx_filler")) + (v.get("dmr.modem_voice") == "1",)
    print(f"\nnxdn tx: calls +{grew[0]}, underruns +{grew[1]}, modem frames +{grew[2]}, filler +{grew[3]}")
    return job, grew


def check_over(over, rate, ran, src, dst):
    """The pass criteria of an over decoded off air: one group call from src to dst with ran"""
    import nxdntool
    job, grew = over
    m = nxdntool.summary(nxdn_decode(job, rate))
    print(f"\nnxdn off air at {rate} bit/s: {nxdntool.summary_text(m)}")
    check_call(m, rate, ran, src, dst)
    assert grew[0] == 1, f"the radio counted {grew[0]} NXDN calls"
    assert grew[1] == 0, "the air ran dry during the call"
    if grew[4]:
        # The modem's encoder gives the voice (modem-sct.md 7.2): one frame each 20 ms, silence only before the first
        assert grew[2] >= PTT_S * 1000 / 20 - MODEM_LATE, f"the modem gave {grew[2]} voice frames in a {PTT_S} s over"
        assert grew[3] <= MODEM_LATE, f"{grew[3]} silence frames stood in for the modem's"


def check_call(m, rate, ran, src, dst):
    """The decoded side of check_over, on nxdntool's summary m (test_nxdn_count.py runs it without a radio)"""
    assert m["calls"] == 1, f"{m['calls']} calls"
    assert m["ran"] == ran, f"RAN {m['ran']}, the radio's {ran}"
    assert m["src"] == src and m["dst"] == dst and m["type"] == "group", \
        f"call {m['type']} {m['src']} -> {m['dst']}, the radio's group {src} -> {dst}"
    frame_ms = FRAME_SYMS * 1000 / RATES[rate][0]
    want = PTT_S * 1000 / frame_ms
    assert m["call_frames"] >= want - MISSING_MS / frame_ms, \
        f"{m['call_frames']} frames in a {PTT_S} s over (about {want:.0f})"
    assert m["voice"] > 0, "no voice frames handed on"
    assert m["released"], "the call's release frame was not heard"
    assert len(m["call_fails"]) <= MAX_CRC_FAIL, f"CRC failures in the call: {', '.join(m['call_fails'])}"


@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("nxdn")
@pytest.mark.radio_tx
@pytest.mark.codeplug_write
@pytest.mark.bench_service
@pytest.mark.sdr_rx
def test_nxdn_stored_channel_tx(radio, sdr_bench, pytestconfig):
    mhz = rig(pytestconfig, "nxdn-mhz")
    hz = round(mhz * 1e6)
    v = nxdn_view(radio)
    if "NXDN" not in radio.features():
        skip("not_built", "NXDN isn't in the radio's feature list")
    if (as_int(v.get("nxdn.fit4800")) or 0) & AIR_FIT_TX == 0:
        skip("no_hw", "the radio's air interface can't transmit NXDN at 4800 bit/s (the stored channel's rate)")
    if not sdr_bench.can_fm_rx():
        skip("bench", f"the bench board {sdr_bench.api_rx} has no FM receive")
    import cps_client
    from test_cps import stored_channel
    probe = radio.codeplug_read()
    lo, hi = cps_client.SETTINGS_AREA
    if cps_client.area_state(probe[lo:hi]) != "valid":
        skip("state", "the codeplug settings area isn't valid: the edit couldn't be taken back")
    number = stored_channel(radio, probe)
    core = radio.core()
    kind0 = radio.view(["channel"]).get("ch.kind")   # the HIL channel's kind, back after the edit
    with radio.hil_edit(lambda img: make_nxdn(img, number, hz)):
        v = radio.wait_for(lambda x: x.get("ch.kind") == str(KIND_NXDN) and x.get("nxdn.on") == "1" and
                           x.get("nxdn.ready", "1") == "1", READY_S,
                           sections=("core", "channel", "nxdn"), what="the stored NXDN channel running")
        assert v.get("mode") == "nxdn" and v.get("nxdn.run.rate") == "4800", v
        assert v.get("rx_hz") == str(hz) and v.get("tx_hz") == str(hz), \
            f"the channel is on {v.get('rx_hz')} / {v.get('tx_hz')}, not {hz}"
        radio.lowest_power()
        over = key_over(radio, sdr_bench, mhz, "4800", v)
    radio.wait_for(lambda x: x.get("ch.kind") == kind0 and x.get("nxdn.on") != "1", 5.0,
                   sections=("core", "channel", "nxdn"), what="the channel back as it was, NXDN stopped")
    check_over(over, "4800", STORED_TX_RAN, STORED_UNIT, 1)


def rx_call(radio, sdr_bench, pytestconfig, rate, frames, extra=(), before=None, offset_hz=0):
    """The VFO on --nxdn-mhz in NXDN at rate while the bench plays one call nxdntool.py gen writes (frames voice
    frames, extra its other options), its carrier offset_hz from the frequency. before(), when given, runs once the
    radio is in NXDN, ahead of the call. Returns the view's core and nxdn sections before and after."""
    import nxdntool
    if "--voice-file" not in extra:     # speech, so a listener hears words
        extra = list(extra) + ["--voice-file", speech_file(pytestconfig, "--ambe", 9)]
    mhz = rig(pytestconfig, "nxdn-mhz")
    hz = round(mhz * 1e6)
    v = nxdn_view(radio)
    if (as_int(v.get(f"nxdn.fit{rate}")) or 0) & AIR_FIT_RX == 0:
        skip("no_hw", f"the radio's air interface can't receive NXDN at {rate} bit/s")
    baud, dev = RATES[rate]
    old = settings_of(v)
    with radio.mode_session(hz):
        L = radio.link
        try:
            L.nxdn_settings(rate9600=rate == "9600", rx_ran=0, tx_ran=TEST_RAN, rx_gid=0, unit_call=False,
                            tx_dst=TEST_GROUP, unit_id=TEST_UNIT + 1)
            if radio.core().get("mode") != "nxdn":
                L.dmr_fields(mode="nxdn")
            v0 = radio.wait_for(lambda x: x.get("mode") == "nxdn" and x.get("nxdn.on") == "1" and
                                x.get("nxdn.rate") == rate and x.get("nxdn.ready", "1") == "1", READY_S, sections=("core", "nxdn"),
                                what=f"NXDN at {rate} bit/s")
            if before is not None:
                before()
                v0 = radio.view(["core", "nxdn"])    # before() may reset the counters
            with tempfile.TemporaryDirectory() as tmp, sdr_bench.lease():
                path, exp = os.path.join(tmp, "call.dibits"), os.path.join(tmp, "call.json")
                try:
                    nxdntool.run(["gen", path, exp, "--ran", TEST_RAN, "--group", TEST_GROUP, "--src",
                                  TEST_UNIT, "--voice-frames", frames, "--lead", baud // 4]
                                 + (["--9600"] if rate == "9600" else []) + list(extra))
                except SystemExit as e:
                    pytest.fail(f"nxdntool: {e}")
                with open(path, "rb") as f:
                    data = f.read()
                n = len(data) * 4
                assert n <= FSK4_HEX_MAX, f"the call holds {n} symbols, past {FSK4_HEX_MAX}"
                # clip_hz: a bench board's deviation limit, which the 9600 bit/s shape's overshoot passes
                tx = sdr_bench.tx_start("fsk4", mhz, None, air="nxdn", max_s=n / baud + 2, symbols=n, hex=data.hex(), shape=SHAPE,
                                        baud=baud, dev_hz=dev, clip_hz=4064, offset_hz=offset_hz or None)
                done = tx.wait(n / baud + 30)
            if float(done.get("offset_hz") or 0) != offset_hz:
                skip("bench", f"the bench board sent no carrier offset (its done record: {done})")
            if offset_hz:       # clip_hz limits the offset and the deviation together: one side is cut first
                print(f"\nthe bench cut {done.get('clipped')} samples to {done.get('clip_hz')} Hz")
            time.sleep(0.6)
            v1 = radio.view(["core", "nxdn"])
        finally:
            L.nxdn_settings(**old)
    return v0, v1


@pytest.mark.feature("nxdn")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.parametrize("rate", list(RATES))
def test_nxdn_rx_from_bench(radio, sdr_bench, pytestconfig, rate):
    rx_from_bench(radio, sdr_bench, pytestconfig, rate)


@pytest.mark.feature("nxdn")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.parametrize("offset_hz", [-RX_OFFSET_HZ, RX_OFFSET_HZ])
@pytest.mark.parametrize("rate", list(RATES))
def test_nxdn_rx_offset(radio, sdr_bench, pytestconfig, rate, offset_hz):
    rx_from_bench(radio, sdr_bench, pytestconfig, rate, offset_hz)


def rx_from_bench(radio, sdr_bench, pytestconfig, rate, offset_hz=0):
    """test_nxdn_rx_from_bench's call and pass criteria, the bench's carrier offset_hz from --nxdn-mhz"""
    v0, v1 = rx_call(radio, sdr_bench, pytestconfig, rate, RX_VOICE_FRAMES, offset_hz=offset_hz)
    keys = ("rx_calls", "frames", "voice", "played", "voice_held", "sacch_fail", "facch_fail", "lich_fail", "fec_bits",
            "ran_rejects", "rx_chunks")
    print(f"\nnxdn from the bench at {rate} bit/s, carrier {offset_hz:+d} Hz: "
          + ", ".join(f"{k} {v0.get('nxdn.' + k)}->{v1.get('nxdn.' + k)}" for k in keys
                      if v0.get("nxdn." + k) != v1.get("nxdn." + k)))
    assert (as_int(v1.get("nxdn.rx_calls")) or 0) == (as_int(v0.get("nxdn.rx_calls")) or 0) + 1, "no call received"
    assert v1.get("nxdn.src") == str(TEST_UNIT) and v1.get("nxdn.dst") == str(TEST_GROUP), \
        f"the call {v1.get('nxdn.src')} -> {v1.get('nxdn.dst')}, sent {TEST_UNIT} -> {TEST_GROUP}"
    assert v1.get("nxdn.ran") == str(TEST_RAN), f"RAN {v1.get('nxdn.ran')}, sent {TEST_RAN}"


@pytest.mark.feature("nxdn")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
def test_nxdn_rx_trunked_channel(radio, sdr_bench, pytestconfig):
    v0, v1 = rx_call(radio, sdr_bench, pytestconfig, "4800", RX_VOICE_FRAMES, extra=["--rtch"])
    print(f"\nnxdn RTCH call from the bench: rx_calls {v0.get('nxdn.rx_calls')}->{v1.get('nxdn.rx_calls')}, "
          f"frames {v0.get('nxdn.frames')}->{v1.get('nxdn.frames')}, voice {v0.get('nxdn.voice')}->{v1.get('nxdn.voice')}")
    assert (as_int(v1.get("nxdn.rx_calls")) or 0) == (as_int(v0.get("nxdn.rx_calls")) or 0) + 1, "no call received"
    assert v1.get("nxdn.src") == str(TEST_UNIT) and v1.get("nxdn.dst") == str(TEST_GROUP), \
        f"the call {v1.get('nxdn.src')} -> {v1.get('nxdn.dst')}, sent {TEST_UNIT} -> {TEST_GROUP}"


@pytest.mark.feature("nxdn")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
def test_nxdn_rx_after_lost_copy(radio, sdr_bench, pytestconfig):
    family = radio.link.chip()["family"]
    if family not in LOST_COPY:
        skip("other_board", f"a test of chip families with a receive copy interrupt (LOST_COPY); this one is {family}")
    chip, reg_addr, bit, set_stops = LOST_COPY[family]
    got = {}

    def lose_request():
        L = radio.link
        a0 = radio.view(["air"])
        if a0.get("airp.open") != "1" or a0.get("airp.copy_restarts") is None:
            skip("not_built", "the air provider reports no receive copy watchdog (airp.copy_restarts)")
        time.sleep(0.3)
        if (as_int(radio.view(["air"]).get("airp.halves")) or 0) <= (as_int(a0.get("airp.halves")) or 0):
            skip("no_hw", "the air provider takes no receive copy halves")
        def reg(value=None):
            if chip is None:
                return L.soc_reg(reg_addr, value)
            return L.chip_reg(chip[0], reg_addr, value, page=chip[1])

        def stopped():
            return bool(reg() & bit) == set_stops

        def set_off(on):
            # A read-modify-write racing the firmware's own masking (its lock saves and puts back these bits): check
            # the bit held a moment later and write again if not, so the source is never left masked
            for _ in range(5):
                v = reg()
                reg(v | bit if on == set_stops else v & ~bit)
                time.sleep(0.05)
                if stopped() == on:
                    return
            pytest.fail(f"the interrupt bit 0x{bit:08X} would not {'stop' if on else 'start'} the copy")

        def put_back():
            # The bit on again whatever else failed: a link error on one try isn't the last word
            for i in range(3):
                try:
                    if stopped():
                        set_off(False)
                    return
                except DebugLinkError:
                    if i == 2:
                        raise
                    time.sleep(0.2)

        def stays_off():
            # The firmware's own lock sets some of these bits for a moment (set_off's comment): off on every one of
            # a few reads, not one
            for _ in range(5):
                if not stopped():
                    return False
                time.sleep(0.02)
            return True

        # Just before the write: a restart before it is not the provider's answer to it (after it would race the
        # 200 ms watchdog). Outside the try below: a view that fails is a failure, not a missing CHIP_REG
        r0 = as_int(radio.view(["air"]).get("airp.copy_restarts")) or 0
        try:
            if stays_off():
                skip("no_hw", f"register 0x{reg_addr:X} bit 0x{bit:X} reads off while the copy runs: not the copy's "
                     "interrupt on this board")
            set_off(True)
        except DebugLinkError as e:
            try:  # a write that went through before the error: never leave the copy off
                put_back()
            except DebugLinkError:
                pass
            skip("not_built", f"CHIP_REG can't reach the copy's interrupt bit (status {e.status})")
        recovered = False
        try:
            # Halves come every 32 ms: more than 2 in 100 ms with the bit off, and no watchdog restart in between
            # (one 200 ms after the last half brings them back), means the bit isn't what stops them
            v = radio.view(["air"])
            h0 = as_int(v.get("airp.halves")) or 0
            time.sleep(0.1)
            v = radio.view(["air"])
            if (as_int(v.get("airp.halves")) or 0) > h0 + 2 and (as_int(v.get("airp.copy_restarts")) or 0) == r0:
                skip("no_hw", f"halves still came with register 0x{reg_addr:X} bit 0x{bit:X} off ({h0}->"
                     f"{v.get('airp.halves')}): not the copy's interrupt on this board")
            end = time.monotonic() + RECOVER_S
            while True:
                a1 = radio.view(["air"])
                on_again = not stopped()
                if (as_int(a1.get("airp.copy_restarts")) or 0) > r0 and on_again:
                    break
                assert time.monotonic() < end, \
                    (f"copy interrupt left off, no half for {RECOVER_S} s: copy_restarts {r0}->"
                     f"{a1.get('airp.copy_restarts')}, turned on again by the provider: {on_again}")
                time.sleep(0.1)
            recovered = True
        finally:
            try:
                put_back()
            except Exception as e:
                if recovered:
                    raise
                # The assertion above is the real failure: a clean-up error must not replace it
                print(f"\ncould not put the copy's interrupt bit back: {e!r}")
        time.sleep(0.5)
        a2 = radio.view(["air"])
        # From the later view: the count rises in the provider's poll, the record a moment after it. The record is
        # the first since start-up or a stats reset: new from this restart when the session began without one
        assert a2.get("airp.copy_lost_regs"), "the first loss's words are missing (airp.copy_lost_regs)"
        if not as_int(a0.get("airp.copy_lost_ms")):
            assert as_int(a2.get("airp.copy_lost_ms")), "this restart was not recorded (airp.copy_lost_ms 0)"
        got.update(restarts=(r0, as_int(a2.get("airp.copy_restarts"))), regs=a2.get("airp.copy_lost_regs"),
                   halves=(as_int(a1.get("airp.halves")), as_int(a2.get("airp.halves"))))
        # 500 ms holds about 15 halves (one every 32 ms)
        assert got["halves"][1] >= got["halves"][0] + 10, f"the halves did not come again: {got['halves']}"

    v0, v1 = rx_call(radio, sdr_bench, pytestconfig, "4800", RX_VOICE_FRAMES, before=lose_request)
    print(f"\ncopy interrupt left off: copy_restarts {got['restarts'][0]}->{got['restarts'][1]}, first loss's words "
          f"{got['regs']}, halves {got['halves'][0]}->{got['halves'][1]} in 500 ms; nxdn rx_calls "
          f"{v0.get('nxdn.rx_calls')}->{v1.get('nxdn.rx_calls')}")
    assert (as_int(v1.get("nxdn.rx_calls")) or 0) == (as_int(v0.get("nxdn.rx_calls")) or 0) + 1, \
        "no call received after the copy was set up again"
    assert v1.get("nxdn.src") == str(TEST_UNIT) and v1.get("nxdn.dst") == str(TEST_GROUP)


@pytest.mark.feature("nxdn")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.parametrize("rate", list(RATES))
def test_nxdn_rx_speech(radio, sdr_bench, pytestconfig, rate):
    ambe = speech_file(pytestconfig, "--ambe", 9)
    if radio.view(["dmr"]).get("dmr.codec") != "1":
        skip("not_built", "no vocoder merged in this firmware (dmr.codec=0): voice can't play")
    frames = min(SPEECH_FRAMES[rate], os.path.getsize(ambe) // 9)
    keys = ["voice.rx_in", "voice.rx_frames", "voice.rx_concealed", "voice.rx_silence", "voice.rx_lost",
            "voice.rx_overflows", "voice.rx_bad", "voice.rx_underruns"]
    got = {}

    def before():
        radio.reset_counters()
        got["before"] = radio.counters()[1]
        got["audio"] = radio.view(["audio"])

    v0, v1 = rx_call(radio, sdr_bench, pytestconfig, rate, frames, ["--voice-file", ambe], before)
    time.sleep(1.5)                     # playback drains
    d = counter_deltas(got["before"], radio.counters()[1], keys)
    stats = radio.view(["dmr_stats"])
    print(f"\nnxdn speech at {rate} bit/s: sent {frames} voice frames; nxdn voice "
          f"{v0.get('nxdn.voice')}->{v1.get('nxdn.voice')}, played {v0.get('nxdn.played')}->{v1.get('nxdn.played')}; "
          f"voice path: {d}; peak {stats.get('voice.rx_peak')}, bit errors {stats.get('voice.rx_bit_errors')}")
    assert (as_int(v1.get("nxdn.rx_calls")) or 0) == (as_int(v0.get("nxdn.rx_calls")) or 0) + 1, "no call received"
    if radio.view(["dmr"]).get("dmr.modem_voice") == "1":
        # The modem plays the voice itself: the frames go to it, past the voice path's counters and its peak
        grew = {k: (as_int(v1.get(f"nxdn.{k}")) or 0) - (as_int(v0.get(f"nxdn.{k}")) or 0)
                for k in ("modem_frames", "modem_refused", "voice")}
        print(f"modem voice: {grew}")
        assert grew["modem_refused"] == 0, f"the modem refused to play the call: {grew}"
        # At most what the engine decoded (a 9600 call is padded past the frames asked for)
        assert frames - SPEECH_LATE <= grew["modem_frames"] <= grew["voice"], \
            f"frames to the modem's vocoder {grew['modem_frames']} of {frames}: {grew}"
        return
    assert frames - SPEECH_LATE <= d["voice.rx_in"] <= frames, \
        f"frames into the voice layer {d['voice.rx_in']} of {frames}: {d}"
    assert d["voice.rx_frames"] >= d["voice.rx_in"] - 3, f"frames played {d['voice.rx_frames']}: {d}"
    for k in ("voice.rx_silence", "voice.rx_bad", "voice.rx_lost", "voice.rx_overflows"):
        assert d[k] == 0, f"{k} = {d[k]}: {d}"
    peak = stats.get("voice.rx_peak")
    assert peak is not None and int(peak) >= PEAK_MIN, \
        f"decoded speech peaks at {peak} (silent output: wrong bits into the decoder?): {d}"
    # A board whose chip keeps I2S off the speaker in the FM copy plays through its prompt FIFO (gotchas.md 1.14): every
    # block of the call goes there, with no gaps after the first block and none refused
    a0, a1 = got["audio"], radio.view(["audio"])
    fifo = {k: (as_int(a1.get(f"audio.fifo_{k}")) or 0) - (as_int(a0.get(f"audio.fifo_{k}")) or 0)
            for k in ("chunks", "gaps", "full")}
    print(f"speaker FIFO: {fifo}" if fifo["chunks"] else "speaker FIFO: not used on this radio")
    if fifo["chunks"]:
        assert fifo["chunks"] >= d["voice.rx_frames"] * 5 * 9 // 10, f"FIFO chunks for {d['voice.rx_frames']} frames: {fifo}"
        assert fifo["gaps"] <= FIFO_GAPS_MAX and fifo["full"] == 0, f"speaker FIFO: {fifo}"


FIFO_GAPS_MAX = 2      # silent chunks (4 ms each) the speaker FIFO may get in a call: none expected once primed
SCAN_CALLS = 4          # chances the scan gets on the NXDN channel before a scan test gives up (a zone scan: more,
                        # rfoundry_hil.scan_calls)
SCAN_VOICE_FRAMES = 120 # 2.4 s a call: longer than a scan's round of a short zone
SCAN_KEY_S = 8.0        # each keying repeats the call this long: a round of a 16-channel zone with two probes takes 5-6 s


@pytest.mark.hil_channels("dmr", "watch")
@pytest.mark.feature("nxdn")
@pytest.mark.feature("scan")
@pytest.mark.needs_switch("NXDN")   # "scan" is required on a radio without NXDN: its skip there is excused
@pytest.mark.rf
@pytest.mark.codeplug_write
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.parametrize("kind", ["zone", "dual"])
def test_nxdn_scan_from_bench(radio, sdr_bench, pytestconfig, kind):
    sdr_bench.need_fsk4_symbols()      # before any codeplug work
    import nxdntool
    import cps_client
    from test_cps import stored_channel
    mhz = rig(pytestconfig, "nxdn-mhz")
    v = nxdn_view(radio)
    if "NXDN" not in radio.features():
        skip("not_built", "NXDN isn't in the radio's feature list")
    if (as_int(v.get("nxdn.fit4800")) or 0) & AIR_FIT_RX == 0:
        skip("no_hw", "the radio's air interface can't receive NXDN at 4800 bit/s")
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
    baud, dev = RATES["4800"]
    with radio.hil_edit(lambda img: make_nxdn(img, number, round(mhz * 1e6))):
        radio.wait_for(lambda x: x.get("ch.kind") == str(KIND_NXDN) and x.get("nxdn.on") == "1", 5.0,
                       sections=("core", "channel", "nxdn"), what="the stored NXDN channel running")
        if kind == "dual":
            radio.link.scan("dual", (as_int(core.get("zone_pos"), 0) + 1) % as_int(core.get("zone_size"), 1))
        else:
            radio.link.scan("zone")
        held = None
        try:
            radio.wait_for(lambda x: x.get("scan") == kind, 1.0, sections=("features",), what=f"scan={kind}")
            with tempfile.TemporaryDirectory() as tmp, sdr_bench.lease():
                path, exp = os.path.join(tmp, "call.dibits"), os.path.join(tmp, "call.json")
                try:
                    nxdntool.run(["gen", path, exp, "--ran", STORED_RAN, "--group", 1, "--src", TEST_UNIT,
                                  "--voice-frames", SCAN_VOICE_FRAMES, "--lead", baud // 4,
                                  "--voice-file", speech_file(pytestconfig, "--ambe", 9)])
                except SystemExit as e:
                    pytest.fail(f"nxdntool: {e}")
                with open(path, "rb") as f:
                    data = f.read()
                n = len(data) * 4
                assert n <= FSK4_HEX_MAX, f"the call holds {n} symbols, past {FSK4_HEX_MAX}"
                # The call repeats for a zone round or more (a stop mid-call takes it as a late entry), inside the
                # board's key-up
                key_s = min(SCAN_KEY_S, sdr_bench.max_key_s(SCAN_KEY_S + 2) - 2)
                reps = max(1, int(key_s * baud / n))
                held, sent, chances = scan_until_held(
                    radio, kind, as_int(core.get("zone_size"), 0), number, "nxdn",
                    lambda: sdr_bench.tx_start("fsk4", mhz, None, air="nxdn", max_s=reps * n / baud + 1, symbols=n, hex=data.hex(),
                                               shape=SHAPE, baud=baud, dev_hz=dev, clip_hz=4064, repeat=reps),
                    SCAN_CALLS, reps * n / baud + 30)
        finally:
            radio.link.scan("cancel")
            radio.wait_for(lambda x: x.get("scan") == "off", 3.0, sections=("features",), what="scan off")
    assert held is not None, \
        f"the {kind} scan never held on channel {number}: {sent} keyings, {chances} heard for a second where the scan stopped"
    print(f"\n{kind} scan held on channel {number}: {held.get('nxdn.src')} -> {held.get('nxdn.dst')}, "
          f"RAN {held.get('nxdn.ran')}")
    assert held.get("nxdn.dst") in ("1", "0"), held        # 0: held before the call's addresses were read
