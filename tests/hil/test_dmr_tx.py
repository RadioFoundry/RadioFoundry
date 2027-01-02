# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Radio DMR transmit checked off air by the SDR bench (opt-in: --allow-rf --allow-service-stop; the radio and the
bench's receivers only, the bench never transmits here).

The radio, on low power on the DMR test channel, keys for 3 s through the debug link's PTT. On the bench, the receive
board's burst records with the keying envelope (dmr_watch_start waveform) and the bench modem's DMR listener (a bench_tx
listen job) run during the over. The checks are dmr_bench.py's check_tx and check_modem_calls, on the radio's own
transmission (from its first voice LC header, by source ID):

- SDR: MS sync only; the channel's color code only; at least one voice LC header (3 expected); header and terminator
  LC with source = the radio's own ID (dmr.own_id), destination = the channel's talk target (dmr.target_id), FLCO 0
  (group) or 3 (private); embedded LC decoded and equal to the header's; a terminator after the last voice burst;
  voice A-F in whole superframes; same-slot spacing 60.00 +- 0.05 ms; |carrier offset| < --max-foff Hz (median over
  the bursts, default 500, corrected for the SDR's own error by the SDR bench's calibration); burst on-time 27-31.5 ms; ramps < 1.5 ms (ETSI TS 102 361-1 10.2.3.1.1; a board's
  board.toml [hil.limits] dmr_tx_ramp_ms overrides it, and the check names the reason); no
  overlaps, power steps or unexplained carrier; capture clipping < 1 %.
- bench modem: exactly one call, started by a header (not late entry), ended by a terminator, source = the radio's
  ID, voice bursts in whole superframes, AMBE FEC corrections at most 0.5 % of the AMBE bits heard (the bench modem
  is overloaded by the radio a meter away, even at 50 mW: a few corrected bits are its own; more than any are a
  warning). When the capture still clips (1 % or more of
  the samples at the ADC rails) the waveform checks (sync family, A-F order, spacing, on-time, ramps, overlaps, power
  steps, stray carrier) are reported as not judged, with a warning; the decoded content stays strict.
- radio: the call stack counted one TX call (call.tx_calls + 1), no TX underruns, and where the board reports it the
  bursts were keyed through idle (dmr.keyed_direct 0, and no dmr.keyed_direct_n added during the call), not
  straight from RX as an SFR does.
- talker alias: when the channel sends one (dmr.tx_alias not empty), the alias assembled from the embedded talker
  alias LCs (FLCO 4-7) on air equals it.

test_dmr_tx_talker_alias (also --allow-codeplug-write): the HIL zone's DMR channel's talker alias flag (TS1 text) is
turned on for the test (Radio.hil_edit, taken back after); dmr.alias_tx=1 and
dmr.tx_alias = the radio name; a 4 s over: the alias the SDR decodes from the embedded LCs and the one the bench
modem's listener assembles equal dmr.tx_alias (at least one of the two must have heard it complete; both, when they
did, must agree), call.tx_alias_lcs grew.

test_dmr_tx_after_toned_fm_channel: the HIL zone's receive-only FM channel on --dmr-freq with a 233.6 Hz receive CTCSS
tone (hil_channels "fm_tone"). Three
times: the radio receives on that FM channel for 1.5 s, goes back to the DMR test channel and keys a 2 s over. Every
over must reach the air: the SDR decodes voice bursts from the radio's ID, or the bench modem hears its call. The
radio's own counters (call.tx_calls + 1) are not enough: an FM receive tone left on in the RF chip keyed the chip's
sub-audio onto the 4FSK, so every burst was sent and counted but none decoded on air (issue 685).

test_dmr_tx_permit_before_key: a 3 s over plays the talk permit (beep.played grew), and on air the over starts with
three voice LC headers from us that decode, each within 1.5 dB of the over's median burst level, with no burst 2 dB or
more under it. On a board that holds its beeps off the air (the HR_C7000 TX gate, its "pg" diagnostics line) the
permit plays before the key-up, and the gate closed (g + 1) and never found the beep still sounding (l) or ring play
on (ra). Other boards play it once the voice is on air (radio-features.md 4), so the over must be whole around it, and
the mic the board hands the vocoder is muted while it plays (the speaker reaches the mic, issue 532): at least
PERMIT_MUTED_BLOCKS blocks of the over went out as silence (voice.tx_mic_muted).

test_dmr_privacy_tx: Motorola basic privacy key 1 loaded (RADIO op 19), a 3 s over: every voice LC header and
terminator from us that the SDR or the bench modem decoded carries the privacy service option (so & 0x40), every
embedded call LC FID 0x10, and a clear over just before carries no privacy option. The scrambling itself isn't
checked (the microphone's frames are unknown; the bench modem's frame counts are printed). The key is turned off
afterwards (the test skips when a key was set already).

test_dmr_tx_encode_options: per vocoder encode option set (0x3 = the default flags word 0x1840, 0x0 = 0x800, 0x2 =
0x1800 with Mic noise reduction off, 0x7 = 0x3840 with Mic AGC on; docs/spec/dmr-voice.md 6), set over the debug link
(SETTING 31, RAM only): voice.enc_options equals the set, a 3 s over passes the checks above, voice.enc_flags after the
over is the word (where the board reports it), and the options in force before are back afterwards. The AMBE
parameter statistics of what the bench modem heard (a quiet room, nobody talking) are printed, not judged.

test_dmr_tx_split_repeater (also --allow-codeplug-write and --split-tx-mhz): the HIL zone's DMR channel's TX frequency is set
to --split-tx-mhz for the test (Radio.hil_edit, taken back after), so the channel is a repeater pair: RX
--dmr-freq, TX --split-tx-mhz. The bench modem is a duplex repeater on that pair (a bench_repeater job, input
--split-tx-mhz, output --dmr-freq), down at the key-up. A 4 s over: the radio sends its wake-up (BS_Dwn_Act, seen by
the SDR on --split-tx-mhz) and listens; the repeater keys its outbound 0.6 s after the key-up, inside the first listen
window; the radio must hear it on --dmr-freq and go on to voice: tx_voice reached, never tx_error no_repeater,
call.tx_calls + 1, call.tx_denied unchanged, and the SDR or the repeater's input hears a voice LC header from the
radio's ID and its voice bursts, on the test channel's TS (90% of them, by the repeater's input and by the outbound
capture's slot grid, the latter only when 90% of its labeled bursts fit that grid). A radio whose one synthesizer stays on the TX frequency after the wake-up is deaf to
the answer and gives up with no_repeater (issue 72). The repeater answers on a timer rather than on the BS_Dwn_Act
because its idle receiver didn't hear a radio on this bench (2026-10-18); keyed, it does. Whether the radio still hears
the outbound while it talks (dmr.repeater_up during tx_voice) is printed, not judged: the HR_C7000 radios don't
receive between their own bursts outside SFR (tx_listen).
"""
import collections
import os
import time
import warnings

import pytest

import rfoundry_hil
from rfoundry_hil import DebugLinkError, skip
from hil_config import rig

PTT_S = 3.0
# test_dmr_tx_bursts_clean: bits corrected in an LC header or terminator, and the voice bursts' mean bit errors, at
# most. A clean over can read 1 in every header and terminator, and a noisy reading 3; a PA switched off early leaves
# 16 to 25
DATA_BITS_MAX = 5
VOICE_BITS_MAX = 1.0
DEV_HZ = (1750, 2140)     # the outer symbols' deviation, 1944 Hz +-10% (ETSI TS 102 361-1)
GPS_PTT_S = 6.5   # test_dmr_gps_tx: a modem can hold the position back for the first 4.5 s or so
SOUND_S = 1.5    # the over that measures the carrier for the envelope's threshold
# dmr_bench.check_tx items that judge the waveform, meaningless in a capture whose ADC clipped
SDR_WAVEFORM_CHECKS = ("capture not saturated", "sync family", "voice A-F in order", "same-slot spacing", "ramps",
                       "no overlapping bursts", "no power steps", "burst on-time", "no unexplained carrier",
                       "off-slot residual")


def talker_alias_on_air(bursts):
    """The talker alias in the embedded LCs sdrmon decoded (FLCO 4 header, 5-7 blocks; TS 102 361-2 7.2.18-7.2.21),
    or None. Bit layout as core/dmr/call/dmr_lc.c: octet 2 = format (2) + length (5) + the first data bit, then 48 bits
    in the header and 56 per block from octet 2; 8-bit text starts after one pad bit."""
    lcs = {}
    for b in bursts:
        lc = b.get("lc") or {}
        if 4 <= lc.get("emb_flco", -1) <= 7 and "raw" in lc:
            lcs[lc["emb_flco"]] = bytes.fromhex(lc["raw"])
    if 4 not in lcs:
        return None
    bits = lambda data: [(byte >> (7 - i)) & 1 for byte in data for i in range(8)]
    h = lcs[4]
    fmt, length = h[2] >> 6, (h[2] >> 1) & 0x1F
    stream = [h[2] & 1] + bits(h[3:9])
    for flco in (5, 6, 7):
        if flco not in lcs:
            break
        stream += bits(lcs[flco][2:9])
    width, at = (7, 0) if fmt == 0 else (8, 1)
    chars = []
    for _ in range(length):
        if at + width > len(stream):
            break
        chars.append(int("".join(map(str, stream[at:at + width])), 2))
        at += width
    return bytes(chars).decode("latin-1")


def ended_on_last_burst(radio):
    """How many transmissions the driver ended at their last burst instead of waiting for the modem's report
    (board.sct_tx_early), None on a radio whose modem driver doesn't do that"""
    n = radio.view(["board", "board_more"]).get("board.sct_tx_early", "")
    return int(n) if n.isdigit() else None


@pytest.mark.feature("dmr_voice")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.sdr_rx
def test_dmr_tx_off_air(radio, sdr_bench, pytestconfig):
    if "DMR" not in radio.features():
        skip("not_built", "built without DMR")
    freq, cc = rig(pytestconfig, "dmr-freq"), rig(pytestconfig, "dmr-cc")
    radio.go_home()
    radio.dmr_vfo(round(freq * 1e6))
    radio.lowest_power()
    d = radio.view(["dmr"])
    own, target, private = int(d["dmr.own_id"]), int(d["dmr.target_id"]), d.get("dmr.target_private") == "1"
    ch_cc = int(radio.view(["channel"])["ch.color_code"])
    if own == 0:
        skip("state", "the radio has no DMR ID (dmr.own_id=0)")
    assert ch_cc == cc, f"the channel's color code {ch_cc} != --dmr-cc {cc}"
    sdr_bench.need_dmr_waveform(freq)
    rdir = sdr_bench.run_dir("hil_dmr_tx")
    floor_db = _sound_carrier(radio, sdr_bench, rdir, freq, cc)
    radio.reset_counters()
    _, before = radio.counters()
    k0 = radio.view(["dmr"])
    ended = ended_on_last_burst(radio)
    # waveform: check_tx judges burst on-time, keying ramps, power steps, overlaps and clipping
    with sdr_bench.lease():
        watch = sdr_bench.dmr_watch_start(rdir, freq, PTT_S + 8, cc, waveform=True, floor_db=floor_db)
        lis = sdr_bench.listen_start(freq, cc, seconds=PTT_S + 6, ambe_out=sdr_bench.run_path(rdir, "heard"))
        radio.ptt_for(PTT_S)
        radio.wait_for(lambda v: v.get("state") != "tx", timeout=3, what="TX ended")
        heard = sdr_bench.listen_result(lis)
        sdr_bench.dmr_watch_wait(watch)
    sdr = sdr_bench.dmr_watch_result(watch)
    _, after = radio.counters()
    now_ended = ended_on_last_burst(radio)
    # An ordinary call keys every burst through idle, never straight from RX (hal_radio_t.dmr_keying; boards
    # without it don't report the key)
    k = radio.view(["dmr"])
    assert k.get("dmr.keyed_direct") in (None, "0"), "an ordinary DMR call keyed its bursts straight from RX (dmr.keyed_direct=1)"
    if "dmr.keyed_direct_n" in k:	# every burst of the call, not only the last
        direct = int(k["dmr.keyed_direct_n"]) - int(k0["dmr.keyed_direct_n"])
        idle = int(k["dmr.keyed_idle_n"]) - int(k0["dmr.keyed_idle_n"])
        assert direct == 0 and idle > 0, f"ordinary call: {direct} bursts keyed straight from RX, {idle} through idle"
    _report(_tx_checks(sdr, heard, own, target, private, cc, before, after, d.get("dmr.tx_alias", ""), pytestconfig,
                       _limits(radio)), sdr_bench, rdir)
    # Left to the modem, a call can end with an empty burst after its terminator. The driver does so when a frame was late
    # or unanswered, which is rare: not in three calls in a row
    for _ in range(2):
        if ended is None or now_ended > ended:
            break
        with sdr_bench.lease():
            radio.ptt_for(SOUND_S)
            radio.wait_for(lambda v: v.get("state") != "tx", timeout=3, what="TX ended")
        now_ended = ended_on_last_burst(radio)
    assert ended is None or now_ended > ended, "the driver left three calls' ends to the modem (board.sct_tx_early)"


def _sound_carrier(radio, sdr_bench, rdir, freq, cc):
    """A short over, watched: the floor the judged over's envelope is keyed from (SdrBench.carrier_floor_db)."""
    with sdr_bench.lease():
        probe = sdr_bench.dmr_watch_start(rdir, freq, SOUND_S + 3, cc, waveform=True)
        radio.ptt_for(SOUND_S)
        radio.wait_for(lambda v: v.get("state") != "tx", timeout=3, what="TX ended")
        return sdr_bench.carrier_floor_db(sdr_bench.dmr_watch_result(probe))


def _limits(radio):
    """The radio's board's pass limit overrides (board.toml [hil.limits]), {} for none."""
    return rfoundry_hil.board_hil(rfoundry_hil.board_id(radio.version().get("board"))).get("limits", {})


def burst_carrier(sdr):
    """The bursts' carrier offset in a dmr_watch_result() (median, Hz; corrected by the ppm the capture recorded), None
    without a burst"""
    fo = sorted(b["foff_hz"] for b in sdr.get("bursts", []))
    return fo[len(fo) // 2] if fo else None


def _tx_checks(sdr, heard, own, target, private, cc, before, after, alias, pytestconfig, limits=None):
    """The dmr_bench checks on one over from us (the module docstring): the SDR analysis, the bench modem's
    calls, the radio's counters before and after the over; limits: the board's overrides. Returns the
    dmr_bench.Checks."""
    import dmr_bench
    c = dmr_bench.Checks()
    dmr_bench.check_tx(sdr, {"flco": 3 if private else 0, "dst": target}, own, cc, c, limits)
    dmr_bench.check_modem_calls(heard, own, c)
    c.items = [i for i in c.items if not i["check"].startswith("|frequency offset|")    # replaced below
               and not i["check"].startswith("bench modem: AMBE FEC")]
    for k in [r for r in heard if "call" in r][:1]:
        fixed, frames = k.get("ambe_fec_bits_corrected", 0), k.get("ambe_frames", 0)
        c.add("bench modem: AMBE FEC corrections <= 0.5 % of the bits", fixed <= 0.005 * 72 * max(1, frames),
              f"{fixed} bits in {frames} frames")
        if fixed:
            warnings.warn(f"the bench modem corrected {fixed} AMBE bits in {frames} frames (overloaded?)")
    max_foff = pytestconfig.getoption("--max-foff")
    med = burst_carrier(sdr)
    if med is not None:
        c.add(f"|carrier offset| < {max_foff} Hz", abs(med) < max_foff, f"median {med:.0f} Hz")
    tx_calls = after.get("call.tx_calls", 0) - before.get("call.tx_calls", 0)
    c.add("radio: one TX call", tx_calls == 1, f"{tx_calls}")
    under = after.get("call.tx_underruns", 0) - before.get("call.tx_underruns", 0)
    c.add("radio: no TX underruns", under == 0, f"{under}")
    if alias:
        got = talker_alias_on_air(sdr.get("bursts", []))
        c.add(f"talker alias on air = {alias!r}", got == alias, repr(got))
    else:
        print("talker alias: the channel sends none (dmr.tx_alias empty, or firmware without the key)")
    clip = next((float(i["detail"].split()[0]) for i in c.items if i["check"].startswith("capture not saturated")),
                0.0)
    if clip >= 1.0:
        # A clipped capture distorts the waveform (false BS syncs, timing and power-step artifacts): those checks
        # aren't judged, with a warning. What the SDR decoded (CC, LCs, embedded LC, headers, terminator) and the
        # bench modem's checks stay strict.
        for i in c.items:
            if i["ok"] is False and i["check"].startswith(SDR_WAVEFORM_CHECKS):
                i["ok"], i["detail"] = None, f"{i['detail']} (not judged: the capture clipped {clip:.1f} %)"
        warnings.warn(f"the SDR capture clipped {clip:.1f} %: waveform checks not judged (the bench needs an "
                      f"attenuator in front of the RTL-SDR)")
    return c


def _report(c, sdr_bench, rdir):
    for i in c.items:
        print(f"{ {True: 'ok  ', False: 'FAIL', None: 'man '}[i['ok']]} {i['check']}  {i['detail']}")
    print(f"captures: {sdr_bench.run_path(rdir)}")
    failed = [i for i in c.items if i["ok"] is False]
    assert not failed, "; ".join(f"{i['check']} ({i['detail']})" for i in failed)


@pytest.mark.feature("dmr_gps")
@pytest.mark.feature("position", optional=True)
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.sdr_rx
def test_dmr_gps_tx(radio, sdr_bench, pytestconfig):
    """Our ETSI GPS Info (FLCO 8) in the alias superframes: a fixed position and "Send in DMR calls" set over the
    debug link (the position service's settings: no APRS needed), then two overs of GPS_PTT_S, long enough for the
    position to go out. The bench modem's listener decodes the GPS Info LC in both (a bench_tx listen job: the call's
    "gps"). In the bursts the SDR decodes, every voice LC header, terminator and voice burst carries the channel's
    color code, both overs end with a terminator, and every embedded LC is one this radio sends. Two overs: a fault
    can show first in the headers after the over with the position. The settings are put back afterwards."""
    if "DMR_GPS" not in radio.features():
        skip("not_built", "needs CONFIG_DMR_GPS")
    if radio.view(["dmr"]).get("dmr.tx_gps") == "0":
        skip("no_hw", "the modem can't send GPS Info in a call (dmr.tx_gps=0)")
    freq, cc, _, d = _dmr_tx_setup(radio, pytestconfig)
    own = int(d["dmr.own_id"])
    before = radio.view(["aprs_set"])
    lat, lon = 33.7490, -84.3880
    try:
        radio.link.aprs_set("lat", lat)
        radio.link.aprs_set("lon", lon)
        radio.link.aprs_set("pos_src", 3)          # fixed
        radio.link.aprs_set("dmr_gps", 1)
        overs = [_over(radio, sdr_bench, freq, cc, GPS_PTT_S, "hil_dmr_gps") for _ in range(2)]
    finally:
        radio.link.aprs_set("dmr_gps", 0)
        radio.link.aprs_set("pos_src", int(before.get("set.aprs_pos_src", 0)))
    for n, (sdr, heard) in enumerate(overs, 1):
        calls = [r for r in heard if "call" in r]
        print(f"over {n}: bench heard {calls}")
        assert len(calls) == 1 and calls[0].get("gps"), calls
        glat, glon, err = calls[0]["gps"]
        assert abs(glat - lat) < 2e-5 and abs(glon - lon) < 2e-5, calls[0]["gps"]
        assert err == 3, err        # a typed position: 200 m estimate, error code 3 (< 2 km)
        bursts = sdr["bursts"]
        data = [b for b in bursts if b["kind"] in ("VLC_HDR", "TERM_LC")]
        print(f"over {n}: {[(b['kind'], b['cc']) for b in data]}, {sum(1 for b in bursts if b['voice'])} voice bursts")
        assert data and data[0]["kind"] == "VLC_HDR", f"over {n}: no voice LC header decoded"
        assert data[-1]["kind"] == "TERM_LC", f"over {n}: no terminator after the voice"
        # Headers and terminators must have it; a voice burst with the sync carries none
        bad = [f"{b['kind']} at {b['t_ms']:.0f} ms: {b['cc']}" for b in bursts
               if b["cc"] != cc and (b in data or b["cc"] is not None)]
        assert not bad, f"over {n}: color codes other than {cc}: {bad}"
        # The call's LC names us; FLCO 4-7 is the talker alias, 8 the position
        lcs = [b["lc"] for b in bursts if b["voice"] and (b.get("lc") or {}).get("emb_flco") is not None]
        odd = [lc for lc in lcs if not 4 <= lc["emb_flco"] <= 8 and lc.get("src") != own]
        assert not odd, f"over {n}: embedded LCs that aren't ours: {odd[:3]}"


def _dmr_tx_setup(radio, pytestconfig, channel=False):
    """The DMR test channel at the lowest power: (MHz, color code, zone position, dmr view). The DMR VFO; the HIL zone's
    DMR channel for a test about channels (channel=True; marker hil_channels("dmr")), with position None in the VFO."""
    if "DMR" not in radio.features():
        skip("not_built", "built without DMR")
    freq, cc = rig(pytestconfig, "dmr-freq"), rig(pytestconfig, "dmr-cc")
    radio.go_home()
    pos = radio.hil_channel("dmr") if channel else None
    if not channel:
        radio.dmr_vfo(round(freq * 1e6))
    radio.lowest_power()
    d = radio.view(["dmr"])
    if int(d["dmr.own_id"]) == 0:
        skip("state", "the radio has no DMR ID (dmr.own_id=0)")
    return freq, cc, pos, d


def _over(radio, sdr_bench, freq, cc, seconds, tag):
    """A PTT over watched by the SDR and heard by the bench modem; returns (sdr analysis, bench lines). The SDR's
    bursts are decoded on the bench (dmr_watch_*: only the LC, kind and timing fields these tests read come back, no
    raw I/Q)."""
    rdir = sdr_bench.run_dir(tag)
    with sdr_bench.lease():
        watch = sdr_bench.dmr_watch_start(rdir, freq, seconds + 8, cc)
        lis = sdr_bench.listen_start(freq, cc, seconds=seconds + 6)
        radio.ptt_for(seconds)
        radio.wait_for(lambda v: v.get("state") != "tx", timeout=3, what="TX ended")
        heard = sdr_bench.listen_result(lis)
        sdr = sdr_bench.dmr_watch_result(watch)
    print(f"captures: {sdr_bench.run_path(rdir)}" if "cap" in watch else "bursts decoded on the bench")
    return sdr, heard


@pytest.mark.feature("dmr_voice")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_rx
def test_dmr_tx_timeout(radio, sdr_bench, pytestconfig):
    """With PTT still held, a timed-out simplex call ends with F and one terminator within the air-time bound."""
    from test_radio_features import settings

    freq, cc, _, d = _dmr_tx_setup(radio, pytestconfig)
    ch = radio.core()
    if ch["rx_hz"] != ch["tx_hz"]:
        skip("state", "the test needs a simplex DMR channel")
    own = int(d["dmr.own_id"])
    with settings(radio, tot_s=2, tot_warn_s=0), sdr_bench.lease():
        if radio.core()["tot_s"] != "2":
            skip("state", "the channel overrides the radio's transmit timeout")
        watch = sdr_bench.dmr_watch_start(sdr_bench.run_dir("hil_dmr_tot"), freq, 4, cc)
        radio.link.ptt(True, 5000)
        try:
            radio.wait_for(lambda v: v.get("dmr.tx_error") == "timeout" and v.get("tx_deny") == "timeout",
                           timeout=3, sections=("core", "dmr"), what="DMR timeout with PTT held")
            bursts = sdr_bench.dmr_watch_result(watch)["bursts"]
        finally:
            radio.link.ptt(False)

    lc = [b for b in bursts if (b.get("lc") or {}).get("src") == own]
    headers = [b for b in lc if b["kind"] == "VLC_HDR"]
    ends = [b for b in lc if b["kind"] == "TERM_LC"]
    assert headers and len(ends) == 1, lc
    start, end = headers[0], ends[0]
    assert headers[-1]["t_ms"] < end["t_ms"], lc
    voice = [b for b in bursts if b["slot"] == start["slot"] and b["kind"].startswith("VOICE")
             and start["t_ms"] < b["t_ms"] < end["t_ms"]]
    assert voice and voice[-1]["kind"] == "VOICE_F", voice
    assert 59 <= end["t_ms"] - voice[-1]["t_ms"] <= 61
    # The first header is no earlier than PTT. The host test checks the exact cut point against PTT.
    assert 0 < end["t_ms"] - start["t_ms"] <= 2361


@pytest.mark.feature("dmr_voice")
@pytest.mark.radio_tx
@pytest.mark.sdr_rx
def test_dmr_tx_bursts_clean(radio, sdr_bench, pytestconfig):
    """Every burst of an over decodes clean on the bench (bursts decoded there, no raw I/Q): each voice LC header
    and the terminator pass BPTC and RS with at most DATA_BITS_MAX bits corrected, and the voice bursts carry at most
    VOICE_BITS_MAX bit errors on average. A PA switched off before the burst's modulation ended left 16 to 25 bit
    errors in the last 4 ms of every header and terminator, while the voice still decoded. The headers go 60 ms
    apart, and where the bench reads it the deviation is 1944 Hz +-10% (at 65% of it every burst still decoded)."""
    freq, cc, _, d = _dmr_tx_setup(radio, pytestconfig)
    if not sdr_bench.can_watch(freq):
        skip("bench", f"the SDR bench can't decode bursts on {freq} MHz (no shared daemon, or outside its window)")
    with sdr_bench.lease():
        watch = sdr_bench.bursts_start(freq, PTT_S + 5, cc=cc)
        radio.ptt_for(PTT_S)
        radio.wait_for(lambda v: v.get("state") != "tx", timeout=3, what="TX ended")
        rows, _ = sdr_bench.bursts_result(watch)
    data = [r for r in rows if r.get("kind") in ("VLC_HDR", "TERM_LC")]
    voice = [r for r in rows if str(r.get("kind", "")).startswith("VOICE")]
    for r in data:
        print(f"{r['t_rel_ms']:8.1f} {r['kind']:8} fec {r['fec']}")
    errs = [r["fec"].get("bit_err_est") or 0 for r in voice]
    print(f"{len(voice)} voice bursts, bit errors {errs}")
    assert [r["kind"] for r in data].count("VLC_HDR") >= 1, f"no voice LC header decoded ({len(rows)} bursts)"
    assert data[-1]["kind"] == "TERM_LC", "no terminator after the voice"
    # The headers go one per slot of ours, 60 ms apart (they went a slot in four when each waited for its answer)
    hdr = [r["t_rel_ms"] for r in data if r["kind"] == "VLC_HDR"]
    gaps = [round(b - a) for a, b in zip(hdr, hdr[1:])]
    assert all(abs(g - 60) <= 2 for g in gaps), f"voice LC headers {gaps} ms apart, not 60"
    bad = [f"{r['kind']} at {r['t_rel_ms']:.0f} ms: {r['fec']}" for r in data
           if not r["fec"].get("fec_ok") or (r["fec"].get("bit_err_est") or 0) > DATA_BITS_MAX]
    assert not bad, "LC bursts with FEC errors: " + "; ".join(bad)
    mean = sum(errs) / max(1, len(errs))
    assert voice and mean <= VOICE_BITS_MAX, f"voice bursts average {mean:.1f} bit errors"
    dev = [r["dev_hz"] for r in rows if r.get("dev_hz")]
    if dev:     # a bench that reports it: the outer symbols' deviation
        d_mean = sum(dev) / len(dev)
        print(f"DMR deviation {d_mean:.0f} Hz over {len(dev)} bursts")
        assert DEV_HZ[0] <= d_mean <= DEV_HZ[1], f"DMR deviation {d_mean:.0f} Hz, not 1944 Hz +-10%"


@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("dmr_talker_alias")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_or_modem
@pytest.mark.codeplug_write
def test_dmr_tx_talker_alias(radio, sdr_bench, pytestconfig):
    if "DMR_TALKER_ALIAS" not in radio.features():
        skip("not_built", "built without CONFIG_DMR_TALKER_ALIAS")
    import cps_client
    freq, cc, _, d = _dmr_tx_setup(radio, pytestconfig, channel=True)     # the edit is to a stored channel
    if d.get("dmr.ts") != "1":
        skip("state", "the test channel is on TS2: the edit sets the TS1 flag")
    number = int(radio.core()["channel_number"])

    _, before = radio.counters()
    with radio.hil_edit(lambda img: cps_client.set_channel_alias(img, number, ts1=True)):
        v = radio.wait_for(lambda x: x.get("dmr.alias_tx") == "1", timeout=5, sections=("dmr",),
                           what="talker alias TX on (dmr.alias_tx)")
        alias = v.get("dmr.tx_alias", "")
        if not alias:
            skip("state", "the codeplug has no radio name: the talker alias is the radio name")
        sdr, heard = _over(radio, sdr_bench, freq, cc, 4.0, "hil_dmr_alias")
    _, after = radio.counters()
    radio.wait_for(lambda x: x.get("dmr.alias_tx") == "0", timeout=5, sections=("dmr",), what="alias TX off again")
    lcs = after.get("call.tx_alias_lcs", 0) - before.get("call.tx_alias_lcs", 0)
    on_sdr = talker_alias_on_air(sdr.get("bursts", []))
    calls = [r for r in heard if "call" in r]
    on_bench = calls[0].get("talker_alias") if calls else None
    print(f"alias {alias!r}: SDR {on_sdr!r}, bench modem {on_bench!r}, call.tx_alias_lcs +{lcs}")
    assert lcs >= 1, f"call.tx_alias_lcs +{lcs}"
    assert on_sdr is not None or on_bench is not None, "neither receiver assembled the talker alias"
    for name, got in (("SDR", on_sdr), ("bench modem", on_bench)):
        assert got is None or got == alias, f"{name} heard alias {got!r}, the radio sends {alias!r}"


FM_VISITS = 3
FM_DWELL_S = 1.5
VISIT_OVER_S = 2.0
VISIT_MIN_VOICE = 12    # of the ~33 voice bursts in a 2 s over: the SDR heard the over, not a stray burst


@pytest.mark.feature("dmr_voice")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_or_modem
@pytest.mark.hil_channels("dmr", "fm_tone")
def test_dmr_tx_after_toned_fm_channel(radio, sdr_bench, pytestconfig):
    """DMR overs after visits to an FM channel with a receive tone on the same frequency (the HIL zone's, receive only:
    never keyed here): each over reaches the air"""
    freq, cc, pos, d = _dmr_tx_setup(radio, pytestconfig, channel=True)
    own = int(d["dmr.own_id"])
    number = int(radio.core()["channel_number"])
    rows = []
    for k in range(FM_VISITS):
        radio.hil_channel("fm_tone")
        time.sleep(FM_DWELL_S)
        radio.hil_channel("dmr")
        radio.lowest_power()        # a channel change drops the temporary power level
        v = radio.core()
        assert int(v["channel_number"]) == number, f"back on channel {v['channel_number']}, not {number}"
        time.sleep(1.0)
        _, before = radio.counters()
        sdr, heard = _over(radio, sdr_bench, freq, cc, VISIT_OVER_S, f"hil_dmr_after_fm_{k + 1}")
        _, after = radio.counters()
        calls = after.get("call.tx_calls", 0) - before.get("call.tx_calls", 0)
        voice = [b for b in sdr.get("bursts", []) if str(b.get("kind", "")).startswith("VOICE_")]
        ours = [b for b in sdr.get("bursts", []) if (b.get("lc") or {}).get("src") == own]
        modem = [r for r in heard if "call" in r and r.get("src") == own]
        on_air = (bool(ours) and len(voice) >= VISIT_MIN_VOICE) or bool(modem)
        print(f"over {k + 1} after the FM channel: call.tx_calls +{calls}; SDR {len(voice)} voice bursts, "
              f"{len(ours)} with our LC; bench modem {len(modem)} call(s), "
              f"{[r.get('voice') for r in modem]} voice bursts{'' if on_air else '  <- not on air'}")
        rows.append((calls, on_air))
    bad = [k + 1 for k, (calls, on_air) in enumerate(rows) if calls != 1 or not on_air]
    assert not bad, (f"after a visit to an FM channel with a receive tone, overs {bad} of {len(rows)} didn't reach the "
                     f"air (or the radio didn't count them: {rows})")


def _gate(radio):
    """The HR_C7000 TX gate's diagnostics line ("pg g<closings> l<late> ra<ring play while gated>", newer firmware
    adds fields after it, such as " un<speaker queue underruns>") as a dict, or None on a board without it (one whose
    beeps may sound on air)."""
    import re
    line = rfoundry_hil.find(rfoundry_hil.diag_lines(radio), "pg ")
    m = re.fullmatch(r"pg g(\d+) l(\d+) ra(\d+)(?: .*)?", line.strip()) if line is not None else None
    return {"g": int(m.group(1)), "l": int(m.group(2)), "ra": int(m.group(3))} if m else None


def _speaker_released(radio, timeout=3.0):
    """A board's speaker path line ("spk a<amplifier> o<FM audio open> p<PCM route> r<ring play>") once the PCM route
    is off, or the last one read after timeout s (the beeps after an over hold the route a few blocks), as a dict; None
    on a board without the line. The talk permit's own stream once left the route on when the voice stream took over,
    and the amplifier with it, until the radio left DMR."""
    import re
    end = time.monotonic() + timeout
    while True:
        line = rfoundry_hil.find(rfoundry_hil.diag_lines(radio), "spk ")
        m = re.fullmatch(r"spk a(\d) o(\d) p(\d) r(\d)(?: .*)?", line.strip()) if line is not None else None
        if m is None:
            return None
        spk = dict(zip("aopr", map(int, m.groups())))
        if spk["p"] == 0 or time.monotonic() >= end:
            return spk
        time.sleep(0.5)


PERMIT_LEVEL_DB = 1.5     # a header's level against the over's median (a beep on air or a late gate would dent it)
PERMIT_MUTED_BLOCKS = 6   # the permit's blocks after its first (7 x 20 ms), at least: its echo after it adds 3 more


@pytest.mark.feature("beep")
@pytest.mark.feature("dmr_voice")
@pytest.mark.radio_tx
@pytest.mark.bench_service
def test_host_link_idle_after_tx(radio, sdr_bench, pytestconfig):
    """An over leaves the host link in idle mode. Where the host UART's RXD is also the PTT line a transmit burst can
    arrive as a character with a line error (docs/spec/gotchas.md 2.13), and one handed to the protocols put the link
    in CPS mode."""
    _dmr_tx_setup(radio, pytestconfig)
    radio.wait_for(lambda v: v.get("hostlink") == "idle", timeout=12, sections=("hotspot",),
                   what="host link idle before the over")
    with sdr_bench.lease():
        radio.ptt_for(2.0)
        radio.wait_for(lambda v: v.get("state") != "tx", timeout=3, what="TX ended")
    mode = radio.link.view(["hotspot"]).get("hostlink")
    assert mode == "idle", f"host link mode {mode!r} after the over"


@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_or_modem
def test_dmr_tx_permit_before_key(radio, sdr_bench, pytestconfig):
    """The talk permit plays for the over, and the over is whole from its first burst: three voice LC headers from us
    that decode, each at the over's level (within PERMIT_LEVEL_DB of the median burst), and no burst more than 2 dB
    below it. A board that holds its beeps off the air (CAP_BEEP_NOT_ON_AIR, the HR_C7000 TX gate) plays it before it
    keys (docs/spec/dmr-modem.md): the gate closes once and never finds the beep still sounding or ring play on. A
    board without the gate (no "pg" line) plays it with the voice on air, the mic muted meanwhile (the speaker
    reaches the mic): voice.tx_mic_muted counts the blocks sent as silence. Where the modem encodes the voice
    (dmr.modem_voice=1) that gate isn't in the path, and the mute is not judged."""
    gate = _gate(radio)
    freq, cc, _, d = _dmr_tx_setup(radio, pytestconfig)
    v = radio.view()
    if v.get("ch.no_beep") == "1":
        skip("state", f"the channel on {freq} MHz turns its beeps off (no beep): no talk permit to judge")
    own = int(d["dmr.own_id"])
    # A volume at zero drops the beep before it is counted: hold one for the over, then put back what was in force
    f = radio.view(["features"])
    silent = f.get("volume.sent") == "0" and f.get("volume.src") not in (None, "none")
    back = {"soft": f.get("volume.step"), "override": f.get("volume.override")}.get(f.get("volume.src"), "knob")
    try:
        if silent:
            radio.link.volume(3)
            radio.wait_for(lambda x: x.get("volume.sent") != "0", 2.0, sections=("features",), what="the volume up")
        played = int(radio.view().get("beep.played", 0))
        sdr, heard = _over(radio, sdr_bench, freq, cc, 3.0, "hil_dmr_permit")
        after = _gate(radio)
        played = int(radio.view().get("beep.played", 0)) - played
    finally:
        if silent:
            radio.link.volume(back)
    print(f"beep.played +{played}; gate {gate} -> {after}")
    assert played >= 1, "no beep played for the over: is Settings > Talk permit off?"
    if gate is not None:
        assert after["g"] - gate["g"] >= 1, "the TX gate never closed for the over"
        assert after["l"] == gate["l"], f"the key-up found the beep still sounding ({gate['l']} -> {after['l']})"
        assert after["ra"] == gate["ra"], f"ring play was on while the gate was closed ({gate['ra']} -> {after['ra']})"
    else:
        dv = radio.view(["dmr"])
        muted = dv.get("voice.tx_mic_muted")
        print(f"voice.tx_mic_muted {muted}")
        if muted is None:
            warnings.warn("older firmware without voice.tx_mic_muted: the mic gate is not judged")
        elif dv.get("dmr.modem_voice") == "1":
            # The modem encodes its own microphone input: the voice path's mic gate never sees those blocks
            warnings.warn("the modem encodes the voice (dmr.modem_voice=1): the mic gate is not judged")
        else:
            assert int(muted) >= PERMIT_MUTED_BLOCKS, \
                f"{muted} mic blocks muted for the permit: the speaker's beep reaches the air through the mic"
    spk = _speaker_released(radio)
    assert spk is None or spk["p"] == 0, f"the PCM speaker route stayed on after the over (amplifier {spk['a']})"

    bursts = sdr.get("bursts", [])
    ours = [b for b in bursts if (b.get("lc") or {}).get("src") == own]
    assert ours, f"no burst with our source ID {own} decoded on {freq} MHz"
    start = bursts.index(ours[0])
    # The over ends at our terminator: bursts after it (another station, the bench) don't judge its level
    end = next((i for i in range(start, len(bursts)) if bursts[i].get("kind") == "TERM_LC"
                and (bursts[i].get("lc") or {}).get("src") == own), len(bursts) - 1)
    over = bursts[start:end + 1]
    headers = [b for b in over[:3] if b.get("kind") == "VLC_HDR"]
    print("first bursts:", [(b.get("kind"), b.get("level_dbfs"), b.get("fec_ok")) for b in over[:5]])
    assert len(headers) == 3, f"the over starts {[b.get('kind') for b in over[:3]]}, not three voice LC headers"
    assert all(b.get("fec_ok") is not False for b in headers), "a voice LC header failed its FEC"
    levels = [b["level_dbfs"] for b in over if b.get("level_dbfs") is not None]
    if len(levels) < 10:
        warnings.warn("the bench gave no burst levels: the level checks are not judged")
        return
    med = sorted(levels)[len(levels) // 2]
    print(f"burst level median {med:.1f} dBFS, min {min(levels):.1f}, max {max(levels):.1f}, headers "
          f"{[b['level_dbfs'] for b in headers]}")
    for b in headers:
        assert abs(b["level_dbfs"] - med) <= PERMIT_LEVEL_DB, \
            f"a header at {b['level_dbfs']:.1f} dBFS, the over's median {med:.1f}"
    assert min(levels) >= med - 2.0, f"a burst at {min(levels):.1f} dBFS, 2 dB or more under the median {med:.1f}"


BEACON_PHASE_S = 6.0     # the bench repeater's beacon (its answer) this long after it started
WAKE_ANSWER_S = 0.6      # ... which is this long after the radio's key-up: inside its first 600 ms listen window


def _wait_line(p, text, timeout):
    """When (time.monotonic()) a background bench job on a shared bench (SdrBench._daemon_bg) printed a line containing
    text; waits for it."""
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        for line, at in zip(list(getattr(p, "lines", [])), list(getattr(p, "stamps", []))):
            if text in line:
                return at
        time.sleep(0.05)
    raise AssertionError(f"the bench job never printed {text!r}: {''.join(getattr(p, 'lines', []))[-600:]}")


def _repeated_slots(outbound):
    """Which outbound slot the repeater repeated voice on, from the outbound capture alone: idle and data bursts carry
    their slot in the CACH (TC), and a repeated voice burst falls in the same 60 ms frame position as the slot's other
    bursts. The repeater puts an inbound TSx call on outbound TSx, so this is the slot the radio sent on. Returns
    ({1: n, 2: n} voice bursts, the share of labeled bursts within 5 ms of the slot grid), or None without at least 4
    labeled bursts."""
    import math
    starts = [b["t_ms"] / 1e3 - (0.030 if b.get("cach_ts") == 2 else 0.0) for b in outbound
              if b.get("family") == "bs" and not b.get("voice") and b.get("cach_ts") in (1, 2)]
    if len(starts) < 4:
        return None
    ang = [2 * math.pi * (t % 0.060) / 0.060 for t in starts]
    epoch = (math.atan2(sum(map(math.sin, ang)), sum(map(math.cos, ang))) % (2 * math.pi)) / (2 * math.pi) * 0.060
    agree = sum(abs(((t - epoch + 0.030) % 0.060) - 0.030) < 0.005 for t in starts) / len(starts)
    pos = [((b["t_ms"] / 1e3 - epoch) % 0.060) * 1e3 for b in outbound if b.get("voice")]
    return dict(collections.Counter(2 if 15.0 <= p < 45.0 else 1 for p in pos)), round(agree, 3)


@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("split_duplex", optional=True)
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.codeplug_write
def test_dmr_tx_split_repeater(radio, sdr_bench, pytestconfig):
    split = pytestconfig.getoption("--split-tx-mhz")
    if not split:
        skip("opt_in", "give the split channel's TX frequency: --split-tx-mhz MHz (one you may transmit on)")
    import cps_client
    freq, cc, _, d = _dmr_tx_setup(radio, pytestconfig, channel=True)     # the split is a stored channel's
    if abs(split - freq) < 0.0125:
        skip("opt_in", "--split-tx-mhz must differ from --dmr-freq")
    if radio.view().get("set.tx_inhibit") == "1":
        skip("state", "the radio's TX inhibit is on (set.tx_inhibit=1)")
    own, ts = int(d["dmr.own_id"]), int(d["dmr.ts"])
    number = int(radio.core()["channel_number"])
    tx_hz = round(split * 1e6)
    samples = []        # (s since key-up, dmr.phase, dmr.repeater_up, dmr.tx_error) while PTT is held
    with radio.hil_edit(lambda img: cps_client.set_channel_tx(img, number, tx_hz)):
        v = radio.wait_for(lambda x: x.get("tx_hz") == str(tx_hz), timeout=5, what="the channel's TX frequency")
        assert v.get("rx_hz") == str(round(freq * 1e6)), v.get("rx_hz")
        def one_call():
            nonlocal samples
            samples = []
            _, before = radio.counters()
            rdir = sdr_bench.run_dir("hil_dmr_split")
            with sdr_bench.lease():
                # The repeater answers the radio's wake-up: it keys its outbound (one long beacon) WAKE_ANSWER_S after
                # the key-up, inside the radio's first listen window (see the docstring for why not on the BS_Dwn_Act)
                # The watches first, so the beacon isn't on already at the check below
                cap = sdr_bench.dmr_watch_start(rdir, split, 22, cc)     # the radio's side: what it sent, where
                cap_out = sdr_bench.dmr_watch_start(rdir, freq, 22, cc, name="cap1")   # the repeater's: slot timing
                rpt = sdr_bench.repeater_start(split, freq, cc, seconds=30,
                                               extra=f"--beacon 60 --beacon-len 16 --beacon-phase {BEACON_PHASE_S}")
                at = _wait_line(rpt, "beacon every", 20)       # the beacon timer starts as this is logged
                late = time.monotonic() - at
                assert late < BEACON_PHASE_S - WAKE_ANSWER_S - 1.0, f"the repeater's start line came {late:.1f} s late"
                assert radio.view(["dmr"]).get("dmr.repeater_up") == "0", \
                    f"the repeater is up before its beacon ({late:.1f} s after its start line)"
                time.sleep(max(0.0, at + BEACON_PHASE_S - WAKE_ANSWER_S - time.monotonic()))
                ints0 = [x for x in radio.link.diag()[1] if x.startswith("ts ")]
                radio.link.ptt(True, 6000)
                t0 = time.monotonic()
                try:
                    while time.monotonic() - t0 < 5.0:
                        x = radio.view(["dmr"])
                        samples.append((round(time.monotonic() - t0, 2), x.get("dmr.phase"), x.get("dmr.repeater_up"),
                                        x.get("dmr.tx_error")))
                        time.sleep(0.15)
                finally:
                    radio.link.ptt(False)
                radio.wait_for(lambda x: x.get("state") != "tx", timeout=5, what="TX ended")
                events = sdr_bench.repeater_result(rpt, timeout=60)
                sdr = sdr_bench.dmr_watch_result(cap)
                out = sdr_bench.dmr_watch_result(cap_out)
                _, after = radio.counters()
                # HR_C7000: the slot choice, and the timeslot interrupt counts after and before
                txb = [x for x in radio.link.diag()[1] if x.startswith(("txb ", "txh ", "ts "))] + ints0
                bursts = sdr.get("bursts", [])
                kinds = collections.Counter(f"{b.get('family')}:{b.get('kind')}" for b in bursts)
                headers = [b for b in bursts if b.get("kind") == "VLC_HDR" and (b.get("lc") or {}).get("src") == own]
                voice = [b for b in bursts if str(b.get("kind", "")).startswith("VOICE_")]
                rx = [e["rx"] for e in events if "rx" in e]
                # The repeater's input hears the radio once keyed (only its idle wake-up receiver doesn't, see above)
                rpt_headers = [r for r in rx if r.get("dt") == 1 and r.get("src") == own]
                rpt_voice = [r for r in rx if "voice" in r and r.get("slot") == ts]
                tx_calls = after.get("call.tx_calls", 0) - before.get("call.tx_calls", 0)
                denied = after.get("call.tx_denied", 0) - before.get("call.tx_denied", 0)
                talking = [x for x in samples if x[1] == "tx_voice"]
                wakes = [b for b in bursts if b.get("kind") == "CSBK"]
                slots = _repeated_slots(out.get("bursts", []))
                heard = [x[2] for x in talking]
                print(f"while talking dmr.repeater_up was 1 in {heard.count('1')} of {len(heard)} samples (not judged)")
                print(f"radio while keyed: {samples}")
                if txb:
                    print(f"radio TX slot choice: {txb}")
                if slots:
                    print(f"voice the repeater repeated, by outbound slot: {slots[0]} ({slots[1]:.1%} of the labeled "
                          f"bursts on the slot grid)")
                else:
                    print(f"no slot labels in the outbound capture on {freq} MHz ({len(out.get('bursts', []))} bursts)")
                print(f"radio: call.tx_calls +{tx_calls}, call.tx_denied +{denied}; SDR on {split} MHz (the radio's TX): "
                      f"{dict(kinds)}; captures: {sdr_bench.run_path(rdir)}")
                print(f"bench repeater: keyed {[e['key'] for e in events if 'key' in e]}, heard {len(rx)} bursts on its "
                      f"input: {len(rpt_headers)} voice LC headers from us, {len(rpt_voice)} voice bursts on TS{ts}; "
                      f"per slot {next((e['summary'] for e in events if 'summary' in e), None)}")
            assert wakes, f"no BS_Dwn_Act CSBK from the radio on {split} MHz (the wake-up path wasn't taken)"
            assert talking, f"the radio never reached tx_voice (tx_error {sorted({x[3] for x in samples})}: deaf to the " \
                            f"repeater's answer?)"
            assert not any(x[3] == "no_repeater" for x in samples), "tx_error no_repeater: the radio didn't hear the repeater"
            assert denied == 0 and tx_calls == 1, f"call.tx_calls +{tx_calls}, call.tx_denied +{denied}"
            # Either receiver will do: the SDR's capture can clip with the repeater keyed next to it
            assert headers or rpt_headers, f"neither the SDR nor the repeater heard a voice LC header from us on {split} MHz"
            n = max(len(voice), len(rpt_voice))
            assert n >= 30, f"only {n} voice bursts from us on {split} MHz (4 s is about 66)"
            # The slot: the repeater's input labels what it heard, its outbound shows what it repeated (either can miss it)
            by_rpt = collections.Counter(r.get("slot") for r in rx if "voice" in r)
            # The outbound counts only with a clean slot grid fit: at 21% of the labeled bursts on it, the capture put
            # a TS1 call on TS2 while the repeater's input had all 78 bursts on TS1 (DM-1801 Pro, SDR bench, 2026-10-18)
            by_out = slots[0] if slots and sum(slots[0].values()) >= 10 and slots[1] >= 0.9 else {}
            # Voice off the repeater's slot grid is neither labeled nor repeated: one of them must have the call
            assert by_out or sum(by_rpt.values()) >= 10, \
                f"the repeater neither heard nor repeated our voice (input {dict(by_rpt)}, outbound {slots[0] if slots else {}})"
            for name, got in (("the repeater's input", by_rpt), ("the repeated outbound", by_out)):
                if sum(got.values()) >= 10:
                    assert got.get(ts, 0) >= 0.9 * sum(got.values()), \
                        f"the radio's voice is not on TS{ts}: {name} has {dict(got)}"

        calls = pytestconfig.getoption("--split-calls")
        failed = []
        for k in range(calls):
            try:
                one_call()
                print(f"split call {k + 1} of {calls}: ok")
            except AssertionError as e:
                failed.append(str(e).split(chr(10))[0][:200])
                print(f"split call {k + 1} of {calls}: {failed[-1]}")
            if k + 1 < calls:
                time.sleep(8)      # the radio is back to idle and the bench jobs are over
        assert not failed, f"{len(failed)} of {calls} calls failed: {failed}"

@pytest.mark.feature("dmr_privacy")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_or_modem
def test_dmr_privacy_tx(radio, sdr_bench, pytestconfig):
    if "DMR_PRIVACY" not in radio.features():
        skip("not_built", "built without CONFIG_DMR_PRIVACY")
    freq, cc, _, d = _dmr_tx_setup(radio, pytestconfig)
    if d.get("dmr.privacy") == "1":
        skip("state", "a privacy key is set already: not overwriting it")
    own = int(d["dmr.own_id"])
    clear_sdr, clear_heard = _over(radio, sdr_bench, freq, cc, 3.0, "hil_dmr_clear")
    with radio.debuglink_privacy():
        radio.link.dmr_privacy("moto", 1)
        radio.wait_for(lambda x: x.get("dmr.privacy") == "1", sections=("dmr",), what="privacy key loaded")
        sdr, heard = _over(radio, sdr_bench, freq, cc, 3.0, "hil_dmr_privacy")
    radio.wait_for(lambda x: x.get("dmr.privacy") == "0", sections=("dmr",), what="privacy off")
    # Voice LC headers and terminators from us (the SDR's and the bench modem's), embedded call LCs (the SDR's)
    lcs = [b["lc"] for b in sdr.get("bursts", []) if (b.get("lc") or {}).get("so") is not None
           and b["lc"].get("src") == own]
    lcs += [{"so": r["so"], "src": r.get("src")} for r in heard if r.get("so") is not None and r.get("src") == own]
    emb = [b["lc"] for b in sdr.get("bursts", []) if (b.get("lc") or {}).get("emb_flco") in (0, 3)
           and b["lc"].get("src") == own]
    emb += [r["emb_lc"] for r in heard if isinstance(r.get("emb_lc"), dict)    # a burst's (a call's is a count)
            and r["emb_lc"].get("flco") in (0, 3) and r["emb_lc"].get("src") == own]
    clear_lcs = [b["lc"] for b in clear_sdr.get("bursts", []) if (b.get("lc") or {}).get("so") is not None
                 and b["lc"].get("src") == own]
    print(f"privacy over: {len(lcs)} header / terminator LCs, service options {sorted({x['so'] for x in lcs})}; "
          f"{len(emb)} embedded LCs, FIDs {sorted({x.get('fid') for x in emb})}; clear over: service options "
          f"{sorted({x['so'] for x in clear_lcs})}")
    for name, recs in (("clear", clear_heard), ("privacy", heard)):
        for k in [r for r in recs if "call" in r]:
            print(f"{name} over, bench modem: {k.get('ambe_frames')} AMBE frames, "
                  f"{k.get('ambe_silence_frames')} silence, crc32 {k.get('ambe_crc32')}")
    assert lcs, "no voice LC header or terminator from us decoded by the SDR or the bench modem"
    assert all(x["so"] & 0x40 for x in lcs), f"an LC without the privacy service option: {lcs}"
    assert not any(x["so"] & 0x40 for x in clear_lcs), f"the clear over carries the privacy option: {clear_lcs}"
    assert emb, "no embedded call LC from us decoded"
    assert all(x.get("fid") == 0x10 for x in emb), f"an embedded LC without FID 0x10: {emb}"


# The vocoder's encode options (VOCODER_OPT_*: 0x1 noise reduction, 0x2 tone frames, 0x4 AGC) and the flags word the
# AMBE+2 hosts pass the codec for each (docs/spec/codec-md380.md "Encode flags")
ENC_CASES = ((0x3, 0x1840),     # the default: Mic noise reduction on
             (0x0, 0x800),      # no options: what the hosts sent before encode options existed
             (0x2, 0x1800),     # Mic noise reduction off
             (0x7, 0x3840))     # Mic AGC on


def ambe_param_stats(amb):
    """What a DSD .amb file (a bench_tx listen job, --ambe-out: ".amb", then per frame one error byte and the 49 parameter
    bits in 7 bytes) says about the frames: count, distinct parameter sets, repeats of the previous frame, and the
    mean number of parameter bits that change from one frame to the next. Reported only: the frames depend on the
    room."""
    frames = [amb[i + 1:i + 8] for i in range(4, len(amb) - 7, 8)]
    if not frames:
        return {"frames": 0}
    flips = [bin(int.from_bytes(a, "big") ^ int.from_bytes(b, "big")).count("1") for a, b in zip(frames, frames[1:])]
    return {"frames": len(frames), "distinct": len(set(frames)), "repeats": flips.count(0),
            "bits_changed": round(sum(flips) / max(1, len(flips)), 1)}


@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.parametrize("opts,word", ENC_CASES, ids=[f"{w:#x}" for _, w in ENC_CASES])
def test_dmr_tx_encode_options(radio, sdr_bench, pytestconfig, opts, word):
    """One 3 s over per encode option set, given over the debug link (SETTING 31, RAM only; dmr-voice.md 6): the
    options in force (voice.enc_options) are the ones set, the over passes test_dmr_tx_off_air's checks (valid call,
    header and terminator, whole superframes, AMBE FEC corrections), and on a board that reports its codec word,
    voice.enc_flags after the over is the word for those options. The options in force before (the Mic noise
    reduction and Mic AGC settings') are put back afterwards. Prints ambe_param_stats() of what the bench modem heard
    (the room's noise, nobody talking) to compare the settings by hand; nothing is asserted on it."""
    freq, cc, _, d = _dmr_tx_setup(radio, pytestconfig)
    if d.get("dmr.codec") != "1":
        skip("not_built", "no vocoder merged in this firmware (dmr.codec=0)")
    v = radio.view(["dmr"])
    if "voice.enc_supported" not in v:
        skip("not_built", "firmware without the voice.enc_* view keys")
    if int(v["voice.enc_supported"], 0) & opts != opts:
        skip("no_hw", f"this board's vocoder doesn't take options {opts:#x} (voice.enc_supported "
                    f"{v['voice.enc_supported']})")
    prev = int(v["voice.enc_options"], 0)
    own, target, private = int(d["dmr.own_id"]), int(d["dmr.target_id"]), d.get("dmr.target_private") == "1"
    try:
        radio.link.setting("enc_options", opts)
    except DebugLinkError as e:
        skip("not_built", f"firmware without the enc_options setting (SETTING 31): {e}")
    try:
        got = int(radio.view(["dmr"])["voice.enc_options"], 0)
        assert got == opts, f"options in force {got:#x} after SETTING 31 {opts:#x}"
        sdr_bench.need_dmr_waveform(freq)
        rdir = sdr_bench.run_dir(f"hil_dmr_enc_{word:x}")
        floor_db = _sound_carrier(radio, sdr_bench, rdir, freq, cc)
        radio.reset_counters()
        _, before = radio.counters()
        with sdr_bench.lease():
            watch = sdr_bench.dmr_watch_start(rdir, freq, PTT_S + 8, cc, waveform=True, floor_db=floor_db)
            lis = sdr_bench.listen_start(freq, cc, seconds=PTT_S + 6, ambe_out=f"{rdir}/heard")
            radio.ptt_for(PTT_S)
            radio.wait_for(lambda x: x.get("state") != "tx", timeout=3, what="TX ended")
            heard = sdr_bench.listen_result(lis)
            sdr_bench.dmr_watch_wait(watch)
        sdr = sdr_bench.dmr_watch_result(watch)
        _, after = radio.counters()
        flags = radio.view(["dmr"]).get("voice.enc_flags")
    finally:
        radio.link.setting("enc_options", prev)
    assert int(radio.view(["dmr"])["voice.enc_options"], 0) == prev, "the options in force weren't put back"
    c = _tx_checks(sdr, heard, own, target, private, cc, before, after, d.get("dmr.tx_alias", ""), pytestconfig,
                   _limits(radio))
    if flags is not None:
        c.add(f"codec flags word {word:#x}", int(flags, 0) == word, flags)
    for k in [r for r in heard if "call" in r][:1]:
        amb = next((f for f in k.get("files", []) if f.endswith(".amb")), None)
        stats = {}
        if amb:       # the board sent the file back into the run directory
            local = os.path.join(rdir, os.path.basename(amb))
            if os.path.exists(local):
                with open(local, "rb") as fh:
                    stats = ambe_param_stats(fh.read())
        print(f"encode options {opts:#x} (flags {flags}): {k.get('ambe_frames')} frames heard, "
              f"{k.get('ambe_silence_frames')} silence, parameters {stats}")
    _report(c, sdr_bench, rdir)
