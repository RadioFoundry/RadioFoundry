# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""P25 on the radio (docs/spec/p25.md 7). Transmit tests require --allow-rf.

test_p25_pattern_off_air: select all seven bench signals and capture the 1011 Hz LDUs on the SDR bench.

test_p25_channel_switch: the channel on view becomes P25 by a temporary mode change (the debug link's mode request,
debuglink.md 3.8 op 31); the p25 view section must show the engine running (`p25.on=1`, no new `begin_fails`) and,
where the provider counts it, the receive load at idle (`p25.rx_work_us / p25.rx_span_us`, at most MAX_IDLE_LOAD).
Undoing the temporary change brings the channel's own mode back with the engine stopped, and a DMR channel's call
stack running again.

test_p25_settings: the P25 settings (op 42, RAM only) round trip through the p25 view and are put back.

test_p25_stored_channel (opt-in: --allow-codeplug-write; nothing is sent): the HIL zone's DMR channel is made a stored
P25 channel over the fast codeplug protocol (Radio.hil_edit) (p25-codeplug.md 2): its record the safe stand-in, DMR and
receive only, and a tag of kind 2 with no system, receive only, NAC STORED_NAC both ways and normal squelch in the
codeplug settings area. The radio must read it back as that kind (`ch.kind=2`), run P25 on it (`mode=p25`, `p25.on=1`)
with the channel's parameters, not the settings' (`p25.run.rx_nac`, `p25.run.tx_nac`, `p25.run.rx_tgid=0`,
`p25.run.talkaround` 1 on a simplex or direct-mode channel, else 2), and drop it again once the edit is taken back.
Skipped where the settings area isn't valid and where the radio can't carry P25 (no P25 in its feature list).

test_p25_stored_channel_tx (opt-in: --allow-rf --allow-service-stop --allow-codeplug-write --p25-mhz MHz; the radio
transmits): the HIL zone's DMR channel is made a stored P25 channel that transmits, simplex on --p25-mhz with NAC
STORED_NAC, keyed once at the lowest power and decoded off air as in test_p25_tx_off_air: the call must carry the
channel's NAC, talk target and unit ID (`p25.run.*`), not the settings'.

test_p25_tx_off_air (opt-in: --allow-rf --allow-service-stop --p25-mhz MHz; the radio transmits, the bench only
receives): the VFO on --p25-mhz in P25 at the lowest power keys for PTT_S through the debug link while the bench's
receive board records its FM discriminator (the rx op's disc stream). tools/bench/p25tool.py (the firmware's own
framer and call layer, built for the host) decodes it. Pass criteria:
- one call: a header first with the radio's NAC (p25.tx_nac) and talk group (p25.tx_dst), a terminator last;
- LDU1 and LDU2 in turn, every LDU1's link control with the radio's ID (p25.unit_id, else dmr.own_id) and the talk group, every LDU2's
  encryption sync clear;
- the LDUs back to back: 180 ms apart (+-0.5 ms), as many as the over's length gives (within two);
- every unit's NID decoded with at most MAX_NID_ERRS bit errors; no link control or encryption sync failure;
- the outer deviation the soft modem measures at its syncs (median) within DEV_PCT of 1800 Hz;
- on the radio: p25.tx_calls one more, no p25.tx_underruns;
- no voice frame bad and the corrected bits at most MAX_CORRECTED of the voice bits. More than FAIL_BAD of the frames
  bad or FAIL_CORRECTED of the bits corrected fails; between the two the test skips as inconclusive, since a bench
  receiver's own noise gives that much (test_p25_stored_channel_tx judges its over the same way).
The carrier offset the soft modem measures is printed, not judged: it includes the bench board's own error.

test_p25_tx_refused_no_codec (opt-in: --allow-rf --p25-mhz MHz, in case a regression keys): on a build without the
P25 voice codec (p25v.built=0, a board with no microphone path to the MCU), PTT on the VFO in P25 on --p25-mhz must be
refused with tx_deny=air_no_tx, the state never tx and no P25 call counted. Elsewhere skipped: test_p25_tx_off_air
checks the over. The transmit tests skip on such a build.

test_p25_rx_from_bench (opt-in: --allow-rf --allow-service-stop --p25-mhz MHz; the bench transmits, the radio only
receives; the speaker plays the call's voice frames): the VFO on --p25-mhz in P25, receiving every talk group, while
the bench's fsk4 transmitter plays a call p25tool.py gen writes: a header, RX_PAIRS LDU pairs from RX_SRC to talk
group RX_TG with the radio's receive NAC, a terminator. On the radio: one reception more (p25.rx_calls) from that
unit to that talk group (p25.src, p25.dst), at least the call's voice frames less one LDU (p25.voice), at most
MAX_RX_BAD of them bad, no link control failure, and voice frames played where the build has the decoder
(p25v.frames).

test_p25_rx_offset[-500|500] (the same opt-ins): test_p25_rx_from_bench's call with the bench's carrier RX_OFFSET_HZ
below and above --p25-mhz (the fsk4 transmitter's offset_hz), the same pass criteria. A bench board whose done record
doesn't give the offset back skips (bench).

test_p25_rx_bench_framer (the same opt-ins; the bench transmits, the radio only receives): the same check as
test_p25_rx_from_bench, but the bench's own P25 framer plays the call (its p25 mode, one FDMA carrier on --p25-mhz),
and the radio must count the voice frames the bench reports sent (call_frames) less one LDU. Skipped where the bench
has no p25 mode or doesn't report call_frames.

test_p25_rx_speech (the same opt-ins; the bench transmits, the radio only receives): the same call with speech as its
voice frames, the first RX_PAIRS * 18 (72) of tests/data/voice/test_transmission.imbe (104 full-rate frames, 11
bytes each) or of the --imbe FILE given; a shorter file's last frame repeats to fill the LDU pairs. On the radio: one reception more from
RX_SRC to RX_TG; at least the call's voice frames less one LDU into the voice path (p25v.in), all but 3 of them
played, none bad or overflowed, and the decoded PCM peaking at PEAK_MIN or more (p25v.peak): the radio's decoder
decoded speech, not noise. What the speaker plays is not measured. Skipped without CONFIG_IMBE (p25v.built=0).

test_p25_trunk_follow (opt-in: --p25-trunk-channel NAME; nothing is sent, PTT is not pressed): the stored P25 trunked
channel of that name, its system's control channel heard at the rig (p25-trunking.md 7). The radio must run P25 on it
(`mode=p25`, `ch.kind=3`), the follower must hold a control channel (`p25t.state=2`) within CC_WAIT_S with most blocks
decoded (CRC failures at most MAX_CRC_FAIL of them), and the system it names must be the one the codeplug gives (when
that isn't "any"; printed). For FOLLOW_WAIT_S it watches for a call it follows: one followed counts a reception
(`p25.rx_calls`), and the follower is back on the control channel afterwards. No call in that time is printed, not
failed: traffic is the system's. Leaving the channel stops the follower (`p25t.on=0`). Skipped without
CONFIG_P25_TRUNK, and where the board can't carry P25 (the channel stays parked).

test_p25_trunk_tx (opt-in: --allow-rf --allow-service-stop --allow-codeplug-write --p25-cc-mhz MHz --p25-cc-in-mhz MHz
--p25-voice-mhz MHz; the bench and the radio transmit): the HIL zone's DMR channel is made a stored P25 trunked channel
over the fast codeplug protocol (p25-codeplug.md 3, channel-modes.md 7): its record the stand-in on the control channel
pair, a tag of kind 3 with transmit on, and a system that takes WACN SITE_WACN, system SITE_SYSID, NAC SITE_NAC with one
control channel at --p25-cc-mhz, its inbound frequency --p25-cc-in-mhz (the offset a multiple of 250 kHz) and one
identifier, taken back afterwards. The bench plays a control channel that p25tool.py cc writes (p25-trunking.md 8) with,
in turn, one a unit, the answers to the radio's unit and talk group (p25.run.unit_id, p25.run.tx_dst) and a grant of a
voice channel whose inbound side is --p25-voice-mhz: an answer counts only once the radio asked. Each play is PLAY_S
long (inside a bench board's key time), and the bench's receive board records one frequency per play, from the request
on:
1. The inbound frequency. The radio must hold the control channel (p25t.state=2), register and affiliate (p25t.reg=4);
   then PTT for TRUNK_PTT_S. Off air (p25tool.py decode --inbound): a registration request with the site's WACN and
   system ID and the radio's unit, an affiliation request and a voice request for its talk group. On the radio: a
   request sent (p25t.req_tx), a grant taken (p25t.req_grant), a call sent (p25.tx_calls) on the voice channel
   (p25t.talk_hz).
2. The voice channel's inbound frequency: PTT again once the radio is back on the control channel, still registered.
   Off air: a conventional call, a header first, LDU1s with the radio's unit and talk group, a terminator last.
After each call the radio is back on the control channel with the request idle (p25t.req=0). Skipped without
CONFIG_P25_TRUNK, where the bench board has no fsk4 transmitter or no FM receiver, where the settings area isn't ours to
write or has no free system number, and where the radio has no unit ID or talk group to ask with (p25t.tx=0).

test_p25_trunk_rx (opt-in: --allow-rf --allow-service-stop --allow-codeplug-write --p25-cc-mhz MHz
--p25-voice-out-mhz MHz; the bench transmits, the radio only receives): the HIL zone's DMR channel is made a stored P25
trunked channel the same way, but with transmit off on a listen-only system, so the radio never keys (p25t.tx=0), and
without an identifier: the radio learns the plan from the control channel. One bench transmitter plays the site in one
keying (its p25 site mode): the control channel at --p25-cc-mhz, which grants the channel's talk group
(p25.run.tx_dst) a call from another unit, RX_SRC, and that call on --p25-voice-out-mhz. The radio must hold the
control channel, follow the grant (p25t.follows) to the voice channel's frequency (p25t.voice_hz), receive the call
(p25.rx_calls, at least one LDU pair's voice frames, its unit and talk group from the link control, frames played) and
be back on the control channel while the site still plays. The edit is taken back afterwards. Skipped as
test_p25_trunk_tx is, and where the bench board has no p25 site mode.

test_p25_trunk_phase2_load (opt-in: --allow-rf --allow-service-stop --allow-codeplug-write --p25-site-mhz MHz; the bench
transmits, the radio only receives): one Phase 2 call of P2_LOAD_S from the site of --p25-site-mhz, its speech
repeated to fill it. The radio must not restart, its idle task must run at least every P2_LOAD_GAP_MS (watchdog.max_gap_ms), the receive path
must take less than P2_LOAD_MAX of the time (airp.rx_work_us over airp.rx_span_us), the decoded speech must peak at
MIX_PEAK_MIN or more, and at least P2_VOICE_MIN of the voice frames sent must arrive good (p25t.p2_voice less
p25t.p2_voice_bad). Skipped where the build doesn't follow Phase 2 calls and where the bench sends no speech.

Skipped without CONFIG_P25, on a channel in a listen-only band, and in hotspot mode."""
import json
import os
import statistics
import subprocess
import tempfile
import time
import zlib

import pytest

from rfoundry_hil import DebugLinkError, as_int, scan_until_held, skip, speech_file
from hil_config import rig

# Receive work over the signal it covered, P25 running with nothing on the channel. The soft demodulator runs on
# every sample whether a call is there or not, so idle is close to the busy figure
MAX_IDLE_LOAD = float(os.environ.get("RFOUNDRY_HIL_P25_MAX_LOAD", "0.5"))


def p25_ready(radio):
    if "P25" not in radio.features():
        skip("not_built", "built without CONFIG_P25")
    radio.go_home()
    if radio.core().get("hotspot") == "1":
        skip("state", "the radio is in hotspot mode")


def p25_can_tx(radio):
    # A receive-only air interface (a board that only samples the receive signal): PTT is refused, nothing to check
    v = radio.view(["p25"])
    fit = as_int(v.get("p25.fit"))
    if fit is not None and fit & 0x2 == 0:
        skip("no_hw", "the radio's air interface can't transmit P25")
    # Built without the voice codec (no PCM path on the board): PTT is refused, test_p25_tx_refused_no_codec checks
    # that. The callers carry needs_switch("IMBE"), so bring-up excuses the skip on such a board
    if v.get("p25v.built") == "0":
        skip("not_built", "built without CONFIG_IMBE (p25v.built=0): PTT is refused")


def p25_view(radio):
    v = radio.view(["p25"])
    if v.get("p25.built") != "1":
        skip("not_built", "no p25 view section")
    return v


def load(radio):
    """(work_us, span_us) of the provider's receive since P25 started, or None when it doesn't count them."""
    v = radio.view(["p25"])
    w, s = as_int(v.get("p25.rx_work_us")), as_int(v.get("p25.rx_span_us"))
    return None if w is None or s is None else (w, s)


@pytest.mark.feature("p25")
def test_p25_channel_switch(radio):
    p25_ready(radio)
    snap = radio.snapshot()
    mode0 = radio.core().get("mode")
    if mode0 == "p25":
        skip("state", "the channel is P25 already")
    fails0 = as_int(p25_view(radio).get("p25.begin_fails")) or 0
    try:
        radio.link.dmr_fields(mode="p25")
        try:
            v = radio.wait_for(lambda x: x.get("mode") == "p25" and x.get("p25.on") == "1", 3.0,
                               sections=("core", "p25"), what="P25 running on the channel")
        except AssertionError:
            v = radio.view(["core", "p25"])
            if v.get("mode") != "p25":
                skip("state", f"the radio kept mode {v.get('mode')} (a listen-only band, or the VFO without "
                              "both modes)")
            raise
        assert (as_int(v.get("p25.begin_fails")) or 0) == fails0, "the engine did not start (begin_fails)"
        print(f"\np25: nac {v.get('p25.rx_nac')}/{v.get('p25.tx_nac')} tg {v.get('p25.rx_tgid')} "
              f"state {v.get('state')}")
        a = load(radio)
        if a is not None:
            time.sleep(3.0)
            b = load(radio)
            dw, ds = b[0] - a[0], b[1] - a[1]
            assert ds > 0, "the provider counted no receive in 3 s"
            share = dw / ds
            print(f"p25 receive load at idle: {dw} us of work over {ds} us = {share:.1%}")
            assert share <= MAX_IDLE_LOAD, f"receive takes {share:.1%} of the CPU at idle"
        assert radio.core().get("state") in ("idle", "rx")
    finally:
        if snap["vfo"] == "1":      # the VFO's mode is its own: restore() only drops a channel's mode for now
            radio.link.dmr_fields(mode=mode0)
        radio.restore(snap)
    v = radio.wait_for(lambda x: x.get("mode") == mode0 and x.get("p25.on") == "0", 3.0,
                       sections=("core", "p25"), what=f"mode {mode0} back, P25 stopped")
    if mode0 == "dmr" and "DMR" in radio.features():
        radio.wait_for(lambda x: x.get("dmr.active") == "1", 3.0, sections=("dmr",), what="the DMR stack back")


@pytest.mark.feature("p25")
def test_p25_settings(radio):
    p25_ready(radio)
    v = p25_view(radio)
    old = {k: int(v[f"p25.{k}"]) for k in ("rx_nac", "tx_nac", "rx_tgid", "talkaround", "tx_dst", "unit_id")}
    old["unit_call"] = v.get("p25.unit_call") == "1"
    try:
        radio.link.p25_settings_update(rx_nac=0xF7E, rx_tgid=4321, talkaround="on")
        v = radio.wait_for(lambda x: x.get("p25.rx_tgid") == "4321", 2.0, sections=("p25",), what="settings taken")
        assert v.get("p25.rx_nac") == str(0xF7E) and v.get("p25.talkaround") == "1"
        assert v.get("p25.tx_nac") == str(old["tx_nac"]), "a field not given changed"
    finally:
        radio.link.p25_settings(**old)
    radio.wait_for(lambda x: x.get("p25.rx_tgid") == str(old["rx_tgid"]), 2.0, sections=("p25",),
                   what="settings put back")

# --- A stored P25 channel (p25-codeplug.md 2, channel-modes.md 2) ---

STORED_NAC = 0x2A5
KIND_P25 = 2
KEY_CH_TAG = 0x0400     # codeplug-settings.md 3: channel tags, 0x0400 + channel - 1


def name_check(name):
    """The tag's check of a record's 16-octet name (channel-modes.md 2.2): FNV-1a 32, NUL-padded, halves XORed"""
    h, end = 2166136261, False
    for c in bytes(name[:16]).ljust(16, b"\0"):
        c = 0 if end or c == 0xFF else c
        end = end or c == 0
        h = ((h ^ c) * 16777619) & 0xFFFFFFFF
    return (h ^ (h >> 16)) & 0xFFFF


def area_with(area, key, value):
    """A valid settings area (codeplug-settings.md 2) with key set to value, the other entries and header as found"""
    b = bytes(area)
    hdr, n = b[5], int.from_bytes(b[6:8], "little")
    keep, at = [], 0
    while at < n:
        ln = int.from_bytes(b[hdr + at + 2:hdr + at + 4], "little")
        if int.from_bytes(b[hdr + at:hdr + at + 2], "little") != key:
            keep.append(b[hdr + at:hdr + at + 4 + ln])
        at += 4 + ln
    keep.append(key.to_bytes(2, "little") + len(value).to_bytes(2, "little") + value)
    data = b"".join(keep)
    head = bytearray(b[:hdr])
    head[6:8] = len(data).to_bytes(2, "little")
    head[8:12] = zlib.crc32(data).to_bytes(4, "little")
    out = bytes(head) + data
    assert len(out) <= len(b), "the settings area is full"
    return out + b"\xff" * (len(b) - len(out))


def make_p25(img, number, tx_hz=None):
    """Channel number of img made a stored P25 channel: the stand-in record, then its tag. Receive only on the
    record's frequencies, or with tx_hz a simplex channel there that transmits"""
    import cps_client
    _, a = cps_client.channel_addr(number)
    img[a + 0x18] = 1                   # DMR
    img[a + 0x33] |= 0x04               # receive only: the stand-in, whatever the tag allows
    if tx_hz is not None:
        img[a + 0x10:a + 0x14] = img[a + 0x14:a + 0x18] = bcd_hz(tx_hz)
    tag = bytes([KIND_P25, 0xFF]) + name_check(img[a:a + 16]).to_bytes(2, "little") \
        + bytes([0x01 if tx_hz is not None else 0])     # flag bit 0: transmit allowed
    block = bytes([0]) + (0x8000 | STORED_NAC).to_bytes(2, "little") * 2    # normal squelch, RX and TX NAC
    lo, hi = cps_client.SETTINGS_AREA
    img[lo:hi] = area_with(img[lo:hi], KEY_CH_TAG + number - 1, tag + block)


@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("p25")
@pytest.mark.codeplug_write
def test_p25_stored_channel(radio):
    p25_ready(radio)
    import cps_client
    from test_cps import stored_channel
    probe = radio.codeplug_read()
    lo, hi = cps_client.SETTINGS_AREA
    if cps_client.area_state(probe[lo:hi]) != "valid":
        skip("state", "the codeplug settings area isn't valid: the edit couldn't be taken back")
    number = stored_channel(radio, probe)
    core = radio.core()
    if core.get("am") == "1" or core.get("bcast") == "1":
        skip("state", "the channel is in a listen-only band: no P25 there")
    ch = cps_client.decode_channel(probe, number)
    _, a = cps_client.channel_addr(number)
    talkaround = ch["rx_hz"] == ch["tx_hz"] or bool(probe[a + 0x26] & 0x04)    # automatic, or direct mode set
    kind0 = radio.view(["channel"]).get("ch.kind")   # the HIL channel's kind, back after the edit
    with radio.hil_edit(lambda img: make_p25(img, number)):
        v = radio.wait_for(lambda x: x.get("ch.kind") == str(KIND_P25) and x.get("p25.on") == "1", 5.0,
                           sections=("core", "channel", "p25"), what="the stored P25 channel running")
        assert v.get("mode") == "p25", v
        assert v.get("p25.run.rx_nac") == str(STORED_NAC) and v.get("p25.run.tx_nac") == str(STORED_NAC), v
        assert v.get("p25.run.rx_tgid") == "0", v
        assert v.get("p25.run.talkaround") == ("1" if talkaround else "2"), v
    radio.wait_for(lambda x: x.get("ch.kind") == kind0 and x.get("p25.on") != "1", 5.0,
                   sections=("core", "channel", "p25"), what="the channel back as it was, P25 stopped")


PTT_S = 3.0
FSK4_HEX_MAX = 8192     # symbols the bench takes in the request itself (fsk4_bench.py)
MAX_NID_ERRS = 3        # of the NID's 64 bits (the BCH code corrects 11)
# The voice: a pass with no frame bad and at most MAX_CORRECTED of the bits corrected; a fail over FAIL_BAD of the
# frames bad or FAIL_CORRECTED of the bits corrected; inconclusive between. An ideal C4FM source sent from one bench
# board to another came through with up to 3.5 % of its voice frames bad
MAX_CORRECTED = 0.005
FAIL_BAD = 0.05
FAIL_CORRECTED = 0.02
DEV_PCT = (80, 115)     # the outer deviation, % of 1800 Hz: the bench board's discriminator scale is not calibrated
LDU_MS = 180.0


def p25_decode(job, *extra):
    """p25tool's JSON lines for an rx job's disc stream (extra: more decode options, as --inbound)"""
    import p25tool
    pcm = job.pcm.get("disc")
    if not pcm:
        skip("bench", "the bench board sent no discriminator stream (the rx op's disc)")
    rate, full = None, None
    for st in (job.header or {}).get("streams", []):
        if st.get("name") == "disc":
            rate, full = st.get("rate", (job.header or {}).get("rate")), st.get("full")
    if not rate or not full:
        skip("bench", f"the bench board gave no rate or full scale for its disc stream: {job.header}")
    with tempfile.TemporaryDirectory() as tmp:
        raw = os.path.join(tmp, "disc.raw")
        with open(raw, "wb") as f:
            f.write(pcm)
        try:
            return p25tool.run(["disc", raw, "--rate", int(round(float(rate))), "--full", full] + list(extra))
        except SystemExit as e:
            pytest.fail(f"p25tool: {e}")


@pytest.mark.feature("bench_diag")
@pytest.mark.needs_switch("P25")
@pytest.mark.needs_switch("UI_SETTINGS")
@pytest.mark.needs_switch("VFO")
@pytest.mark.needs_switch("IMBE")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_rx
def test_p25_pattern_off_air(radio, sdr_bench, pytestconfig):
    """Select all seven rows, capture the standard tone, then leave the test screen with normal PTT restored."""
    mhz = rig(pytestconfig, "p25-mhz")
    hz = round(mhz * 1e6)
    p25_ready(radio)
    if "p25.pattern" not in p25_view(radio):
        skip("not_built", "the P25 test menu needs CONFIG_BENCH_DIAG")
    p25_can_tx(radio)
    if not sdr_bench.can_fm_rx():
        skip("bench", "no FM receiver on the bench")
    with radio.vfo_session():
        radio.link.vfo_set(hz)
        radio.wait_for(lambda v: v.get("rx_hz") == str(hz), what="VFO tuned")
        radio.link.dmr_fields(mode="p25")
        radio.wait_for(lambda v: v.get("p25.on") == "1", sections=("p25",), what="P25 running")
        radio.lowest_power()
        try:
            # Settings > Advanced. P25 test follows Factory reset in a bench build with Backlight tests.
            for key in ("ok", "7", "up", "ok", "down", "down", "down", "down", "down", "ok"):
                radio.press(key)
            assert radio.screen() == "p25-test"
            for row in range(1, 8):
                assert as_int(p25_view(radio).get("p25.pattern")) == row
                radio.press("down")
            v = radio.view(["core", "p25"])
            assert v.get("tx_hz") == str(hz) and v.get("p25.pattern") == "1"
            job, grew = key_over(radio, sdr_bench, mhz, v)
        finally:
            radio.go_home()
        assert p25_view(radio).get("p25.pattern") == "0"
    assert grew == (0, 0), "test pattern counted as a voice call or the transmit queue ran dry"
    check_1011(p25_decode(job))


def check_1011(lines):
    units = [d for d in lines if d["ev"] == "unit"]
    # No terminator. The receiver can coast past the carrier, and PTT release can cut the last LDU short.
    while units and units[-1]["no_sync"]:
        units.pop()
    assert abs(len(units) - PTT_S * 1000 / LDU_MS) <= 2, f"{len(units)} LDUs in {PTT_S} s"
    # The receiver may acquire sync on the second LDU. Check the payload up to the last observed sync.
    for i, u in enumerate(units, start=int(units[0]["name"] == "LDU2")):
        assert u["name"] == ("LDU1", "LDU2")[i % 2] and u["nac"] == 0x293
        assert not u["no_sync"] and 0 <= u["nid_errs"] <= MAX_NID_ERRS
        if u is not units[-1]:
            assert [f["imbe"] for f in u["voice"]] == [f"09b0880cc621f680a8260{(i + j) % 2}" for j in range(9)]


@pytest.mark.feature("p25")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_rx
@pytest.mark.needs_switch("IMBE")
def test_p25_tx_off_air(radio, sdr_bench, pytestconfig):
    mhz = rig(pytestconfig, "p25-mhz")
    hz = round(mhz * 1e6)
    p25_ready(radio)
    p25_can_tx(radio)
    if not sdr_bench.can_fm_rx():
        skip("bench", f"the bench board {sdr_bench.api_rx} has no FM receive")
    with radio.mode_session(hz):
        L = radio.link
        if radio.core().get("mode") != "p25":
            L.dmr_fields(mode="p25")
        v = radio.wait_for(lambda x: x.get("mode") == "p25" and x.get("p25.on") == "1", 3.0,
                           sections=("core", "p25"), what="P25 running")
        assert v.get("tx_hz") == str(hz), f"the radio transmits on {v.get('tx_hz')}, not {hz}"
        radio.lowest_power()
        nac, tg, src = (int(v[f"p25.{k}"]) for k in ("tx_nac", "tx_dst", "unit_id"))
        if src == 0:        # no P25 unit ID set: the radio's DMR ID
            src = as_int(radio.view(["dmr"]).get("dmr.own_id")) or 0
        group = v.get("p25.unit_call") != "1"
        job, grew = key_over(radio, sdr_bench, mhz, v)
    check_over(p25_decode(job), nac, tg, src, group, grew)


# Optional: only a build without the P25 voice codec can run it, and the default build has the codec
@pytest.mark.feature("p25", optional=True)
@pytest.mark.radio_tx
def test_p25_tx_refused_no_codec(radio, pytestconfig):
    mhz = rig(pytestconfig, "p25-mhz")
    hz = round(mhz * 1e6)
    p25_ready(radio)
    if p25_view(radio).get("p25v.built") != "0":
        skip("not_built", "built with the P25 voice codec: PTT transmits (test_p25_tx_off_air)")
    with radio.mode_session(hz):
        L = radio.link
        if radio.core().get("mode") != "p25":
            L.dmr_fields(mode="p25")
        v = radio.wait_for(lambda x: x.get("mode") == "p25" and x.get("p25.on") == "1", 3.0,
                           sections=("core", "p25"), what="P25 running")
        # A regression would key: only on the run's P25 frequency, at the lowest power
        assert v.get("tx_hz") == str(hz), f"the radio transmits on {v.get('tx_hz')}, not {hz}"
        radio.lowest_power()
        calls0 = as_int(v.get("p25.tx_calls")) or 0
        deny = None
        L.ptt(True, 3000)
        try:
            end = time.monotonic() + 2.0
            while time.monotonic() < end:
                c = radio.core()
                assert str(c.get("state", "")).lower() != "tx", "PTT keyed P25 without a voice codec"
                deny = c.get("tx_deny") or deny
                time.sleep(0.1)
        finally:
            L.ptt(False)
        assert deny == "air_no_tx", f"tx_deny {deny!r}, not air_no_tx"
        assert (as_int(radio.view(["p25"]).get("p25.tx_calls")) or 0) == calls0, "a P25 call was counted"


def key_over(radio, sdr_bench, mhz, v0):
    """One over of PTT_S recorded by the bench on mhz. Returns (the capture's job, how much the radio's p25.tx_calls
    and p25.tx_underruns grew since the view v0)"""
    with sdr_bench.lease():
        job = sdr_bench.fm_rx_start(mhz, PTT_S + 4, bw=16000, streams="disc")
        time.sleep(0.5)
        radio.ptt_for(PTT_S)
        radio.wait_for(lambda x: x.get("state") != "tx", timeout=3, what="TX ended")
        done = job.wait(PTT_S + 20)
    if done.get("gap_samples"):
        skip("bench", f"the bench board lost samples (gap_samples {done['gap_samples']})")
    v = radio.view(["p25"])
    return job, tuple((as_int(v.get(f"p25.{k}")) or 0) - (as_int(v0.get(f"p25.{k}")) or 0)
                      for k in ("tx_calls", "tx_underruns"))


def sync_offset(lines):
    """The carrier offset the soft modem fitted at its syncs (p25tool's lines; median, Hz), None where it measured no
    level. Fitted to the sync's known symbols, it leaves out the mean of the symbols sent"""
    syncs = [d for d in lines if d["ev"] == "sync" and "outer_hz" in d]
    return statistics.median(d["offset_hz"] for d in syncs) if syncs else None


def check_over(lines, nac, tg, src, group, grew):
    """The pass criteria of an over decoded off air (p25tool's lines): one call from src with nac, to talk group tg
    (group) or unit tg"""
    units = [d for d in lines if d["ev"] == "unit"]
    stats = next(d for d in lines if d["ev"] == "stats")
    syncs = [d for d in lines if d["ev"] == "sync" and "outer_hz" in d]
    names = [u["name"] for u in units]
    print(f"\np25 off air: {len(units)} units {' '.join(names)}")
    print(f"framer {stats['framer']}, call {stats['call']}")
    assert units, "nothing decoded"
    c = stats["call"]
    assert c["calls"] == 1, f"{c['calls']} calls"
    assert names[0] == "HDU", f"the call starts with {names[0]}, not a header"
    assert names[-1] in ("TDU", "TDULC"), f"the call ends with {names[-1]}, not a terminator"
    hdr = units[0].get("hdr")
    assert hdr is not None and hdr["algid"] == 0x80, f"header: {hdr}"
    if group:
        assert hdr["tgid"] == tg, f"header talk group {hdr['tgid']}, the radio's {tg}"
    for u in units:
        assert u["nac"] == nac, f"{u['name']} NAC {u['nac']:03X}, the radio's {nac:03X}"
        assert u["nid_errs"] <= MAX_NID_ERRS, f"{u['name']} NID with {u['nid_errs']} bit errors"
    ldus = [u for u in units if u["name"] in ("LDU1", "LDU2")]
    assert [u["name"] for u in ldus] == ["LDU1", "LDU2"] * (len(ldus) // 2) + ["LDU1"] * (len(ldus) % 2), \
        f"LDUs not in turn: {names}"
    for u in ldus:
        if u["name"] == "LDU1":
            lc = u.get("lc") or {}
            assert lc.get("src") == src, f"LDU1 source {lc.get('src')}, the radio's {src}"
            if group:
                assert lc.get("lcf") == 0 and lc.get("tgid") == tg, f"LDU1 link control {lc}"
            else:
                assert lc.get("lcf") == 3 and lc.get("dst") == tg, f"LDU1 link control {lc}"
        else:
            assert (u.get("es") or {}).get("algid") == 0x80, f"LDU2 encryption sync {u.get('es')}"
    gaps = [(b["t_us"] - a["t_us"]) / 1000 for a, b in zip(ldus, ldus[1:])]
    assert all(abs(g - LDU_MS) <= 0.5 for g in gaps), f"LDU spacing {min(gaps):.2f}-{max(gaps):.2f} ms"
    want = PTT_S * 1000 / LDU_MS
    assert abs(len(ldus) - want) <= 2, f"{len(ldus)} LDUs in a {PTT_S} s over (about {want:.0f})"
    assert c["lc_fail"] == 0 and c["es_fail"] == 0, f"LC fails {c['lc_fail']}, ES fails {c['es_fail']}"
    assert syncs, "the soft modem measured no level"
    outer = statistics.median(d["outer_hz"] for d in syncs)
    offset = sync_offset(lines)
    print(f"outer deviation {outer:.0f} Hz ({outer / 18:.1f} % of 1800), carrier offset {offset:+.0f} Hz (not judged)")
    assert DEV_PCT[0] <= outer / 18 <= DEV_PCT[1], f"outer deviation {outer:.0f} Hz"
    assert grew[0] == 1, f"the radio counted {grew[0]} P25 calls"
    assert grew[1] == 0, "the air ran dry during the call"
    # The voice last: every other check passed, so errors between the limits are the receiver's to explain
    bad, share = c["voice_bad"], c["voice_bits"] / max(1, c["voice"] * 144)
    voice = f"{bad} of {c['voice']} voice frames bad, {c['voice_bits']} bits corrected ({share:.3%})"
    print(voice)
    assert bad <= FAIL_BAD * c["voice"] and share <= FAIL_CORRECTED, voice
    if bad or share > MAX_CORRECTED:
        skip("inconclusive", f"{voice}: within a bench receiver's noise, rerun with a cleaner receiver")


@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("p25")
@pytest.mark.radio_tx
@pytest.mark.codeplug_write
@pytest.mark.bench_service
@pytest.mark.sdr_rx
@pytest.mark.needs_switch("IMBE")
def test_p25_stored_channel_tx(radio, sdr_bench, pytestconfig):
    mhz = rig(pytestconfig, "p25-mhz")
    hz = round(mhz * 1e6)
    p25_ready(radio)
    p25_can_tx(radio)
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
    with radio.hil_edit(lambda img: make_p25(img, number, hz)):
        v = radio.wait_for(lambda x: x.get("ch.kind") == str(KIND_P25) and x.get("p25.on") == "1", 5.0,
                           sections=("core", "channel", "p25"), what="the stored P25 channel running")
        assert v.get("mode") == "p25", v
        assert v.get("rx_hz") == str(hz) and v.get("tx_hz") == str(hz), \
            f"the channel is on {v.get('rx_hz')} / {v.get('tx_hz')}, not {hz}"
        assert v.get("p25.run.tx_nac") == str(STORED_NAC), v
        radio.lowest_power()
        tg, src = (as_int(v.get(f"p25.run.{k}")) or 0 for k in ("tx_dst", "unit_id"))
        if src == 0:        # no P25 unit ID set: the radio's DMR ID
            src = as_int(radio.view(["dmr"]).get("dmr.own_id")) or 0
        job, grew = key_over(radio, sdr_bench, mhz, v)
    radio.wait_for(lambda x: x.get("ch.kind") == kind0 and x.get("p25.on") != "1", 5.0,
                   sections=("core", "channel", "p25"), what="the channel back as it was, P25 stopped")
    check_over(p25_decode(job), STORED_NAC, tg, src, v.get("p25.run.unit_call") != "1", grew)


# --- Receive: a call the bench plays ---

RX_PAIRS = 4            # LDU pairs: with the header and the terminator the call goes in one request
RX_SRC, RX_TG = 1234567, 4001
MAX_RX_BAD = 0.05       # of the voice frames heard
NAC_DEFAULT = 0x293
RX_OFFSET_HZ = 500      # the bench's carrier off the channel, as test_dmr_audio_rx_offset's


def rx_call(radio, sdr_bench, pytestconfig, extra=(), framer=None, offset_hz=0):
    """The VFO on --p25-mhz in P25, every talk group, while the bench plays one call p25tool.py gen writes (RX_PAIRS
    LDU pairs from RX_SRC to RX_TG, extra its other options). With framer (a dict), the bench's own P25 framer plays
    the call instead, as one FDMA carrier, and framer gets its done record. offset_hz: the file's carrier that far
    from the frequency. Returns the view's core and p25 sections before and after."""
    import p25tool
    if not {"--voice", "--random-voice", "--voice-file"} & set(map(str, extra)):
        extra = list(extra) + ["--voice-file", speech_file(pytestconfig, "--imbe", 11)]     # speech: a listener hears words
    mhz = rig(pytestconfig, "p25-mhz")
    hz = round(mhz * 1e6)
    v = p25_view(radio)
    old = {k: int(v[f"p25.{k}"]) for k in ("rx_nac", "tx_nac", "rx_tgid", "talkaround", "tx_dst", "unit_id")}
    old["unit_call"] = v.get("p25.unit_call") == "1"
    nac = old["rx_nac"] if old["rx_nac"] < 0xF7E else NAC_DEFAULT      # 0xF7E, 0xF7F: any NAC
    with radio.mode_session(hz):
        L = radio.link
        try:
            L.p25_settings_update(rx_tgid=0)
            if radio.core().get("mode") != "p25":
                L.dmr_fields(mode="p25")
            v0 = radio.wait_for(lambda x: x.get("mode") == "p25" and x.get("p25.on") == "1"
                                and x.get("p25.rx_tgid") == "0", 3.0, sections=("core", "p25"),
                                what="P25 running")
            with tempfile.TemporaryDirectory() as tmp, sdr_bench.lease():
                if framer is not None:
                    s = RX_PAIRS * 0.36 + 0.2       # RX_PAIRS LDU pairs of 360 ms; the bench counts what went out
                    tx = sdr_bench.tx_start("p25", mhz, None, max_s=s + 4, seconds=s + 2, voice="pattern", nac=nac,
                                            calls=[{"freq": mhz, "tg": RX_TG, "src": RX_SRC, "phase": 1,
                                                    "start_s": 1.0, "s": s}],
                                            carriers=[{"freq": mhz, "chan": "fdma"}])
                    done = tx.wait(s + 30) or {}
                    framer.update(done.get("done", done))
                    v1 = radio.wait_for(lambda x: x.get("p25.rx") != "1", 3.0, sections=("core", "p25"),
                                        what="the reception ended")
                    return v0, v1
                path, exp = os.path.join(tmp, "call.dibits"), os.path.join(tmp, "call.json")
                p25tool.run(["gen", path, exp, "--nac", f"{nac:x}", "--tg", RX_TG, "--src", RX_SRC, "--pairs", RX_PAIRS,
                             "--lead", 96, "--tail", 48] + list(extra))
                with open(exp) as f:
                    n = json.load(f)["total_syms"]
                assert n <= FSK4_HEX_MAX, f"the call holds {n} symbols, past {FSK4_HEX_MAX}"
                with open(path, "rb") as f:
                    data = f.read()
                tx = sdr_bench.tx_start("fsk4", mhz, None, air="p25", max_s=n / 4800 + 2, symbols=n, hex=data.hex(), shape="c4fm",
                                        clip_hz=4064, offset_hz=offset_hz or None)
                done = tx.wait(n / 4800 + 30)
            if float(done.get("offset_hz") or 0) != offset_hz:
                skip("bench", f"the bench board sent no carrier offset (its done record: {done})")
            if offset_hz:       # clip_hz limits the offset and the deviation together: one side is cut first
                print(f"\nthe bench cut {done.get('clipped')} samples to {done.get('clip_hz')} Hz")
            v1 = radio.wait_for(lambda x: x.get("p25.rx") != "1", 3.0, sections=("core", "p25"),
                                what="the reception ended")
        finally:
            L.p25_settings(**old)
    return v0, v1


@pytest.mark.feature("p25")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
def test_p25_rx_from_bench(radio, sdr_bench, pytestconfig):
    rx_from_bench(radio, sdr_bench, pytestconfig)


@pytest.mark.feature("p25")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.parametrize("offset_hz", [-RX_OFFSET_HZ, RX_OFFSET_HZ])
def test_p25_rx_offset(radio, sdr_bench, pytestconfig, offset_hz):
    rx_from_bench(radio, sdr_bench, pytestconfig, offset_hz)


def rx_from_bench(radio, sdr_bench, pytestconfig, offset_hz=0):
    """test_p25_rx_from_bench's call and pass criteria, the bench's carrier offset_hz from --p25-mhz"""
    p25_ready(radio)
    v0, v1 = rx_call(radio, sdr_bench, pytestconfig, offset_hz=offset_hz)

    def grew(key):
        return (as_int(v1.get(key)) or 0) - (as_int(v0.get(key)) or 0)

    sent = RX_PAIRS * 18
    print(f"\np25 from the bench, carrier {offset_hz:+d} Hz: calls {grew('p25.rx_calls')}, units {grew('p25.units')}, "
          f"voice frames {grew('p25.voice')} of {sent} ({grew('p25.voice_bad')} bad, {grew('p25.voice_bits')} bits "
          f"corrected), played {grew('p25v.frames') if 'p25v.frames' in v1 else 'n/a'}, from {v1.get('p25.src')} to "
          f"{v1.get('p25.dst')}, RSSI {v1.get('rssi_dbm')} dBm")
    assert grew("p25.rx_calls") == 1, f"{grew('p25.rx_calls')} receptions counted"
    assert v1.get("p25.src") == str(RX_SRC) and v1.get("p25.dst") == str(RX_TG), \
        f"the call {v1.get('p25.src')} -> {v1.get('p25.dst')}, sent {RX_SRC} -> {RX_TG}"
    assert grew("p25.voice") >= sent - 9, f"{grew('p25.voice')} voice frames of {sent}"
    assert grew("p25.voice_bad") <= MAX_RX_BAD * grew("p25.voice"), f"{grew('p25.voice_bad')} voice frames bad"
    assert grew("p25.lc_fail") == 0, f"{grew('p25.lc_fail')} link control failures"
    if "p25v.frames" in v1 and v1.get("p25v.built") == "1":
        assert grew("p25v.frames") > 0, "no voice frame played"


@pytest.mark.feature("p25")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
def test_p25_rx_bench_framer(radio, sdr_bench, pytestconfig):
    """test_p25_rx_from_bench with the bench's own P25 framer (its p25 mode, one FDMA carrier) in place of a
    p25tool.py file: the radio must count the frames the bench reports sent (call_frames)"""
    p25_ready(radio)
    done = {}
    v0, v1 = rx_call(radio, sdr_bench, pytestconfig, framer=done)

    def grew(key):
        return (as_int(v1.get(key)) or 0) - (as_int(v0.get(key)) or 0)

    sent_calls = [c for car in done.get("carriers", []) for c in car.get("call_frames") or []]
    print(f"\np25 from the bench's framer: bench {sent_calls}; calls {grew('p25.rx_calls')}, voice frames "
          f"{grew('p25.voice')} ({grew('p25.voice_bad')} bad, {grew('p25.voice_bits')} bits corrected), from "
          f"{v1.get('p25.src')} to {v1.get('p25.dst')}, RSSI {v1.get('rssi_dbm')} dBm")
    if len(sent_calls) != 1:
        skip("bench", f"the bench reports calls {sent_calls or 'none'} (no call_frames: an older gateway)")
    tg, src, _, sent = sent_calls[0]
    assert (tg, src) == (RX_TG, RX_SRC), f"the bench sent {src} -> {tg}, asked {RX_SRC} -> {RX_TG}"
    assert grew("p25.rx_calls") == 1, f"{grew('p25.rx_calls')} receptions counted"
    assert v1.get("p25.src") == str(RX_SRC) and v1.get("p25.dst") == str(RX_TG), \
        f"the call {v1.get('p25.src')} -> {v1.get('p25.dst')}, sent {RX_SRC} -> {RX_TG}"
    assert grew("p25.voice") >= sent - 9, f"{grew('p25.voice')} voice frames of {sent}"
    assert grew("p25.voice_bad") <= MAX_RX_BAD * grew("p25.voice"), f"{grew('p25.voice_bad')} voice frames bad"
    assert grew("p25.lc_fail") == 0, f"{grew('p25.lc_fail')} link control failures"


PEAK_MIN = 1000         # decoded speech peaks at thousands (test_dmr_voice.py); the test file's at about 15,000


@pytest.mark.feature("p25")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.needs_switch("IMBE")
def test_p25_rx_speech(radio, sdr_bench, pytestconfig):
    imbe = speech_file(pytestconfig, "--imbe", 11)
    p25_ready(radio)
    if p25_view(radio).get("p25v.built") != "1":
        skip("not_built", "built without CONFIG_IMBE: no full-rate decoder to play the call")
    frames = min(RX_PAIRS * 18, os.path.getsize(imbe) // 11)
    sent = RX_PAIRS * 18                # the call's LDUs (the bench's symbol limit); a short file's last frame repeats
    v0, v1 = rx_call(radio, sdr_bench, pytestconfig, ["--voice-file", imbe])
    time.sleep(1.5)                     # playback drains
    v2 = radio.view(["p25"])

    def grew(key, after=v2):
        return (as_int(after.get(key)) or 0) - (as_int(v0.get(key)) or 0)

    print(f"\np25 speech from the bench: {frames} frames of {imbe}, {sent} sent; calls {grew('p25.rx_calls', v1)}, "
          f"voice frames {grew('p25.voice')} ({grew('p25.voice_bad')} bad); voice path: in {grew('p25v.in')}, played "
          f"{grew('p25v.frames')}, bad {grew('p25v.bad')}, concealed {grew('p25v.concealed')}, overflows "
          f"{grew('p25v.overflows')}, underruns {grew('p25v.underruns')}; peak {v2.get('p25v.peak')}")
    assert grew("p25.rx_calls", v1) == 1, f"{grew('p25.rx_calls', v1)} receptions counted"
    assert v1.get("p25.src") == str(RX_SRC) and v1.get("p25.dst") == str(RX_TG), \
        f"the call {v1.get('p25.src')} -> {v1.get('p25.dst')}, sent {RX_SRC} -> {RX_TG}"
    assert sent - 9 <= grew("p25v.in") <= sent, f"{grew('p25v.in')} frames into the voice path of {sent}"
    assert grew("p25v.frames") >= grew("p25v.in") - 3, f"{grew('p25v.frames')} frames played of {grew('p25v.in')}"
    for k in ("p25v.bad", "p25v.overflows"):
        assert grew(k) == 0, f"{k} = {grew(k)}"
    peak = as_int(v2.get("p25v.peak"))
    assert peak is not None and peak >= PEAK_MIN, \
        f"decoded speech peaks at {peak} (silent output: wrong bits into the decoder?)"


SCAN_CALLS = 3          # chances the scan gets on the P25 channel before a scan test gives up (a zone scan: more,
                        # rfoundry_hil.scan_calls)
SCAN_KEY_S = 8.0        # each keying repeats the call this long: a round of a 16-channel zone with two probes takes 5-6 s


@pytest.mark.hil_channels("dmr", "watch")
@pytest.mark.feature("p25")
@pytest.mark.feature("scan")
@pytest.mark.needs_switch("P25")   # "scan" is required on a radio without P25: its skip there is excused
@pytest.mark.rf
@pytest.mark.codeplug_write
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.parametrize("kind", ["zone", "dual"])
def test_p25_scan_from_bench(radio, sdr_bench, pytestconfig, kind):
    """A zone scan, or dual watch with the zone's next channel, holds on a stored P25 channel when the bench sends a
    call there (p25.md 7.1, radio-features.md 2.1): the current channel made a P25 channel on p25-mhz, the scan
    started, the bench's calls to RX_TG until it holds there"""
    sdr_bench.need_fsk4_symbols()      # before any codeplug work
    import p25tool
    import cps_client
    from test_cps import stored_channel
    mhz = rig(pytestconfig, "p25-mhz")
    p25_ready(radio)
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
    with radio.hil_edit(lambda img: make_p25(img, number, round(mhz * 1e6))):
        radio.wait_for(lambda x: x.get("ch.kind") == str(KIND_P25) and x.get("p25.on") == "1", 5.0,
                       sections=("core", "channel", "p25"), what="the stored P25 channel running")
        if kind == "dual":
            radio.link.scan("dual", (as_int(core.get("zone_pos"), 0) + 1) % as_int(core.get("zone_size"), 1))
        else:
            radio.link.scan("zone")
        held = None
        try:
            radio.wait_for(lambda x: x.get("scan") == kind, 1.0, sections=("features",), what=f"scan={kind}")
            with tempfile.TemporaryDirectory() as tmp, sdr_bench.lease():
                path, exp = os.path.join(tmp, "call.dibits"), os.path.join(tmp, "call.json")
                p25tool.run(["gen", path, exp, "--nac", f"{STORED_NAC:x}", "--tg", RX_TG, "--src", RX_SRC,
                             "--pairs", RX_PAIRS, "--lead", 96, "--tail", 48,
                             "--voice-file", speech_file(pytestconfig, "--imbe", 11)])
                with open(exp) as f:
                    n = json.load(f)["total_syms"]
                with open(path, "rb") as f:
                    data = f.read()
                # A 1.6 s call is on air for less than a zone round: the scan meets it only by luck. The call
                # repeats for a round or more (a stop mid-call takes it as a late entry), inside the board's key-up
                key_s = min(SCAN_KEY_S, sdr_bench.max_key_s(SCAN_KEY_S + 2) - 2)
                reps = max(1, int(key_s * 4800 / n))
                held, sent, chances = scan_until_held(
                    radio, kind, as_int(core.get("zone_size"), 0), number, "p25",
                    lambda: sdr_bench.tx_start("fsk4", mhz, None, air="p25", max_s=reps * n / 4800 + 1, symbols=n, hex=data.hex(),
                                               shape="c4fm", clip_hz=4064, repeat=reps), SCAN_CALLS,
                    reps * n / 4800 + 30)
        finally:
            radio.link.scan("cancel")
            radio.wait_for(lambda x: x.get("scan") == "off", 3.0, sections=("features",), what="scan off")
    assert held is not None, \
        f"the {kind} scan never held on channel {number}: {sent} keyings, {chances} heard for a second where the scan stopped"
    print(f"\n{kind} scan held on channel {number}: {held.get('p25.src')} -> {held.get('p25.dst')}")
    assert held.get("p25.dst") in (str(RX_TG), "0"), held     # 0: held before the link control was read


# --- A trunked channel (p25-trunking.md 7): receive only ---

KIND_P25_TRUNK = 3
CC_WAIT_S = 30.0            # a hunt over every programmed control channel, with its backoff
FOLLOW_WAIT_S = float(os.environ.get("RFOUNDRY_HIL_P25T_FOLLOW_S", "120"))
MAX_CRC_FAIL = 0.2          # of the blocks: a control channel heard well enough to follow


def select_named(radio, name):
    """Select the first channel named name, any zone; AssertionError if none"""
    L = radio.link
    radio.leave_vfo()
    count = int(radio.core().get("zone_count") or 1)
    for zone in range(count):
        radio._req_until(lambda: L.zone(zone), lambda v: v.get("zone_index") == str(zone), f"zone {zone}")
        size = int(radio.core().get("zone_size") or 0)
        for pos in range(size):
            radio._req_until(lambda: L.zone_pos(pos), lambda x: x.get("zone_pos") == str(pos), f"position {pos}")
            if radio.view(["channel"]).get("ch.name") == name:
                return
    raise AssertionError(f"no channel named {name!r} in any zone")


def trunk_view(radio):
    return radio.view(["p25", "p25_trunk"])


# a real system heard at the rig: test_p25_trunk_rx checks following on a site the bench plays
@pytest.mark.feature("p25_trunk", optional=True)
def test_p25_trunk_follow(radio, pytestconfig):
    name = rig(pytestconfig, "p25-trunk-channel")
    if "P25_TRUNK" not in radio.features():
        skip("not_built", "built without CONFIG_P25_TRUNK")
    p25_ready(radio)
    snap = radio.snapshot()
    try:
        select_named(radio, name)
        ch = radio.view(["core", "channel"])
        if ch.get("ch.kind") != str(KIND_P25_TRUNK):
            skip("state", f"channel {name!r} is kind {ch.get('ch.kind')}, not a P25 trunked one")
        if ch.get("mode") != "p25":
            skip("no_hw", "the channel is parked: the board's air interface can't carry P25")
        v = radio.wait_for(lambda x: x.get("p25t.on") == "1" and x.get("p25t.state") == "2", CC_WAIT_S,
                           sections=("p25_trunk",), what="the follower on the system's control channel")
        print(f"\np25 trunk: control channel {int(v['p25t.cc_hz']) / 1e6:.5f} MHz (cc {v['p25t.cc']}), "
              f"NAC {int(v['p25t.nac']):03X}, WACN {int(v['p25t.wacn']):05X} system {int(v['p25t.sysid']):03X} "
              f"RFSS {v['p25t.rfss']} site {v['p25t.site']}")
        time.sleep(3.0)
        v = trunk_view(radio)
        blocks, crc = as_int(v.get("p25t.blocks")) or 0, as_int(v.get("p25t.crc_fail")) or 0
        print(f"blocks {blocks}, CRC failures {crc}, identifiers {int(v['p25t.idens']):04X}, "
              f"grants {v.get('p25t.grants')}, retunes {v.get('p25t.retunes')}, skips {v.get('p25t.skips')}")
        assert blocks > 0, "nothing decoded on the control channel"
        assert crc <= MAX_CRC_FAIL * (blocks + crc), f"{crc} CRC failures to {blocks} blocks"
        calls0 = as_int(v.get("p25.rx_calls")) or 0
        follows0 = as_int(v.get("p25t.follows")) or 0
        end = time.time() + FOLLOW_WAIT_S
        followed = None
        while time.time() < end:
            v = trunk_view(radio)
            if (as_int(v.get("p25t.follows")) or 0) > follows0:
                followed = v
                break
            time.sleep(0.5)
        if followed is None:
            print(f"no call followed in {FOLLOW_WAIT_S:.0f} s (grants {v.get('p25t.grants')}, refused "
                  f"{v.get('p25t.refused')} TG {v.get('p25t.refused_tg')})")
        else:
            print(f"followed TG {followed.get('p25t.tg')} from {followed.get('p25t.src')} on "
                  f"{int(followed['p25t.voice_hz']) / 1e6:.5f} MHz")
            v = radio.wait_for(lambda x: x.get("p25t.state") == "2", 130.0, sections=("p25", "p25_trunk"),
                               what="the follower back on the control channel")
            assert (as_int(v.get("p25.rx_calls")) or 0) > calls0 or (as_int(v.get("p25t.wrong_call")) or 0) > 0 \
                or (as_int(v.get("p25t.voice_lost")) or 0) > 0, "a call followed but nothing received on it"
    finally:
        radio.restore(snap)
    if radio.view(["channel"]).get("ch.kind") != str(KIND_P25_TRUNK):
        radio.wait_for(lambda x: x.get("p25t.on") == "0", 3.0, sections=("p25_trunk",), what="the follower stopped")


# --- A trunked channel with transmit on, against a control channel the bench plays (p25-trunking.md 5, 8) ---

SITE_NAC, SITE_WACN, SITE_SYSID = "293", "A4C21", "2F3"
SPACING_HZ = 6250
PLAY_S = 7.0                # one keying of the bench's control channel: inside a bench board's key time
TRUNK_PTT_S = 2.0
KEY_WAIT_S = 22.0           # a bench board prepares a play before it keys (about twice the play's length): the
                            # recording starts with the request and runs this much longer
READY_S = 4.0               # from the control channel's start: found, registered, affiliated
P25T_REG_READY, P25T_REQ_IDLE = 4, 0
TRUNK_KEYS = ("p25t.state", "p25t.reg", "p25t.req", "p25t.cc_hz", "p25t.blocks", "p25t.crc_fail", "p25t.hunts",
              "p25t.wrong_sys", "p25t.reg_tx", "p25t.reg_ok", "p25t.aff_tx", "p25t.aff_ok", "p25t.req_tx",
              "p25t.req_grant", "p25t.denials", "p25t.timeouts", "p25t.send_fail", "p25t.inb_busy", "p25t.bursts",
              "p25t.burst_refused")     # what a failure prints
KEY_SYSTEM, KEY_SYS_ENTRY = 0x0100, 0x0200      # codeplug-settings.md 3: system 0, its entries 0 and 1


def site_plan(cc_hz, in_hz, voice_in_hz):
    """The identifier and channel numbers for the bench's control channel: (base Hz, offset Hz, cc ch, voice ch), or
    skip when the frequencies don't fit one identifier"""
    off = in_hz - cc_hz
    voice_hz = voice_in_hz - off
    base = min(cc_hz, voice_hz) // SPACING_HZ * SPACING_HZ
    n_cc, n_voice = (cc_hz - base) / SPACING_HZ, (voice_hz - base) / SPACING_HZ
    if off % 250000 or abs(off) // 250000 > 8191 or not n_cc.is_integer() or not n_voice.is_integer() \
            or max(n_cc, n_voice) > 0xFFF or n_cc == n_voice:
        skip("state", f"control channel {cc_hz} Hz (inbound {in_hz}), voice inbound {voice_in_hz}: not one "
                      f"identifier's channels ({SPACING_HZ} Hz steps, the offset a multiple of 250 kHz)")
    return base, off, 0x1000 | int(n_cc), 0x1000 | int(n_voice)


def bcd_hz(hz):
    """A channel record's frequency field: 10 Hz steps, 8 BCD digits, the lowest pair first"""
    v, out = hz // 10, bytearray(4)
    for i in range(4):
        out[i] = (v // 10 % 10) << 4 | v % 10
        v //= 100
    return out


def make_p25_trunk(img, number, plan, cc_hz, in_hz, tx=True, wacn=SITE_WACN, sysid=SITE_SYSID, iden=True,
                   sysn=0, entry=0):
    """Channel number of img made a stored P25 trunked channel: the stand-in record on the control channel pair (the
    frequencies the views show before the follower runs), system sysn with its control channel and one identifier, then
    the channel's tag. tx: transmit on in the system and the tag (off: a listen-only system, the radio never keys).
    wacn, sysid: the system's, hex ("FFFFFF", "FFFF": any). iden False: no identifier, the radio learns the plan from
    the control channel. sysn, entry: the system's number and its first entry's (trunk_slot's free ones)"""
    import cps_client
    base, off, cc, _ = plan
    _, a = cps_client.channel_addr(number)
    img[a + 0x18] = 1                   # DMR
    img[a + 0x33] |= 0x04               # receive only: what a build without P25 would do with the record
    img[a + 0x10:a + 0x14] = bcd_hz(cc_hz)
    img[a + 0x14:a + 0x18] = bcd_hz(in_hz)
    lo, hi = cps_client.SETTINGS_AREA
    area = bytes(img[lo:hi])
    # channel-modes.md 7.1: type 3 (P25 trunked), flags, the name (hil_zone.HARNESS_SYSTEMS), WACN, system ID, NAC
    system = bytes([3, 0x02 if tx else 0, 0, 5]) + bytes(8) + b"HIL P25T".ljust(16, b"\0") \
        + int(wacn, 16).to_bytes(3, "little") + int(sysid, 16).to_bytes(2, "little") \
        + (0x8000 | int(SITE_NAC, 16)).to_bytes(2, "little") + bytes(3)
    area = area_with(area, KEY_SYSTEM + sysn, system)
    # 7.2: the system's control channel (class 0), then its identifier 0 (class 2)
    area = area_with(area, KEY_SYS_ENTRY + entry, bytes([sysn, 0, 0, 0x01]) + (cc if iden else 0).to_bytes(2, "little")
                     + cc_hz.to_bytes(4, "little") + in_hz.to_bytes(4, "little"))
    if iden:
        area = area_with(area, KEY_SYS_ENTRY + entry + 1, bytes([sysn, 2, 1, 0]) + base.to_bytes(4, "little")
                         + SPACING_HZ.to_bytes(4, "little") + off.to_bytes(4, "little", signed=True)
                         + (12500).to_bytes(4, "little") + bytes(2))
    tag = bytes([KIND_P25_TRUNK, sysn]) + name_check(img[a:a + 16]).to_bytes(2, "little") + bytes([0x01 if tx else 0, 0])
    img[lo:hi] = area_with(area, KEY_CH_TAG + number - 1, tag)


def cc_file(tmp, plan, *answers, wacn=SITE_WACN, sysid=SITE_SYSID):
    """p25tool.py cc: the bench's control channel, answers (cc options) in every unit; at most FSK4_HEX_MAX symbols.
    wacn, sysid: the ones its broadcasts name. Returns (path, symbols)"""
    import p25tool
    base, off, cc, _ = plan
    path, exp = os.path.join(tmp, "cc.dibits"), os.path.join(tmp, "cc.json")
    for units in (27, 24, 20, 16):
        p25tool.run(["cc", path, exp, "--units", units, "--nac", SITE_NAC, "--wacn", wacn, "--sysid", sysid,
                     "--ch", f"{cc:x}", "--base", base, "--spacing", SPACING_HZ, "--tx-offset", off] + list(answers))
        with open(exp) as f:
            n = json.load(f)["total_syms"]
        if n <= FSK4_HEX_MAX:
            return path, n
    raise AssertionError(f"the control channel file holds {n} symbols, past {FSK4_HEX_MAX}")


def play_cc(sdr_bench, mhz, path, nsyms, seconds):
    """The bench's fsk4 transmitter on mhz: the file's whole plays that fit in seconds, one keying"""
    with open(path, "rb") as f:
        data = f.read()
    return sdr_bench.tx_start("fsk4", mhz, None, air="p25", max_s=seconds + 1, symbols=nsyms, hex=data.hex(), shape="c4fm",
                              clip_hz=4064, repeat=max(1, int(seconds * 4800 / nsyms)))


def trunk_slot(radio):
    """Where a test writes its trunked channel: (the HIL zone's DMR channel, selected, the first system number that no
    system or entry uses, the first of two free entry numbers), so a codeplug's own systems stay; Radio.hil_edit takes
    them back. Skip where the area isn't valid, the channel has a tag already, or no system or entry number is free"""
    import cps_client
    from hil_zone import area_entries
    from test_cps import stored_channel
    probe = radio.codeplug_read()
    lo, hi = cps_client.SETTINGS_AREA
    if cps_client.area_state(probe[lo:hi]) != "valid":
        skip("state", "the codeplug settings area isn't valid: the edit couldn't be taken back")
    number = stored_channel(radio, probe)
    core = radio.core()
    records = area_entries(probe[lo:hi])
    keys = set(records)
    # A number whose system is gone can still have entries: a new system there would take them as its own
    named = {v[0] for k, v in records.items() if KEY_SYS_ENTRY <= k < KEY_SYS_ENTRY + 256 and v}
    if KEY_CH_TAG + number - 1 in keys:
        skip("state", f"channel {number} has a tag already")
    sysn = next((n for n in range(255) if KEY_SYSTEM + n not in keys and n not in named), None)
    entry = next((n for n in range(255) if not {KEY_SYS_ENTRY + n, KEY_SYS_ENTRY + n + 1} & keys), None)
    if sysn is None or entry is None:
        skip("state", "the codeplug has no free system or entry number")
    return number, sysn, entry


def trunk_call(radio, sdr_bench, cc_mhz, cc, rx_mhz, need_ready):
    """One play of the control channel cc (path, symbols) with rx_mhz recorded: PTT for TRUNK_PTT_S once the radio is
    on it (registered and affiliated within READY_S when need_ready, else as soon as it is). Returns (the capture's
    job, the views before the PTT and after the call)"""
    job = sdr_bench.fm_rx_start(rx_mhz, KEY_WAIT_S + PLAY_S, bw=16000, streams="disc")
    t0 = time.monotonic()
    tx = play_cc(sdr_bench, cc_mhz, cc[0], cc[1], PLAY_S)       # returns once the board keyed
    if time.monotonic() - t0 > KEY_WAIT_S:
        tx.wait(PLAY_S + 20)
        skip("bench", f"the bench board keyed {time.monotonic() - t0:.0f} s after the request: past the recording")
    try:
        end = time.monotonic() + READY_S
        while True:
            v0 = radio.view(["core", "p25", "p25_trunk"])
            if v0.get("p25t.state") == "2" and v0.get("p25t.reg") == str(P25T_REG_READY):
                break
            if time.monotonic() > end:
                raise AssertionError(("not registered and affiliated" if need_ready else "not ready again")
                                     + f" on the bench's control channel within {READY_S} s: "
                                     + ", ".join(f"{k[5:]} {v0.get(k)}" for k in TRUNK_KEYS))
            time.sleep(0.05)
        radio.ptt_for(TRUNK_PTT_S)
        v1 = radio.wait_for(lambda x: x.get("state") != "tx" and x.get("p25t.state") == "2"
                            and x.get("p25t.req") == str(P25T_REQ_IDLE), 2.0, sections=("core", "p25", "p25_trunk"),
                            what="back on the control channel, the request idle")
    finally:
        radio.link.ptt(False)
        tx.wait(PLAY_S + 20)
        done = job.wait(KEY_WAIT_S + PLAY_S + 20)
    if done.get("gap_samples"):
        skip("bench", f"the bench board lost samples (gap_samples {done['gap_samples']})")
    print(f"\n{rx_mhz} MHz recorded: {len(job.pcm.get('disc') or b'')} bytes, "
          + ", ".join(f"{k} {done[k]}" for k in ("seconds", "carrier_s", "samples", "blocks") if k in done))
    return job, v0, v1


def inbound_blocks(job):
    """The inbound blocks p25tool decodes from a capture, by kind"""
    kinds = {}
    for d in p25_decode(job, "--inbound"):
        if d["ev"] == "unit":
            for b in d.get("blocks", []):
                if b["errs"] >= 0:
                    kinds.setdefault(b["msg"].get("kind"), []).append(b["msg"])
    return kinds


@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("p25_trunk")
@pytest.mark.radio_tx
@pytest.mark.codeplug_write
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.sdr_rx
@pytest.mark.needs_switch("IMBE")
def test_p25_trunk_tx(radio, sdr_bench, pytestconfig):
    sdr_bench.need_fsk4_symbols()      # before any codeplug work
    cc_mhz, in_mhz, voice_mhz = (rig(pytestconfig, k) for k in ("p25-cc-mhz", "p25-cc-in-mhz", "p25-voice-mhz"))
    if "P25_TRUNK" not in radio.features():
        skip("not_built", "built without CONFIG_P25_TRUNK")
    p25_ready(radio)
    p25_can_tx(radio)
    if not sdr_bench.can_fm_rx():
        skip("bench", f"the bench board {sdr_bench.api_rx} has no FM receive")
    cc_hz, in_hz, voice_in_hz = (round(m * 1e6) for m in (cc_mhz, in_mhz, voice_mhz))
    plan = site_plan(cc_hz, in_hz, voice_in_hz)
    number, sysn, entry = trunk_slot(radio)
    kind0 = radio.view(["channel"]).get("ch.kind")   # the HIL channel's kind, back after the edit
    with radio.hil_edit(lambda img: make_p25_trunk(img, number, plan, cc_hz, in_hz, sysn=sysn, entry=entry)):
        v = radio.wait_for(lambda x: x.get("ch.kind") == str(KIND_P25_TRUNK) and x.get("p25t.on") == "1", 6.0,
                           sections=("core", "channel", "p25", "p25_trunk"), what="the trunked channel running")
        if v.get("mode") != "p25":
            skip("no_hw", "the channel is parked: the board's air interface can't carry P25")
        if v.get("p25t.tx") != "1":
            skip("state", "the follower's transmit side is off (no unit ID or no talk group)")
        assert v.get("p25t.cc_hz") == str(cc_hz), f"the follower's control channel {v.get('p25t.cc_hz')}"
        unit = as_int(v.get("p25.run.unit_id")) or as_int(v.get("p25.unit_id")) or 0
        tg = as_int(v.get("p25.run.tx_dst")) or 0
        if not unit or not tg:
            skip("state", f"no unit ID or talk group to answer (unit {unit}, talk group {tg})")
        radio.lowest_power()
        with tempfile.TemporaryDirectory() as tmp, sdr_bench.lease():
            # each answer in every third unit: the broadcasts keep their blocks (a unit holds three)
            cc = cc_file(tmp, plan, "--reg", unit, "--reg-at", "0:0:3", "--aff", f"{unit}:{tg}", "--aff-at", "1:0:3",
                         "--grant", f"{tg}:{plan[3]:x}:{unit}", "--grant-at", "2:0:3")
            inb, a0, a1 = trunk_call(radio, sdr_bench, cc_mhz, cc, in_mhz, True)
            voice, b0, b1 = trunk_call(radio, sdr_bench, cc_mhz, cc, voice_mhz, False)
    radio.wait_for(lambda x: x.get("ch.kind") == kind0 and x.get("p25t.on") != "1", 6.0,
                   sections=("core", "channel", "p25_trunk"), what="the channel back as it was, the follower stopped")

    def grew(v0, v1, key):
        return (as_int(v1.get(key)) or 0) - (as_int(v0.get(key)) or 0)

    kinds = inbound_blocks(inb)
    print(f"\nunit {unit}, talk group {tg}; inbound: "
          + (", ".join(f"{k} x{len(m)}" for k, m in kinds.items()) or "nothing"))
    for name, (v0, v1) in (("first", (a0, a1)), ("second", (b0, b1))):
        print(f"{name} call: requests {grew(v0, v1, 'p25t.req_tx')}, grants {grew(v0, v1, 'p25t.req_grant')}, calls "
              f"{grew(v0, v1, 'p25.tx_calls')}, talked on {v1.get('p25t.talk_hz')}")
        assert grew(v0, v1, "p25t.req_tx") >= 1, f"{name} call: no voice request sent"
        assert grew(v0, v1, "p25t.req_grant") == 1, f"{name} call: grants taken {grew(v0, v1, 'p25t.req_grant')}"
        assert grew(v0, v1, "p25.tx_calls") == 1, f"{name} call: the radio counted {grew(v0, v1, 'p25.tx_calls')}"
        assert v1.get("p25t.talk_hz") == str(voice_in_hz), f"{name} call: talked on {v1.get('p25t.talk_hz')}"
    reg, aff, req = (kinds.get(k, []) for k in ("u_reg_req", "grp_aff_req", "grp_v_req"))
    assert reg and all(m["src"] == unit for m in reg), f"registration requests {reg}"
    assert reg[0]["wacn"] == int(SITE_WACN, 16) and reg[0]["sysid"] == int(SITE_SYSID, 16), reg[0]
    assert aff and all(m["src"] == unit and m["tg"] == tg for m in aff), f"affiliation requests {aff}"
    assert req and all(m["src"] == unit and m["tg"] == tg for m in req), f"voice requests {req}"
    units = [d for d in p25_decode(voice) if d["ev"] == "unit"]
    names = [u["name"] for u in units]
    print(f"voice channel: {' '.join(names)}")
    assert names and names[0] == "HDU" and names[-1] in ("TDU", "TDULC"), f"the call: {names}"
    lcs = [u.get("lc") or {} for u in units if u["name"] == "LDU1"]
    assert lcs, "no LDU1 on the voice channel"
    for lc in lcs:
        assert lc.get("src") == unit and lc.get("tgid") == tg, f"LDU1 link control {lc}"


# --- The radio inhibit (p25-trunking.md 5.1), against the bench's control channel ---

XFN_INHIBIT, XFN_UNINHIBIT, XFN_ACK, WUID_FNE_DISPATCH = 0x7F, 0x7E, 0x80, 0xFFFFFC


def inhibit_play(radio, sdr_bench, cc_mhz, cc, in_mhz, want):
    """One play of the control channel cc (path, symbols) with the inbound frequency recorded, until the radio's
    inhibit reads want ("1" or "0") in the core view and the follower's. Returns (the capture's job, that view)"""
    job = sdr_bench.fm_rx_start(in_mhz, KEY_WAIT_S + PLAY_S, bw=16000, streams="disc")
    t0 = time.monotonic()
    tx = play_cc(sdr_bench, cc_mhz, cc[0], cc[1], PLAY_S)
    if time.monotonic() - t0 > KEY_WAIT_S:
        tx.wait(PLAY_S + 20)
        skip("bench", f"the bench board keyed {time.monotonic() - t0:.0f} s after the request: past the recording")
    try:
        v = radio.wait_for(lambda x: x.get("remote_inhibit") == want and x.get("p25t.inhibit") == want, PLAY_S,
                           sections=("core", "p25_trunk_svc"),
                           what=f"the radio {'inhibited' if want == '1' else 'enabled again'}")
    finally:
        tx.wait(PLAY_S + 20)
        done = job.wait(KEY_WAIT_S + PLAY_S + 20)
    if done.get("gap_samples"):
        skip("bench", f"the bench board lost samples (gap_samples {done['gap_samples']})")
    return job, v


@pytest.mark.feature("p25_inhibit")
@pytest.mark.radio_tx
@pytest.mark.codeplug_write
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.sdr_rx
def test_p25_trunk_inhibit(radio, sdr_bench, backup_dir, pytestconfig):
    """The bench's control channel inhibits the radio, then enables it again (extended function commands from the
    FNE's dispatch ID): the radio takes each, acknowledges it on the inbound frequency (radio_tx), and shows only its
    notice while inhibited. The debug link's RADIO op 46 clears the inhibit at the end whatever happened, and the codeplug's restore
    would too"""
    cc_mhz, in_mhz, voice_mhz = (rig(pytestconfig, k) for k in ("p25-cc-mhz", "p25-cc-in-mhz", "p25-voice-mhz"))
    if "P25_TRUNK" not in radio.features():
        skip("not_built", "built without CONFIG_P25_TRUNK")
    p25_ready(radio)
    if not sdr_bench.can_fm_rx():
        skip("bench", f"the bench board {sdr_bench.api_rx} has no FM receive")
    if radio.view(["p25_trunk_svc"]).get("p25t.inhibit") is None:
        skip("not_built", "firmware without the radio inhibit (no p25_trunk_svc view)")
    from test_cps import codeplug_edited
    cc_hz, in_hz, voice_in_hz = (round(m * 1e6) for m in (cc_mhz, in_mhz, voice_mhz))
    plan = site_plan(cc_hz, in_hz, voice_in_hz)
    number, regions = trunk_slot(radio, backup_dir)
    with codeplug_edited(radio, backup_dir, lambda img: make_p25_trunk(img, number, plan, cc_hz, in_hz), "p25tinh",
                         regions):
        v = radio.wait_for(lambda x: x.get("ch.kind") == str(KIND_P25_TRUNK) and x.get("p25t.on") == "1", 6.0,
                           sections=("core", "channel", "p25", "p25_trunk"), what="the trunked channel running")
        if v.get("mode") != "p25":
            skip("no_hw", "the channel is parked: the board's air interface can't carry P25")
        if v.get("p25t.tx") != "1":
            skip("state", "the follower's transmit side is off (no unit ID or no talk group)")
        unit = as_int(v.get("p25.run.unit_id")) or as_int(v.get("p25.unit_id")) or 0
        tg = as_int(v.get("p25.run.tx_dst")) or 0
        if not unit or not tg:
            skip("state", f"no unit ID or talk group to answer (unit {unit}, talk group {tg})")
        radio.lowest_power()
        try:
            with tempfile.TemporaryDirectory() as tmp, sdr_bench.lease():
                def site(op):
                    return cc_file(tmp, plan, "--reg", unit, "--reg-at", "0:0:3", "--aff", f"{unit}:{tg}",
                                   "--aff-at", "1:0:3", "--xfn", f"{unit}:{op:x}", "--xfn-at", "2:0:3")
                inh, v1 = inhibit_play(radio, sdr_bench, cc_mhz, site(XFN_INHIBIT), in_mhz, "1")
                ui = radio.view(["core", "link"])
                print(f"\ninhibited: screen {ui.get('ui.screen')}, commands {v1.get('p25t.xfn_rx')}, acknowledged "
                      f"{v1.get('p25t.xfn_tx')}")
                assert ui.get("ui.screen") == "inhibited", f"the screen while inhibited: {ui.get('ui.screen')}"
                assert v1.get("p25t.inhibit") == "1" and (as_int(v1.get("p25t.xfn_tx")) or 0) >= 1, v1
                uninh, v2 = inhibit_play(radio, sdr_bench, cc_mhz, site(XFN_UNINHIBIT), in_mhz, "0")
        finally:
            radio.link.uninhibit()
            radio.wait_for(lambda x: x.get("remote_inhibit") == "0", 3.0, sections=("core",),
                           what="the inhibit cleared over the debug link")

    for name, job, op in (("inhibit", inh, XFN_INHIBIT), ("uninhibit", uninh, XFN_UNINHIBIT)):
        acks = inbound_blocks(job).get("ext_fnct_rsp", [])
        print(f"{name}: acknowledgments {acks}")
        assert acks, f"{name}: no acknowledgment heard on the inbound frequency"
        assert all(m["cls"] == 0 and m["op"] == op | XFN_ACK and m["src"] == unit and m["arg"] == WUID_FNE_DISPATCH
                   for m in acks), f"{name}: acknowledgments {acks}"


P25T_REG_BLOCKED = 8


@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("p25_trunk")
@pytest.mark.rf
@pytest.mark.radio_tx
@pytest.mark.codeplug_write
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.sdr_rx
@pytest.mark.parametrize("wacn,sysid", [("BEEFF", SITE_SYSID), (SITE_WACN, "00A")], ids=["wacn_beeff", "sysid_00a"])
def test_p25_trunk_wacn_bee00(radio, sdr_bench, pytestconfig, wacn, sysid):
    """A control channel naming a blocked system (WACN BEEFF, of BEE00..BEEFF, or system ID 00A), the system
    programmed as any WACN and system ID with transmit on: the follower holds it but blocks its transmit side. No
    registration goes out, PTT keys nothing, and nothing is heard on the inbound frequency (radio_tx: the radio could
    key there if the block failed)"""
    sdr_bench.need_fsk4_symbols()      # before any codeplug work
    cc_mhz, in_mhz, voice_mhz = (rig(pytestconfig, k) for k in ("p25-cc-mhz", "p25-cc-in-mhz", "p25-voice-mhz"))
    if "P25_TRUNK" not in radio.features():
        skip("not_built", "built without CONFIG_P25_TRUNK")
    p25_ready(radio)
    if not sdr_bench.can_fm_rx():
        skip("bench", f"the bench board {sdr_bench.api_rx} has no FM receive")
    cc_hz, in_hz, voice_in_hz = (round(m * 1e6) for m in (cc_mhz, in_mhz, voice_mhz))
    plan = site_plan(cc_hz, in_hz, voice_in_hz)
    number, sysn, entry = trunk_slot(radio)

    kind0 = radio.view(["channel"]).get("ch.kind")   # the HIL channel's kind, back after the edit
    with radio.hil_edit(lambda img: make_p25_trunk(img, number, plan, cc_hz, in_hz, wacn="FFFFFF", sysid="FFFF",
                                                   sysn=sysn, entry=entry)):
        v = radio.wait_for(lambda x: x.get("ch.kind") == str(KIND_P25_TRUNK) and x.get("p25t.on") == "1", 6.0,
                           sections=("core", "channel", "p25", "p25_trunk"), what="the trunked channel running")
        if v.get("mode") != "p25":
            skip("no_hw", "the channel is parked: the board's air interface can't carry P25")
        if v.get("p25t.tx") != "1":
            skip("state", "the follower's transmit side is off (no unit ID or no talk group)")
        radio.lowest_power()
        with tempfile.TemporaryDirectory() as tmp, sdr_bench.lease():
            cc = cc_file(tmp, plan, wacn=wacn, sysid=sysid)
            job = sdr_bench.fm_rx_start(in_mhz, KEY_WAIT_S + PLAY_S, bw=16000, streams="disc")
            t0 = time.monotonic()
            tx = play_cc(sdr_bench, cc_mhz, cc[0], cc[1], PLAY_S)
            if time.monotonic() - t0 > KEY_WAIT_S:
                tx.wait(PLAY_S + 20)
                skip("bench", f"the bench board keyed {time.monotonic() - t0:.0f} s after the request: past the "
                              "recording")
            try:
                # a blocked system ID blocks at the RFSS status, before the network status names the WACN
                v0 = radio.wait_for(lambda x: x.get("p25t.state") == "2" and x.get("p25t.reg") == str(P25T_REG_BLOCKED)
                                    and x.get("p25t.wacn") == str(int(wacn, 16)), READY_S,
                                    sections=("core", "p25", "p25_trunk"),
                                    what="the follower on the control channel, its transmit side blocked")
                radio.ptt_for(TRUNK_PTT_S)
                v1 = radio.view(["core", "p25", "p25_trunk"])
            finally:
                radio.link.ptt(False)
                tx.wait(PLAY_S + 20)
                done = job.wait(KEY_WAIT_S + PLAY_S + 20)
    radio.wait_for(lambda x: x.get("ch.kind") == kind0 and x.get("p25t.on") != "1", 6.0,
                   sections=("core", "channel", "p25_trunk"), what="the channel back as it was, the follower stopped")
    if done.get("gap_samples"):
        skip("bench", f"the bench board lost samples (gap_samples {done['gap_samples']})")
    print("\n" + ", ".join(f"{k[5:]} {v1.get(k)}" for k in TRUNK_KEYS))
    assert v0.get("p25t.wacn") == str(int(wacn, 16)) and v0.get("p25t.sysid") == str(int(sysid, 16)), \
        f"the system heard: WACN {v0.get('p25t.wacn')}, system {v0.get('p25t.sysid')}"
    assert v1.get("p25t.reg") == str(P25T_REG_BLOCKED), f"registration state {v1.get('p25t.reg')}"
    for k in ("p25t.reg_tx", "p25t.aff_tx", "p25t.req_tx", "p25t.bursts", "p25.tx_calls"):
        # Counted since boot: against the reading with the channel running, before the control channel played
        assert (as_int(v1.get(k)) or 0) == (as_int(v.get(k)) or 0), f"{k} {v.get(k)} -> {v1.get(k)}: something was sent"
    kinds = inbound_blocks(job)
    assert not kinds, f"inbound blocks on {in_mhz} MHz: " + ", ".join(f"{k} x{len(m)}" for k, m in kinds.items())


# --- A trunked call received (p25-trunking.md 4): a control channel and a voice channel, two bench transmitters ---

P25T_CONTROL, P25T_VOICE = "2", "3"     # p25t.state: on the control channel, on a voice channel


@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("p25_trunk")
@pytest.mark.rf
@pytest.mark.codeplug_write
@pytest.mark.bench_service
@pytest.mark.bench_modem
def test_p25_trunk_rx(radio, sdr_bench, pytestconfig):
    sdr_bench.need_tx_mode("p25")      # before any codeplug work
    cc_mhz, voice_mhz = rig(pytestconfig, "p25-cc-mhz"), rig(pytestconfig, "p25-voice-out-mhz")
    if "P25_TRUNK" not in radio.features():
        skip("not_built", "built without CONFIG_P25_TRUNK")
    p25_ready(radio)
    cc_hz, voice_hz = round(cc_mhz * 1e6), round(voice_mhz * 1e6)
    plan = site_plan(cc_hz, cc_hz, voice_hz)        # no offset: nothing is sent inbound
    number, sysn, entry = trunk_slot(radio)
    kind0 = radio.view(["channel"]).get("ch.kind")   # the HIL channel's kind, back after the edit
    with radio.hil_edit(lambda img: make_p25_trunk(img, number, plan, cc_hz, cc_hz, tx=False, iden=False, sysn=sysn,
                                                   entry=entry)):
        v = radio.wait_for(lambda x: x.get("ch.kind") == str(KIND_P25_TRUNK) and x.get("p25t.on") == "1", 6.0,
                           sections=("core", "channel", "p25", "p25_trunk"), what="the trunked channel running")
        if v.get("mode") != "p25":
            skip("no_hw", "the channel is parked: the board's air interface can't carry P25")
        assert v.get("p25t.tx") == "0", "the follower's transmit side is on, on a listen-only system"
        assert v.get("p25t.cc_hz") == str(cc_hz), f"the follower's control channel {v.get('p25t.cc_hz')}"
        tg = as_int(v.get("p25.run.tx_dst")) or 0
        if not tg:
            skip("state", "the channel has no talk group to grant")
        with open(speech_file(pytestconfig, "--imbe", 11), "rb") as f:
            imbe = f.read()
        call = {"freq": voice_mhz, "tg": tg, "phase": 1, "imbe_hex": imbe.hex(), "src": RX_SRC, "start_s": 2.0,
                "s": len(imbe) // 11 * 0.02 + MIX_HANG_S}
        seconds = call["start_s"] + call["s"] + 2.0
        for f in (cc_mhz, voice_mhz):
            sdr_bench._tx_check(f)
        v0 = radio.view(["core", "p25", "p25_trunk"])
        held, tuned, back = False, set(), None
        with sdr_bench.lease():
            for f in (cc_mhz, voice_mhz):
                sdr_bench._api_claim(f)
            # one bench transmitter plays the site: the control channel with the grant, and the call on its carrier
            tx = sdr_bench.tx_start("p25", voice_mhz, None, max_s=seconds + 1, seconds=seconds,
                                    nac=int(SITE_NAC, 16), wacn=int(SITE_WACN, 16), sysid=int(SITE_SYSID, 16),
                                    calls=[call], carriers=[{"freq": cc_mhz, "chan": "cc"},
                                                            {"freq": voice_mhz, "chan": "fdma"}])
            t0 = time.monotonic()
            try:
                while time.monotonic() < t0 + seconds:
                    x = radio.view(["core", "p25", "p25_trunk"])
                    st = x.get("p25t.state")
                    if st == P25T_VOICE:
                        tuned.add(x.get("p25t.voice_hz"))
                    elif st == P25T_CONTROL:
                        held = True
                        if tuned:
                            back = x        # on the control channel again after a call
                    time.sleep(0.05)
            finally:
                tx.wait(seconds + 20)
            v1 = radio.wait_for(lambda x: x.get("p25.rx") != "1", 3.0, sections=("core", "p25", "p25_trunk"),
                                what="the reception ended")
    radio.wait_for(lambda x: x.get("ch.kind") == kind0 and x.get("p25t.on") != "1", 6.0,
                   sections=("core", "channel", "p25_trunk"), what="the channel back as it was, the follower stopped")

    def grew(key):
        return (as_int(v1.get(key)) or 0) - (as_int(v0.get(key)) or 0)

    print(f"\ntalk group {tg}; blocks {grew('p25t.blocks')} ({grew('p25t.crc_fail')} CRC failures), grants {grew('p25t.grants')}, "
          f"follows {grew('p25t.follows')} to {sorted(tuned) or 'nowhere'}, voice lost {grew('p25t.voice_lost')}; "
          f"calls {grew('p25.rx_calls')}, voice frames {grew('p25.voice')} ({grew('p25.voice_bad')} bad), played "
          f"{grew('p25v.frames') if 'p25v.frames' in v1 else 'n/a'}, from {v1.get('p25.src')} to {v1.get('p25.dst')}")
    assert held, "the control channel never held: " + ", ".join(f"{k[5:]} {v1.get(k)}" for k in TRUNK_KEYS)
    assert grew("p25t.follows") >= 1, f"no grant followed ({grew('p25t.grants')} heard)"
    assert tuned == {str(voice_hz)}, f"followed to {sorted(tuned)}, the voice channel is {voice_hz} Hz"
    assert grew("p25.rx_calls") >= 1, "no reception counted on the voice channel"
    assert grew("p25.voice") >= 18, f"{grew('p25.voice')} voice frames: less than one LDU pair's"
    assert v1.get("p25.src") == str(RX_SRC) and v1.get("p25.dst") == str(tg), \
        f"the call {v1.get('p25.src')} -> {v1.get('p25.dst')}, sent {RX_SRC} -> {tg}"
    assert back is not None, "never back on the control channel after a call while it still played"
    assert grew("p25.tx_calls") == 0 and grew("p25t.bursts") == 0, "the radio sent something"
    if "p25v.frames" in v1 and v1.get("p25v.built") == "1":
        assert grew("p25v.frames") > 0, "no voice frame played"


# --- Phase 1 and Phase 2 calls in turn on one site (p25-trunking.md 4): one bench transmitter plays the whole site ---

SITE_CARRIERS = ("cc", "fdma", "tdma", "tdma")
# Hz above --p25-site-mhz: 50 kHz wide (one bench mix), the control channel 37.5 kHz from the TDMA carriers
SITE_OFFSETS = (0, 12500, 37500, 50000)
P2_LOAD_S = 40.0            # test_p25_trunk_phase2_load: the call,
P2_LOAD_GAP_MS = 1000       # ... the longest wait of the idle task (the watchdog restarts at 3750)
P2_LOAD_MAX = 0.6           # ... and the receive path's share of the time, the vocoder's slices of it included
P2_VOICE_MIN = 0.8          # good voice frames of a Phase 2 call, of those sent: the radio joins a moment after the grant
MIX_ROUNDS = 3          # a Phase 2 call then a Phase 1 call, three times (both TDMA carriers, both slots)
MIX_GAP_S = 3.0         # from one call's end to the next call's grant
MIX_HANG_S = 0.7        # each call holds its channel this long after its speech
MIX_PEAK_MIN = 1000     # decoded speech peaks at thousands; silence or a gain-0 frame stays under 10
MIX_HEARD_DB = 6.0      # the microphone: a call's loud 10 % of 100 ms windows over the room before the first grant


def p2_voice_check(v0, v1, sent):
    """The Phase 2 voice frames received without uncorrectable errors, against those the bench sent. The decoded peak
    alone passes on a few frames"""
    def grew(key):
        # 16-bit counters since power-on: they wrap
        return ((as_int(v1.get("p25t.p2_" + key)) or 0) - (as_int(v0.get("p25t.p2_" + key)) or 0)) & 0xFFFF

    good = grew("voice") - grew("voice_bad")
    print(f"Phase 2 voice: {good} good of {sent} frames sent, {grew('voice_bad')} bad; signaling {grew('pdus')} read, "
          f"{grew('rs_fail') + grew('crc_fail')} not; channel lost {grew('lost')} times")
    assert good >= P2_VOICE_MIN * sent, f"{good} good Phase 2 voice frames of {sent} sent, under {P2_VOICE_MIN:.0%}"


@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("p25_trunk")
@pytest.mark.feature("p25_phase2")
@pytest.mark.rf
@pytest.mark.codeplug_write
@pytest.mark.bench_service
def test_p25_trunk_phase2_load(radio, sdr_bench, pytestconfig):
    """One Phase 2 call of P2_LOAD_S with the screen drawing: the receiver and the vocoder leave the processor time for
    the rest. The idle task runs at least every P2_LOAD_GAP_MS, the receive path takes under P2_LOAD_MAX of the time, and
    the radio doesn't restart (a watchdog restart came within seconds of such a call's start, #1999). Most of the call's
    voice frames arrive (P2_VOICE_MIN)"""
    sdr_bench.need_tx_mode("p25")
    freqs = [round(rig(pytestconfig, "p25-site-mhz") * 1e6) + d for d in SITE_OFFSETS]
    if "P25_TRUNK" not in radio.features():
        skip("not_built", "built without CONFIG_P25_TRUNK")
    p25_ready(radio)
    with open(speech_file(pytestconfig, "--ambe", 9, long=True), "rb") as f:
        ambe = f.read()
    ambe = (ambe * (int(P2_LOAD_S / 0.02) // (len(ambe) // 9) + 1))[:9 * int(P2_LOAD_S / 0.02)]
    plan = site_plan(freqs[0], freqs[0], freqs[1])
    number, sysn, entry = trunk_slot(radio)
    sections = ["core", "link", "p25_trunk", "air", "watchdog", "dmr_stats"]
    with radio.hil_edit(lambda img: make_p25_trunk(img, number, plan, freqs[0], freqs[0], tx=False, iden=False,
                                                   sysn=sysn, entry=entry)):
        v = radio.wait_for(lambda x: x.get("ch.kind") == str(KIND_P25_TRUNK) and x.get("p25t.on") == "1", 6.0,
                           sections=("core", "channel", "p25", "p25_trunk"), what="the trunked channel running")
        if v.get("p25t.tdma_rx") != "1":
            skip("not_built", "the build doesn't follow Phase 2 calls")
        tg = as_int(v.get("p25.run.tx_dst")) or 0
        if not tg:
            skip("state", "the channel has no talk group to grant")
        call = {"freq": freqs[2] / 1e6, "tg": tg, "slot": 0, "ambe_hex": ambe.hex(),
                "src": RX_SRC, "start_s": 3.0, "s": P2_LOAD_S}
        seconds = P2_LOAD_S + 5.0
        for f in freqs:
            sdr_bench._tx_check(f / 1e6)
        radio.link.watchdog_clear_gap()
        p2_0 = radio.view(["p25_p2"])
        up, seen, lost = as_int(radio.view(["link"])["uptime_ms"]), [], None
        with sdr_bench.lease():
            for f in freqs:
                sdr_bench._api_claim(f / 1e6)
            tx = sdr_bench.tx_start("p25", freqs[1] / 1e6, None, max_s=seconds + 1, seconds=seconds,
                                    nac=int(SITE_NAC, 16), wacn=int(SITE_WACN, 16), sysid=int(SITE_SYSID, 16),
                                    calls=[call], carriers=[{"freq": f / 1e6, "chan": c}
                                                            for f, c in zip(freqs, SITE_CARRIERS)])
            t0 = time.monotonic()
            try:
                while time.monotonic() < t0 + seconds - 2.0:
                    try:
                        x = radio.view(sections)
                    except (DebugLinkError, OSError) as e:      # a restart takes the USB port away
                        lost = e
                        break
                    assert as_int(x["uptime_ms"]) >= up, "the radio restarted during the call"
                    up = as_int(x["uptime_ms"])
                    if x.get("p25t.state") == P25T_VOICE:
                        seen.append(x)
                    time.sleep(0.25)
            finally:
                done = tx.wait(seconds + 20)
        if lost:
            radio.reconnect(what="the link lost during the call")      # the codeplug edit is taken back over it
            pytest.fail(f"the radio restarted, or its link was lost, during the call ({lost})")
        p2_1 = radio.view(["p25_p2"])
    sent = sum(c.get("ambe_frames", 0) for c in (done or {}).get("carriers", []))
    if not sent:
        skip("bench", "the bench transmitter sent no speech")
    assert len(seen) > P2_LOAD_S, f"the call was not followed ({len(seen)} readings on its channel)"
    gap = max(as_int(x["watchdog.max_gap_ms"]) for x in seen)
    work, span = as_int(seen[-1].get("airp.rx_work_us")), as_int(seen[-1].get("airp.rx_span_us"))
    peak = max(as_int(x.get("voice.rx_peak")) or 0 for x in seen)
    print(f"\nPhase 2 call of {P2_LOAD_S:.0f} s: longest idle gap {gap} ms, receive {work} of {span} us, "
          f"decoded peak {peak}")
    assert peak >= MIX_PEAK_MIN, f"decoded to peak {peak}: the vocoder had no speech to decode"
    assert gap < P2_LOAD_GAP_MS, f"the idle task waited {gap} ms"
    if span:
        assert work < P2_LOAD_MAX * span, f"the receive path took {100 * work / span:.0f} % of the time"
    p2_voice_check(p2_0, p2_1, sent)


@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("p25_trunk")
@pytest.mark.feature("p25_phase2")
@pytest.mark.rf
@pytest.mark.codeplug_write
@pytest.mark.bench_service
def test_p25_trunk_phase_mix(radio, sdr_bench, pytestconfig, tmp_path):
    """A site whose grants alternate between Phase 2 (TDMA, each slot on its own carrier) and Phase 1 (FDMA), all to
    the channel's talk group, as a busy system's calls come: MIX_ROUNDS of each, every call the test voice set's
    countdown (10.8 s of speech; Phase 1 as IMBE, Phase 2 as AMBE+2) with a few seconds between calls.
    Every Phase 1 call is followed and its speech decoded (p25v.peak), after a Phase 2 call as well as before one. A
    build that follows Phase 2 (p25t.tdma_rx=1) tunes each TDMA call's carrier and slot and decodes its speech through
    the DMR vocoder (voice.rx_peak), and at least P2_VOICE_MIN of all Phase 2 voice frames arrive good; any other build counts the TDMA grants, stays on the control channel through them
    and shows the skipped-call notice. With --microphone at the speaker of a radio that plays with the programming
    cable in, every call is heard at least MIX_HEARD_DB over the room and scores as the countdown
    (audio_check.match_speech: its syllables at their times, its sounds)"""
    sdr_bench.need_tx_mode("p25")      # before any codeplug work
    site_mhz = rig(pytestconfig, "p25-site-mhz")
    if "P25_TRUNK" not in radio.features():
        skip("not_built", "built without CONFIG_P25_TRUNK")
    p25_ready(radio)
    imbe_path = speech_file(pytestconfig, "--imbe", 11, long=True)
    ambe_path = speech_file(pytestconfig, "--ambe", 9, long=True)
    with open(imbe_path, "rb") as f:
        imbe = f.read()
    with open(ambe_path, "rb") as f:
        ambe = f.read()
    speech_s = max(len(imbe) // 11, len(ambe) // 9) * 0.02
    call_s = speech_s + MIX_HANG_S
    mic_dev = pytestconfig.getoption("--microphone")
    freqs = [round(site_mhz * 1e6) + d for d in SITE_OFFSETS]
    cc_hz, fdma_hz, tdma_hz = freqs[0], freqs[1], freqs[2:]
    plan = site_plan(cc_hz, cc_hz, fdma_hz)
    number, sysn, entry = trunk_slot(radio)
    kind0 = radio.view(["channel"]).get("ch.kind")   # the HIL channel's kind, back after the edit
    with radio.hil_edit(lambda img: make_p25_trunk(img, number, plan, cc_hz, cc_hz, tx=False, iden=False, sysn=sysn,
                                                   entry=entry)):
        v = radio.wait_for(lambda x: x.get("ch.kind") == str(KIND_P25_TRUNK) and x.get("p25t.on") == "1", 6.0,
                           sections=("core", "channel", "p25", "p25_trunk"), what="the trunked channel running")
        if v.get("mode") != "p25":
            skip("no_hw", "the channel is parked: the board's air interface can't carry P25")
        tg = as_int(v.get("p25.run.tx_dst")) or 0
        if not tg:
            skip("state", "the channel has no talk group to grant")
        follows_p2 = v.get("p25t.tdma_rx") == "1"
        step = call_s + MIX_GAP_S
        calls = []
        for r in range(MIX_ROUNDS):
            # the Phase 2 calls take each TDMA carrier and slot in turn
            calls.append({"freq": tdma_hz[r % 2] / 1e6, "tg": tg, "slot": r % 2, "ambe_hex": ambe.hex()})
            calls.append({"freq": fdma_hz / 1e6, "tg": tg, "phase": 1, "imbe_hex": imbe.hex()})
        for k, c in enumerate(calls):
            c.update({"src": RX_SRC, "start_s": 3.0 + k * step, "s": call_s})
        seconds = calls[-1]["start_s"] + call_s + 2.0
        center = fdma_hz / 1e6         # the job's own frequency: a plan channel; the bench centers its mix on the site
        for f in freqs:
            sdr_bench._tx_check(f / 1e6)
        v0 = radio.view(["core", "p25", "p25_trunk"])
        p2_0 = radio.view(["p25_p2"])
        rec = None
        with sdr_bench.lease():
            for f in freqs:
                sdr_bench._api_claim(f / 1e6)
            if mic_dev:
                rec_path = str(tmp_path / "phase_mix.wav")
                rec = subprocess.Popen(["arecord", "-q", "-D", mic_dev, "-f", "S16_LE", "-r", "16000", "-c", "1",
                                        "-d", str(int(seconds + 5)), rec_path], stderr=subprocess.PIPE)
                rec_t0 = time.monotonic()
            tx = sdr_bench.tx_start("p25", center, None, max_s=seconds + 1, seconds=seconds,
                                    nac=int(SITE_NAC, 16), wacn=int(SITE_WACN, 16), sysid=int(SITE_SYSID, 16),
                                    calls=calls, carriers=[{"freq": f / 1e6, "chan": c}
                                                           for f, c in zip(freqs, SITE_CARRIERS)])
            t0, seen = time.monotonic(), []
            try:
                while time.monotonic() < t0 + seconds:
                    x = radio.view(["core", "p25", "p25_trunk", "dmr_stats"])
                    # each decoder's peak starts over with its call: Phase 1's own, Phase 2's the DMR vocoder's
                    seen.append((time.monotonic() - t0, x.get("p25t.state"), as_int(x.get("p25t.voice_hz")),
                                 as_int(x.get("p25t.slot")), as_int(x.get("p25v.peak")) or 0,
                                 as_int(x.get("voice.rx_peak")) or 0))
                    time.sleep(0.05)
            finally:
                done = tx.wait(seconds + 20)
                if rec is not None:
                    rec.terminate()
                    rec.wait(timeout=10)
        v1 = radio.wait_for(lambda x: x.get("p25.rx") != "1", 3.0, sections=("core", "p25", "p25_trunk"),
                            what="the reception ended")
        p2_1 = radio.view(["p25_p2"])
    radio.wait_for(lambda x: x.get("ch.kind") == kind0 and x.get("p25t.on") != "1", 6.0,
                   sections=("core", "channel", "p25_trunk"), what="the channel back as it was, the follower stopped")

    def grew(key):
        return (as_int(v1.get(key)) or 0) - (as_int(v0.get(key)) or 0)

    def window(c):
        # the bench keyed after the request: the call's window from its grant to the next one, anchored on t0
        return [s for s in seen if c["start_s"] - 1.0 <= s[0] < c["start_s"] + step - 1.0]

    def peak(c):
        return max([s[5 if "slot" in c else 4] for s in window(c) if s[1] == P25T_VOICE] or [0])

    tuned = [{(s[2], s[3]) for s in window(c) if s[1] == P25T_VOICE} for c in calls]
    peaks = [peak(c) for c in calls]
    heard = []
    if rec is not None and os.path.isfile(rec_path) and os.path.getsize(rec_path) > 44:
        import audio_check
        x, fs = audio_check.load_wav(rec_path)
        refs = {}
        for kind, path, tail in (("P1", imbe_path, "_imbe_decoded.wav"), ("P2", ambe_path, "_decoded.wav")):
            ref = os.path.splitext(path)[0] + tail
            refs[kind] = audio_check.load_wav(ref) if os.path.isfile(ref) else None
        off = t0 - rec_t0
        for c in calls:
            ref = refs["P2" if "slot" in c else "P1"]
            # the radio joins a moment after the grant: the speech starts up to a few seconds into the call's window
            heard.append(ref and audio_check.match_speech(x, fs, ref[0], ref[1], c["start_s"] + off - 0.5,
                                                          c["start_s"] + off + 2.5))
    kinds = ["P2" if "slot" in c else "P1" for c in calls]
    print(f"\ntalk group {tg}; Phase 2 followed: {follows_p2}; {len(calls)} calls of {speech_s:.1f} s speech "
          f"{kinds}; per call (voice Hz, slot): {tuned}; decoded peak per call: {peaks}; heard at "
          f"the microphone: {[str(m) for m in heard] or 'n/a'} ({rec_path if heard else ''}); "
          f"grants {grew('p25t.grants')}, follows {grew('p25t.follows')}, TDMA "
          f"{grew('p25t.tdma')}, refused {grew('p25t.refused')}; calls {grew('p25.rx_calls')}, voice frames "
          f"{grew('p25.voice')} ({grew('p25.voice_bad')} bad); bench {done}")
    p1 = [k for k, c in enumerate(calls) if "slot" not in c]
    p2 = [k for k, c in enumerate(calls) if "slot" in c]
    sent = {k: sum(c.get(k, 0) for c in (done or {}).get("carriers", [])) for k in ("imbe_frames", "ambe_frames")}
    if not sent["imbe_frames"] or not sent["ambe_frames"]:
        skip("bench", f"the bench board sent no recorded speech (its p25 job lacks imbe_hex / ambe_hex): {done}")
    want = {"imbe_frames": len(p1) * (len(imbe) // 11), "ambe_frames": len(p2) * (len(ambe) // 9)}
    assert all(sent[k] >= want[k] for k in want), f"the bench sent less speech than asked: {sent}"
    assert any(s[1] == P25T_CONTROL for s in seen), \
        "the control channel never held: " + ", ".join(f"{k[5:]} {v1.get(k)}" for k in TRUNK_KEYS)
    for k in p1:
        assert fdma_hz in {f for f, _ in tuned[k]}, \
            f"Phase 1 call {k} (after a Phase 2 call) not followed to {fdma_hz} Hz: {sorted(tuned[k], key=str)}"
        if v1.get("p25v.built") == "1":
            assert peaks[k] >= MIX_PEAK_MIN, f"Phase 1 call {k} decoded to peak {peaks[k]}: no speech played"
    if follows_p2:
        for k in p2:
            c = calls[k]
            assert (round(c["freq"] * 1e6), c["slot"]) in tuned[k], \
                f"Phase 2 call {k} not followed to {c['freq']} MHz slot {c['slot']}: {sorted(tuned[k], key=str)}"
            assert peaks[k] >= MIX_PEAK_MIN, f"Phase 2 call {k} decoded to peak {peaks[k]}: no speech played"
        # the bench fills each call's hang after its speech with voice frames too
        p2_voice_check(p2_0, p2_1, round(len(p2) * call_s / 0.02))
        assert grew("p25.rx_calls") >= len(calls), f"{grew('p25.rx_calls')} receptions counted for {len(calls)} calls"
        # each call joins a moment after its grant: most of every call's frames, few of them bad
        want = int(len(calls) * speech_s / 0.02 * 0.8)
        assert grew("p25.voice") >= want, f"{grew('p25.voice')} voice frames, under {want} for {len(calls)} calls"
    else:
        for k in p2:
            assert not tuned[k], f"Phase 2 call {k} tuned on a build that can't follow it: {sorted(tuned[k], key=str)}"
        assert grew("p25t.tdma") >= len(p2), f"{grew('p25t.tdma')} TDMA grants counted for {len(p2)} calls"
        # what the skipped-call notice on the home screen reads
        assert v1.get("p25t.refused") == "2" and v1.get("p25t.refused_tg") == str(tg), \
            f"last refusal {v1.get('p25t.refused')} for talk group {v1.get('p25t.refused_tg')}, not TDMA (2) for {tg}"
        assert grew("p25.rx_calls") >= len(p1), \
            f"{grew('p25.rx_calls')} receptions counted for the {len(p1)} Phase 1 calls"
    assert grew("p25.voice_bad") * 20 <= max(1, grew("p25.voice")), \
        f"{grew('p25.voice_bad')} of {grew('p25.voice')} voice frames bad"
    assert grew("p25.tx_calls") == 0 and grew("p25t.bursts") == 0, "the radio sent something"
    for k in (range(len(calls)) if follows_p2 else p1) if heard else ():
        m = heard[k]
        assert m and m.level_db >= MIX_HEARD_DB, f"{kinds[k]} call {k} not heard at the microphone: {m}"
        assert m.ok, f"{kinds[k]} call {k} heard at the microphone, but not as the countdown sent: {m}"
