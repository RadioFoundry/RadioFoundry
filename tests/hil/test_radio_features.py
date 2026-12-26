# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The everyday radio features (docs/spec/radio-features.md): scan, beeps, battery, settings, and the FM transmit
extras. Radio-only tests never transmit; the radio_tx ones key the radio on its FM VFO at its lowest power (opt-in
--allow-rf); the rf one uses the SDR bench's transmitter (--allow-rf --allow-service-stop).

Everything is read from the view's `features` section (debuglink.md 3.7) and driven by the radio feature operations
(RADIO ops 20-24, debuglink.md 3.8). Settings changed through the SETTING op live in RAM only; each test puts back
the values it changed.

Pass criteria:
- test_features_section: every key present; battery one of ok / low / critical, battery_pct 0-100, battery_mv 5000
  to 9000 (a 2S Li-ion pack; 0 only when the board has no ADC), or none with both 0 on a board without a battery (a
  mobile); power_off 0.
- test_settings_round_trip: SETTING scan_hold_s 7 (8 if it was 7) shows in set.scan_hold_s within 1 s, and the old
  value again within 1 s after it is put back.
- test_beep_counts: a BEEP error request counts in beep.played or beep.no_stream (one of them, by 1); when played,
  beep.blocks grows within 1 s (the audio stream ran: on FM this shows whether the I2S clock runs; not on a radio
  whose beeps are its own tones, beep.tone 1) and beep.busy falls back to 0 within 2 s.
- test_beep_fm_fifo: on the FM VFO, a board whose chip plays no I2S PCM in FM receive (audio.fifo_fm=1, the prompt
  FIFO, gotchas.md 1.14) gets a BEEP error (400 Hz for 150 ms: 38 chunks of 32 samples) through the FIFO:
  audio.fifo_chunks grows by at least 38 (the whole tone) and at most 120 (tone, lead-in and hold) once the beep
  finished, audio.fifo_gaps by at most 2 and audio.fifo_full not at all. Other boards skip.
- test_vibrate_counts: (CONFIG_VIBRATE builds) a VIBRATE emergency request: on a radio with a motor (vibe.motor=1)
  vibe.played grows by 1 within 1 s and vibe.busy falls back to 0 within 3 s; without one vibe.played stays put.
- test_volume_op: RADIO op 30 (the speaker volume). volume.src none (no software volume): the op answers
  unavailable (and volume.knob, where the radio reads its knob, is 0..100). knob: step 3 gives volume.src=override,
  volume.override=3 and volume.sent=19 (round(3 * 100 / volume.max)) within 1 s, then "knob" gives volume.src=knob and
  override -1. soft: step 3 gives volume.step=3 and
  volume.sent=19, and the old step is put back (the op stores it like the UI).
- test_zone_scan_cancel: (zone of 2+ channels) scan=zone within 1 s; at least 2 different zone positions within 4 s
  unless the scan stopped on a busy channel (scan_phase probe / hold / resume); CANCEL: scan=off and back on the
  starting position within 1 s.
- test_zone_scan_nuisance: (zone of 3+ channels) NUISANCE while scanning: scan_skipped=1 within 1 s; STOP: scan=off,
  scan_skipped=0.
- test_vfo_scan: (FM VFO) SCAN_VFO over the VFO frequency + 0..10 steps: rx_hz takes 3+ values, all inside the range,
  within 4 s; CANCEL: the starting frequency again.
- test_dual_watch: (zone of 2+ channels) dual watch with the next position: dual.a / dual.b are the two, dual.sel=a;
  zone_pos alternates between exactly the two positions and dual.at between a and b, or, with dual.both=1 (a second
  receiver has B), stays on A; CANCEL: back to the start.
- test_dual_watch_debug_link: (zone of 3+ channels, a build with dual.stops) dual watch with the next position; SCAN
  select b: dual.sel=b within 1 s; ZONE_POS +2: the watch again within 3 s with dual.b the new position, dual.a
  unchanged, dual.sel=b; SCAN stop: scan=off within 1 s, still off 2 s later (the UI didn't start it again), and
  zone_pos the new B.
- test_dual_watch_zone_keys: (zone of 2+ channels, 2+ zones, a build with ui.ab_key) dual watch; with ui.ab_key=1 Right
  puts dual.a on another zone and Left back on its own, dual.sel and dual.b unchanged; with ui.ab_key=0 Right selects B.
- test_dual_watch_second_receiver_bench (rf, a radio with dual.receivers=2, a bench that sends FM): dual watch of the
  two VFOs, B on --fm-mhz and A 25 kHz above, both FM; while the bench sends FM on B the second receiver shows
  rx2.active=1 and rx2.heard=1 (its audio on the speaker) and dual.at stays a; after it, rx2.active=0.
- test_dual_watch_second_receiver_dmr_bench (rf, a radio with dual.receivers=2, bench modem): dual watch with another
  channel of the DMR test channel's zone selected (A) and the DMR test channel as B, twice: A as in the codeplug, then
  A made a DMR channel (a temporary change). Before the call rx2.tuned=1; where the second receiver only senses B
  (rx2.sense=1), the bench's group call on B is decoded with the main receiver on B: dual.at=b with dmr.state=rx;
  within 6 s of the call's end dual.at=a again. Positions stay the two.
- test_tx_inhibit (radio_tx): set.tx_inhibit=1, PTT: tx_deny=inhibit, the state never shows tx; input.ptt_downs
  counts the press and the debug log has "input: PTT down (host".
- test_tx_limit (radio_tx): the test TX limit (RADIO op 35) set to block, then to a list without the VFO's
  frequency: each time PTT is refused (the state never shows tx, tx_deny=inhibit), txlim.refused grows by 1 and
  txlim.last_hz is the VFO's tx_hz. The harness's own limit is put back.
- test_tot_warning (radio_tx): tot_s 6, tot_warn_s 3: tot_warning=1 between 2.5 and 4.5 s after key-up, then
  tx_deny=timeout and the state leaves tx between 5.4 and 7.5 s.
- test_dmr_timeout_setting (radio_tx): change the radio time-out to 3 s on a simplex DMR channel that inherits
  it. Without reselecting, the next call must end with tx_deny=timeout.
- test_roger_beep (radio_tx): roger_beep 1, 1.5 s over: roger=1 is seen after PTT release while still transmitting,
  then the state returns to rx within 1 s.
- test_tone_burst (radio_tx): TONE_BURST 1: state tx and tone_burst=1 within 1 s; TONE_BURST 0: rx within 1 s.
- test_tone_burst_time_limit (radio_tx): TONE_BURST 1 with a 1.5 s limit and no 0: once the link answers, the state
  has left tx and the over (tx_elapsed_ms) lasted 1.0-2.5 s.
- test_scan_stops_on_dmr_call (rf): the zone holding the DMR test channel scans while the bench sends a 20 superframe
  group call there: the scan holds on that channel (scan_phase hold, rx_hz the test frequency) while the call runs.
- test_vfo_scan_stops_on_signal (rf): the FM VFO scans the DMR test frequency +- 5 steps while the bench sends a 20
  superframe call there: the scan holds (scan_phase hold) with rx_hz the test frequency.
- test_dual_watch_stops_on_call (rf): dual watch between another channel of the zone and the DMR test channel,
  started on the other one: while the bench calls, the scan holds on the test channel's position.
- test_dual_watch_busy_needs_a_call (rf, radio_tx, a radio with one receiver): dual watch of the FM VFO, selected, on
  --fm-mhz at the lowest power and the duplex DMR channel receiving --outbound-mhz (its simplex one made duplex on
  --split-tx-mhz with --allow-codeplug-write, restored after), while the bench sends a repeater's idle outbound there.
  After each of three 1 s overs on the VFO, dual.busy stays 0 through the 1 s wait (radio-features.md 2.1), and over 4 s
  of watching core.rssi_dbm never jumps 15 dB or more between reads (an empty channel's own reading moves by 5-6 dB).
- test_dual_watch_busy_for_a_call (rf, radio_tx, a radio with one receiver): the same pair. Six times per slot, the
  bench sends the outbound with a group call on the channel's timeslot, then on the other one, starting during a 1 s
  over on the VFO and going on through the wait: dual.busy is set in at least half the waits for the channel's slot (a
  look can miss a call in progress) and in none for the other.
- test_vox_quiet (radio_tx): VOX all, level 5 (the default), tail 500 ms, TOT 5 s as a guard, on the FM VFO at the
  lowest power, nobody talking at the bench: vox_on=1 and the radio does not key (vox_keyed 0, state never tx) in 5 s.
  Then a TOT warning beep (1000 Hz) plays in the speaker: whether it keys VOX through the air is printed (not
  judged; received audio and MONITOR are excluded by design, beeps are not). A voice-triggered key-up needs sound at
  the microphone, which the bench can't make.
- test_mic_level (radio only, never keys): VOX off, on the FM VFO. vox.level (the mic_level hook, read by the view)
  stays within 0-100 over 2 s of reads; min and max are printed (a quiet room: low; talk at the radio to see it rise).
  Where the board has the HR_C7000 mic meter (diagnostics line "mic lvl"), the meter runs ("on") and counts at least
  30 PCM halves in 0.5 s (100 a second nominal), which shows the mic PCM flows in FM receive. Then a beep plays in the
  speaker and the level is printed (acoustic coupling, not judged). On radios whose debug link is the programming
  cable in the speaker/mic jack (DM-1801 Pro, DM-32UV) the cable cuts the microphone, so the level stays at the
  noise floor during the test: it checks the path, not the sound.
- test_battery_save (radio only), skipped where the radio can't switch its receiver off (rx_save.hw=0): rx_save 1 (200 ms asleep, 100 ms listening), rx_save_idle_s 3, the FM VFO on the
  DMR test frequency (quiet): rx_sleeping=1 within 3 + 3 s, and it alternates (asleep and awake both seen within 2 s);
  MONITOR on wakes it (rx_sleeping=0 within 0.5 s and stays 0 for 2 s); the settings are put back.
- test_battery_save_wakes_for_signal (rf): the same, asleep, then the bench sends a 20 superframe call on that
  frequency: the receiver was asleep before, opens (state rx) within 4 s of the bench tool's start (it keys about 2 s
  in), stays open at least 3 s of the 6 s call, and rx_sleeping stays 0 while open.
"""
import contextlib
import os
import re
import threading
import time

import pytest

from rfoundry_hil import duplex_channel, need_radio_tx, skip, speech_file
from rfoundry_debug import DebugLinkError, as_int
from hil_config import rig

FEATURE_KEYS = ("scan.built", "scan", "scan_phase", "scan_skipped", "tot_warning", "tone_burst", "roger", "vox_keyed",
                "vox.mic", "vox.level", "rx_sleeping", "battery", "battery_pct", "battery_mv", "power_off", "beep.built", "set.tot_s",
                "set.tot_warn_s", "set.bcl", "set.roger_beep", "set.tx_inhibit", "set.scan_resume", "set.scan_hold_s",
                "set.scan_delay_ms", "set.scan_dwell_ms", "set.scan_priority", "set.beep_level", "set.key_beep",
                "set.vox", "set.vox_level", "set.vox_tail_ms", "set.rx_save", "set.rx_save_idle_s",
                "set.battery_off_s")
# view value -> SETTING value, for putting settings back
WORDS = {"set.bcl": {"off": 0, "carrier": 1, "wrong_tone": 2}, "set.scan_resume": {"time": 0, "carrier": 1, "stop": 2},
         "set.vox": {"off": 0, "channel": 1, "all": 2}}


def features(radio):
    return radio.link.view(["features", "radio_set"])


def wait_features(radio, pred, timeout=3.0, what="features"):
    return radio.wait_for(pred, timeout, sections=("features", "radio_set"), what=what)


def wait_ui_dual(radio):
    """Wait for the UI to run the dual watch the debug link started (ui.dual); a build before that key: wait it out."""
    if "ui.dual" not in radio.link.view(["link"]):
        time.sleep(1.0)
        return
    radio.wait_for(lambda v: v.get("ui.dual") == "1", 2.0, sections=("link",), what="the UI to take over the watch")


@contextlib.contextmanager
def settings(radio, **values):
    """Set radio settings (RAM) for the block, then put the old values back."""
    before = features(radio)
    old = {}
    for name, value in values.items():
        v = before[f"set.{name}"]
        old[name] = WORDS.get(f"set.{name}", {}).get(v, None)
        if old[name] is None:
            old[name] = int(v)
        radio.link.setting(name, value)
        time.sleep(0.06)        # the radio request rate limit
    try:
        yield
    finally:
        for name, value in old.items():
            radio.link.setting(name, value)
            time.sleep(0.06)


def need_scan(radio):
    if as_int(features(radio).get("scan.built"), 0) != 1:
        skip("not_built", "built without CONFIG_SCAN")


def on_channel(radio, minimum):
    radio.go_home()
    if radio.screen() == "hotspot":
        skip("state", "the radio is in hotspot mode")
    radio.leave_vfo()
    size = as_int(radio.core().get("zone_size"), 0)
    if size < minimum:
        skip("state", f"the current zone has {size} channels, the test needs {minimum}")
    return size


def scan_off(radio):
    radio.link.scan("cancel")
    wait_features(radio, lambda v: v.get("scan") == "off", what="scan off")


def collect(radio, key, seconds, sections=("core",)):
    """Values of a view key seen in `seconds`, and the last view of the features section."""
    seen, end = [], time.monotonic() + seconds
    while time.monotonic() < end:
        v = radio.link.view(list(sections))
        if not seen or seen[-1] != v.get(key):
            seen.append(v.get(key))
        time.sleep(0.03)
    return seen, features(radio)


# ── radio only ────────────────────────────────────────────────────────────

@pytest.mark.feature("radio_controls")
def test_features_section(radio):
    f = features(radio)
    # a radio that measures its supply has supply_mv in place of battery_pct and battery_mv (debuglink.md 3.7)
    keys = [k for k in FEATURE_KEYS if "supply_mv" not in f or k not in ("battery_pct", "battery_mv")]
    missing = [k for k in keys if k not in f]
    assert not missing, f"missing keys in the features section: {missing}"
    if "supply_mv" in f:
        assert f["battery"] == "none" and as_int(f["supply_mv"], -1) >= 0, f
    elif f["battery"] == "none":    # a board without a battery (a mobile): percent and millivolts 0 (debuglink.md)
        assert f["battery_pct"] == "0" and f["battery_mv"] == "0", f
    else:
        assert f["battery"] in ("ok", "low", "critical"), f
        assert 0 <= as_int(f["battery_pct"], -1) <= 100, f
        mv = as_int(f["battery_mv"], -1)
        assert mv == 0 or 5000 <= mv <= 9000, f"battery_mv {mv}"
    assert f["power_off"] == "0", f
    shown = ("battery", "battery_pct", "battery_mv", "supply_mv", "beep.built", "scan.built")
    print({k: f[k] for k in shown if k in f})


@pytest.mark.feature("settings_store")
def test_settings_round_trip(radio):
    old = features(radio)["set.scan_hold_s"]
    new = 7 if old != "7" else 8
    with settings(radio, scan_hold_s=new):
        wait_features(radio, lambda v: v.get("set.scan_hold_s") == str(new), 1.0, f"set.scan_hold_s={new}")
    wait_features(radio, lambda v: v.get("set.scan_hold_s") == old, 1.0, "set.scan_hold_s put back")


@pytest.mark.feature("beep")
def test_beep_counts(radio):
    f0 = features(radio)
    if f0.get("beep.built") != "1":
        skip("not_built", "built without CONFIG_BEEP")
    if as_int(f0.get("set.beep_level"), 0) == 0:
        skip("state", "beep level 0")
    if as_int(f0.get("volume.sent"), -1) == 0:
        skip("state", "volume 0 (a knob turned down): the beep follows it and is dropped before it is counted")
    played0, none0, blocks0 = (as_int(f0.get(k), 0) for k in ("beep.played", "beep.no_stream", "beep.blocks"))
    radio.link.beep("error")
    f = wait_features(radio, lambda v: as_int(v.get("beep.played"), 0) + as_int(v.get("beep.no_stream"), 0)
                      > played0 + none0, 1.0, "the beep counted")
    played = as_int(f["beep.played"], 0) - played0
    no_stream = as_int(f["beep.no_stream"], 0) - none0
    print(f"mode {radio.core().get('mode')}: played +{played}, no_stream +{no_stream}")
    assert played + no_stream == 1, f
    if played and radio.view(["audio"]).get("beep.tone") == "1":
        # the radio's own tone hook plays it (hal_radio_t.beep_tone): no stream, no blocks to count
        wait_features(radio, lambda v: v.get("beep.busy") == "0", 2.0, "the beep finished")
    elif played:
        f = wait_features(radio, lambda v: as_int(v.get("beep.blocks"), 0) > blocks0, 1.0,
                          "audio blocks (the stream runs)")
        wait_features(radio, lambda v: v.get("beep.busy") == "0", 2.0, "the beep finished")
        print(f"blocks +{as_int(f['beep.blocks'], 0) - blocks0}")


FIFO_BEEP_CHUNKS = (38, 120)    # the error beep's tone is 38 chunks of 32 samples; its lead-in and hold add silence
FIFO_GAPS_MAX = 2


@pytest.mark.feature("beep")
def test_beep_fm_fifo(radio):
    f0 = features(radio)
    if f0.get("beep.built") != "1":
        skip("not_built", "built without CONFIG_BEEP")
    if as_int(f0.get("set.beep_level"), 0) == 0:
        skip("state", "beep level 0")
    if as_int(f0.get("volume.sent"), -1) == 0:
        skip("state", "volume 0 (a knob turned down): the beep follows it and is dropped before it is counted")
    with radio.vfo_session():
        a0 = radio.view(["audio"])
        if a0.get("audio.fifo_fm") != "1":
            skip("other_board", "this radio plays beeps in FM receive without the prompt FIFO")
        played0 = as_int(features(radio).get("beep.played"), 0)
        radio.link.beep("error")
        wait_features(radio, lambda v: as_int(v.get("beep.played"), 0) > played0, 1.0, "the beep counted")
        wait_features(radio, lambda v: v.get("beep.busy") == "0", 2.0, "the beep finished")
        time.sleep(0.3)                 # the route's hold, then the stream stops
        a1 = radio.view(["audio"])
    fifo = {k: as_int(a1.get(f"audio.fifo_{k}"), 0) - as_int(a0.get(f"audio.fifo_{k}"), 0)
            for k in ("chunks", "gaps", "full")}
    print(f"FM beep through the prompt FIFO: {fifo}")
    assert FIFO_BEEP_CHUNKS[0] <= fifo["chunks"] <= FIFO_BEEP_CHUNKS[1], f"FIFO chunks for a 150 ms beep: {fifo}"
    assert fifo["gaps"] <= FIFO_GAPS_MAX and fifo["full"] == 0, f"speaker FIFO: {fifo}"


@pytest.mark.feature("vibrate")
def test_vibrate_counts(radio):
    f0 = features(radio)
    if f0.get("vibe.built") != "1":
        skip("not_built", "built without CONFIG_VIBRATE")
    played0 = as_int(f0.get("vibe.played"), 0)
    radio.link.vibrate("emergency")
    if f0.get("vibe.motor") != "1":
        time.sleep(0.5)
        assert as_int(features(radio).get("vibe.played"), 0) == played0
        return
    f = wait_features(radio, lambda v: as_int(v.get("vibe.played"), 0) > played0, 1.0, "the vibration counted")
    assert as_int(f["vibe.played"], 0) == played0 + 1, f
    wait_features(radio, lambda v: v.get("vibe.busy") == "0", 3.0, "the pattern finished")


@pytest.mark.feature("talkaround")
def test_talkaround_key(radio):
    """Talkaround/Rev (radio-features.md 6.3): on a repeater channel of the current zone the key steps talkaround (TX on
    the RX frequency), reverse (the two swapped, FM only) and back; a channel change leaves it. Receive only: nothing
    keys"""
    if "split_ok" not in radio.core():
        skip("not_built", "firmware older than talkaround")
    size = on_channel(radio, 1)
    start = as_int(radio.core()["zone_pos"], 0)
    try:
        v = None
        for p in [start] + [p for p in range(size) if p != start]:
            radio.link.zone_pos(p)
            v = radio.wait_for(lambda c: as_int(c.get("zone_pos"), -1) == p, what=f"zone position {p}")
            if v.get("split_ok") == "1":
                break
        else:
            skip("state", "no repeater channel (TX other than RX) in the current zone")
        rx, tx = as_int(v["rx_hz"], 0), as_int(v["tx_hz"], 0)
        steps = (("1", rx, rx), ("2", tx, rx), ("0", rx, tx))
        if v.get("mode") == "dmr":
            steps = (steps[0], steps[2])    # no reverse on DMR
        for split, want_rx, want_tx in steps:
            radio.press("split")
            radio.wait_for(lambda c: c.get("split") == split and as_int(c.get("rx_hz"), 0) == want_rx and
                           as_int(c.get("tx_hz"), 0) == want_tx, what=f"split={split}")
        if size < 2:
            return    # no other channel to change to: the cycle above is the whole test
        radio.press("split")
        radio.wait_for(lambda c: c.get("split") == "1", what="talkaround again")
        q = (p + 1) % size
        radio.link.zone_pos(q)
        radio.wait_for(lambda c: as_int(c.get("zone_pos"), -1) == q, what=f"zone position {q}")
        radio.link.zone_pos(p)
        radio.wait_for(lambda c: c.get("split") == "0" and as_int(c.get("zone_pos"), -1) == p and
                       as_int(c.get("tx_hz"), 0) == tx, what="the channel's own frequencies after a channel change")
    finally:
        radio.link.zone_pos(start)


@pytest.mark.feature("radio_controls")
def test_volume_op(radio):
    f0 = features(radio)
    if "volume.src" not in f0:
        skip("not_built", "firmware without the volume view keys")
    src = f0["volume.src"]
    if src == "none":
        with pytest.raises(DebugLinkError) as e:
            radio.link.volume(3)
        assert e.value.status == 4, e.value
        if "volume.knob" in f0:  # a knob the radio reads but can't set the level for
            assert 0 <= as_int(f0["volume.knob"], -1) <= 100, f0
        return
    vmax = as_int(f0["volume.max"], 16)
    want = (3 * 100 + vmax // 2) // vmax
    if src == "knob":
        radio.link.volume(3)
        try:
            f = wait_features(radio, lambda v: v.get("volume.src") == "override", 1.0, "the override in force")
            assert f["volume.override"] == "3" and as_int(f["volume.sent"], -1) == want, f
        finally:
            radio.link.volume("knob")
        f = wait_features(radio, lambda v: v.get("volume.src") == "knob", 1.0, "the knob back")
        assert f["volume.override"] == "-1", f
    else:
        old = as_int(f0["volume.step"], 0)
        radio.link.volume(3)
        try:
            f = wait_features(radio, lambda v: v.get("volume.step") == "3", 1.0, "the step stored")
            assert as_int(f["volume.sent"], -1) == want, f
        finally:
            radio.link.volume(old)
        wait_features(radio, lambda v: v.get("volume.step") == str(old), 1.0, "the old step back")


@pytest.mark.feature("scan")
def test_zone_scan_cancel(radio):
    need_scan(radio)
    on_channel(radio, 2)
    start = radio.core()["zone_pos"]
    with settings(radio, scan_resume=1):
        radio.link.scan("zone")
        try:
            wait_features(radio, lambda v: v.get("scan") == "zone", 1.0, "scan=zone")
            seen, f = collect(radio, "zone_pos", 4.0)
            print("positions:", seen, "phase:", f.get("scan_phase"))
            assert len(set(seen)) >= 2 or f.get("scan_phase") in ("probe", "hold", "resume"), (seen, f)
        finally:
            scan_off(radio)
    radio.wait_for(lambda v: v.get("zone_pos") == start, 1.0, what="back on the starting channel")


@pytest.mark.feature("scan")
def test_zone_scan_nuisance(radio):
    need_scan(radio)
    on_channel(radio, 3)
    radio.link.scan("zone")
    try:
        wait_features(radio, lambda v: v.get("scan") == "zone", 1.0, "scan=zone")
        time.sleep(0.5)
        radio.link.scan("nuisance")
        wait_features(radio, lambda v: v.get("scan_skipped") == "1", 1.0, "scan_skipped=1")
        time.sleep(0.06)
        radio.link.scan("stop")
        f = wait_features(radio, lambda v: v.get("scan") == "off", 1.0, "scan off")
        assert f["scan_skipped"] == "0", f
    finally:
        scan_off(radio)


@pytest.mark.feature("scan")
@pytest.mark.needs_switch("VFO", "FM")
def test_vfo_scan(radio):
    need_scan(radio)
    if not {"VFO", "FM"} <= radio.features():
        skip("not_built", "built without the FM VFO")
    radio.go_home()
    with radio.vfo_session() as hz:
        step = as_int(radio.core().get("vfo_step_hz"), 12500) or 12500
        lo, hi = hz, hz + 10 * step
        radio.link.scan_vfo(lo, hi)
        try:
            wait_features(radio, lambda v: v.get("scan") == "vfo", 1.0, "scan=vfo")
            seen, f = collect(radio, "rx_hz", 4.0)
            vals = {int(x) for x in seen}
            print(f"{len(vals)} frequencies, phase {f.get('scan_phase')}")
            assert all(lo <= x <= hi for x in vals), (sorted(vals), lo, hi)
            assert len(vals) >= 3 or f.get("scan_phase") in ("probe", "hold", "resume"), (sorted(vals), f)
        finally:
            scan_off(radio)
        radio.wait_for(lambda v: v.get("rx_hz") == str(hz), 1.0, what="back on the starting frequency")


@pytest.mark.feature("scan")
@pytest.mark.feature("dual_watch")
def test_dual_watch(radio):
    need_scan(radio)
    size = on_channel(radio, 2)
    core = radio.core()
    a = as_int(core["zone_pos"], 0)
    b = (a + 1) % size
    zone = core.get("zone_index")
    radio.link.scan("dual", b)
    try:
        f = wait_features(radio, lambda v: v.get("scan") == "dual", 1.0, "scan=dual")
        if "dual.a" in f:       # the debug link's dual watch fields: the pair and the selected one (A)
            assert (f["dual.a"], f["dual.b"], f["dual.sel"]) == (f"{zone}:{a}", f"{zone}:{b}", "a"), f
        seen, f = collect(radio, "zone_pos", 3.0)
        print("positions:", seen, "phase:", f.get("scan_phase"), "both:", f.get("dual.both"))
        assert set(seen) <= {str(a), str(b)}, seen
        if f.get("dual.both") == "1":   # a second receiver has B: the main one stays on A (radio-features.md 2.2)
            assert set(seen) == {str(a)}, (seen, f)
        else:
            assert len(set(seen)) == 2 or f.get("scan_phase") in ("probe", "hold", "resume"), (seen, f)
        if "dual.at" in f:      # where the receiver is: A or B, never neither
            ats, _ = collect(radio, "dual.at", 2.0, sections=("features",))
            print("receiver on:", ats)
            assert set(ats) <= {"a", "b"}, ats
    finally:
        scan_off(radio)
    radio.wait_for(lambda v: v.get("zone_pos") == str(a), 1.0, what="back on the first channel")


@pytest.mark.feature("dual_watch", optional=True)    # a second receiver: most radios have one, and alternate
def test_dual_watch_both_receivers(radio):
    """A radio with a second receiver gives it the channel not selected (dual.both), and keeps it: the main receiver
    stays on the selected one instead of alternating (radio-features.md 2.1)."""
    need_scan(radio)
    if features(radio).get("dual.receivers") != "2":
        skip("no_hw", "one receiver: dual watch alternates")
    size = on_channel(radio, 2)
    a = as_int(radio.core()["zone_pos"], 0)
    radio.link.scan("dual", (a + 1) % size)
    try:
        wait_features(radio, lambda v: v.get("dual.both") == "1", 12.0, "the second receiver on the other channel (the core tries it every 10 s)")
        ats, f = collect(radio, "dual.at", 4.0, sections=("features",))   # past the core's 1.5 s tune deadline
        assert f.get("dual.both") == "1" and set(ats) == {"a"}, (ats, f)
    finally:
        scan_off(radio)
    radio.link.zone_pos(a)


@pytest.mark.feature("dual_watch")
def test_dual_watch_debug_link(radio):
    """The debug link during dual watch: select B, a position then changes B, and a scan stop is the user's (the UI
    doesn't start the watch again)."""
    need_scan(radio)
    size = on_channel(radio, 3)
    if "dual.stops" not in features(radio) or features(radio).get("dual.built") != "1":
        skip("not_built", "built without CONFIG_DUAL_WATCH, or a build before dual.stops")
    zone = radio.core().get("zone_index")
    a = as_int(radio.core()["zone_pos"], 0)
    b, c = (a + 1) % size, (a + 2) % size
    radio.link.scan("dual", b)
    try:
        wait_features(radio, lambda v: v.get("scan") == "dual", 1.0, "scan=dual")
        # The UI takes the watch over only 0.5 s after the last one stopped (the test before may have just stopped one).
        # A channel change before then ends the watch, with nobody to start it again
        wait_ui_dual(radio)
        radio.link.scan("select", 1)
        wait_features(radio, lambda v: v.get("dual.sel") == "b", 1.0, "B selected")
        radio.link.zone_pos(c)
        f = wait_features(radio, lambda v: v.get("scan") == "dual" and v.get("dual.b") == f"{zone}:{c}", 3.0,
                          "the watch again with the new B")
        assert (f["dual.a"], f["dual.sel"]) == (f"{zone}:{a}", "b"), f
        radio.link.scan("stop")
        wait_features(radio, lambda v: v.get("scan") == "off", 1.0, "scan off")
        time.sleep(2.0)     # the UI would have started it again by now
        f = features(radio)
        assert f.get("scan") == "off", f
        assert radio.core().get("zone_pos") == str(c), "the stop stays on the selected channel"
    finally:
        if features(radio).get("scan") != "off":
            scan_off(radio)
    radio.link.zone_pos(a)


@pytest.mark.feature("dual_watch")
def test_dual_watch_zone_keys(radio):
    """Left / Right in dual watch (issue #1434): with an A/B action in the key map they move the selected channel to
    the next / previous zone and the selection stays; without one they select B / A."""
    need_scan(radio)
    on_channel(radio, 2)
    f = features(radio)
    if f.get("dual.built") != "1" or "dual.stops" not in f:
        skip("not_built", "built without CONFIG_DUAL_WATCH, or a build before dual.stops")
    ab_key = radio.link.view(["link"]).get("ui.ab_key")
    if ab_key is None:
        skip("not_built", "a build before ui.ab_key")
    if as_int(radio.core().get("zone_count"), 0) < 2:
        skip("state", "the codeplug has one zone, the test needs 2")
    zone = radio.core().get("zone_index")
    a = as_int(radio.core()["zone_pos"], 0)
    radio.link.scan("dual", (a + 1) % as_int(radio.core()["zone_size"], 2))
    try:
        wait_features(radio, lambda v: v.get("scan") == "dual", 1.0, "scan=dual")
        wait_ui_dual(radio)
        f0 = features(radio)
        zone_of = lambda v: v["dual.a"].split(":")[0]
        radio.link.key("right")
        if ab_key == "1":
            # the zone step passes over zones with no channel; with none elsewhere A stays where it is
            deadline = time.monotonic() + 2.0
            while True:
                f1 = features(radio)
                if f1.get("dual.a", "").split(":")[0] not in ("", zone_of(f0)) or f1.get("dual.sel") == "b":
                    break
                if time.monotonic() > deadline:
                    skip("state", "no other zone has a channel")
                time.sleep(0.1)
            assert (f1["dual.sel"], f1["dual.b"]) == ("a", f0["dual.b"]), f1
            radio.link.key("left")
            f2 = wait_features(radio, lambda v: v.get("dual.a", "").split(":")[0] == zone_of(f0), 2.0,
                               "A back on its zone")
            assert (f2["dual.sel"], f2["dual.b"], f2["scan"]) == ("a", f0["dual.b"], "dual"), f2
        else:
            f1 = wait_features(radio, lambda v: v.get("dual.sel") == "b", 1.0, "B selected")
            assert (f1["dual.a"], f1["dual.b"]) == (f0["dual.a"], f0["dual.b"]), f1
    finally:
        if features(radio).get("scan") != "off":
            scan_off(radio)
        radio.link.zone(as_int(zone, 0))
        radio.link.zone_pos(a)

# ── the radio transmits (FM VFO, lowest power) ─────────────────────────────

@pytest.fixture
def fm_tx(radio, pytestconfig):
    if not {"VFO", "FM"} <= radio.features():
        skip("not_built", "built without the FM VFO")
    radio.go_home()
    if radio.screen() == "hotspot":
        skip("state", "the radio is in hotspot mode")
    with radio.vfo_session():
        radio.link.vfo_set(round(rig(pytestconfig, "fm-mhz") * 1e6))
        radio.wait_for(lambda v: v.get("mode") == "fm", what="FM VFO")
        radio.lowest_power()
        try:
            yield radio
        finally:
            radio.link.ptt(False)
            with contextlib.suppress(DebugLinkError):	# "unavailable" in a build without the FM TX tones
                radio.link.tone_burst(False)
            radio.wait_for(lambda v: v.get("state") != "tx", 3.0, what="TX ended")


@pytest.mark.feature("radio_controls")
@pytest.mark.radio_tx
@pytest.mark.needs_switch("VFO", "FM")
def test_tx_inhibit(fm_tx):
    with settings(fm_tx, tx_inhibit=1):
        fm_tx.link.log()            # empty the ring
        downs = int(fm_tx.link.view(["link"])["input.ptt_downs"])
        fm_tx.link.ptt(True)
        try:
            seen, _ = collect(fm_tx, "state", 1.0)
            v = fm_tx.core()
        finally:
            fm_tx.link.ptt(False)
        _, log = fm_tx.link.log()
        after = int(fm_tx.link.view(["link"])["input.ptt_downs"])
    assert "tx" not in seen, seen
    assert v.get("tx_deny") == "inhibit", v
    assert after == downs + 1, (downs, after)
    assert "input: PTT down (host" in log, log


@pytest.mark.feature("debuglink")
@pytest.mark.radio_tx
@pytest.mark.needs_switch("VFO", "FM")
def test_tx_limit(fm_tx):
    """PTT under the test TX limit: if the limit failed, the radio keys on the FM VFO at its lowest power."""
    core = fm_tx.core()
    if "txlim" not in core:
        skip("not_built", "firmware without the test TX limit")
    tx_hz = int(core["tx_hz"])
    try:
        for limit in ({"block": True}, {"mhz": [(tx_hz + 25000) / 1e6]}):
            fm_tx.link.tx_limit(**limit)
            refused = int(fm_tx.core()["txlim.refused"])
            fm_tx.link.ptt(True)
            try:
                seen, _ = collect(fm_tx, "state", 1.0)
                v = fm_tx.core()
            finally:
                fm_tx.link.ptt(False)
            # The next press must be a new one: the input task samples PTT, so a quick up-down could go unseen
            fm_tx.wait_for(lambda x: x.get("state") != "tx_denied", 2.0, what="PTT released")
            assert "tx" not in seen, (limit, seen)
            assert v.get("tx_deny") == "inhibit", (limit, v)
            assert int(v["txlim.refused"]) == refused + 1, (limit, v)
            assert int(v["txlim.last_hz"]) == tx_hz, (limit, v)
    finally:
        fm_tx.tx_gate(True)


@pytest.mark.feature("debuglink", optional=True)     # only radios whose board gives hal_radio_t.tx_drive
def test_tx_drive_op(radio):
    """The PA drive override (RADIO op 36, power calibration) without keying: the view's power section lists each power
    level's drive, rising; the op takes a drive and 0 (the level's again) and refuses one past the board's limit."""
    core = radio.view(["core", "power"])
    if "tx_drive" not in core:
        with pytest.raises(DebugLinkError):
            radio.link.tx_drive(0)          # a radio without the view key has no override either
        skip("other_board", "no PA drive override for this radio (hal_radio_t.tx_drive)")
    drives = [int(x) for x in core["tx_drive"].split("/")]
    assert len(drives) == int(core["power_count"]), core
    on = [d for d in drives if d]
    assert on == sorted(set(on)), f"the levels' drives don't rise: {drives}"
    try:
        radio.link.tx_drive(max(drives) or 1)
        with pytest.raises(DebugLinkError) as e:
            radio.link.tx_drive(0xFFFF)
        assert e.value.status == 2, e.value     # bad argument: over the board's limit
    finally:
        radio.link.tx_drive(0)


@pytest.mark.feature("debuglink", optional=True)    # a board opts in to the key-up (pa-keyup.md): no switch to excuse it
def test_pa_keyup_op(radio):
    """The DMR PA key-up constants (RADIO op 37, docs/spec/pa-keyup.md) without keying: the power view shows the board's,
    the op takes a valid set and shows it, refuses one out of range or out of order and keeps the set before, and no
    argument restores the board's."""
    core = radio.view(["power"])
    if "pa_keyup" not in core:
        with pytest.raises(DebugLinkError):
            radio.link.pa_keyup()               # a radio without the view key doesn't key this way
        skip("other_board", "no DMR PA key-up on this radio (docs/spec/pa-keyup.md)")
    board = [int(x) for x in core["pa_keyup"].split("/")]
    assert len(board) == 8, core
    dead_pm, knee_us, slope_us, window_us, settle_us, pa_us, ease_pm, lift_pm = board
    ahead, max_drive = [int(x) for x in core["pa_keyup.limits"].split("/")]
    assert window_us <= ahead and (settle_us < window_us or window_us == 0) and max_drive > 0, (board, core)
    assert len(core["pa_keyup.last"].split("/")) == 7, core
    window = max(window_us, 2)
    mine = [dead_pm, knee_us + 50, slope_us, window, window // 2, pa_us, ease_pm + 1, lift_pm + 1]
    try:
        radio.link.pa_keyup(*mine)
        assert [int(x) for x in radio.view(["power"])["pa_keyup"].split("/")] == mine
        # a window ahead of the board's earliest point, a boost that ends before it starts
        for bad in (mine[:3] + [ahead + 1] + mine[4:], mine[:4] + [window, pa_us, 1, 1], mine[:4] + [window + 1, pa_us, 1, 1]):
            if bad[3] > 0xFFFF:
                continue
            with pytest.raises(DebugLinkError) as e:
                radio.link.pa_keyup(*bad)
            assert e.value.status == 2, (bad, e.value)     # bad argument
        assert [int(x) for x in radio.view(["power"])["pa_keyup"].split("/")] == mine
    finally:
        radio.link.pa_keyup()
    assert [int(x) for x in radio.view(["power"])["pa_keyup"].split("/")] == board


@pytest.mark.feature("radio_controls")
@pytest.mark.radio_tx
@pytest.mark.needs_switch("VFO", "FM")
def test_tot_warning(fm_tx):
    with settings(fm_tx, tot_s=6, tot_warn_s=3):
        t0 = time.monotonic()
        fm_tx.link.ptt(True)
        try:
            fm_tx.wait_for(lambda v: v.get("state") == "tx", 1.0, what="TX")
            wait_features(fm_tx, lambda v: v.get("tot_warning") == "1", 6.0, "tot_warning")
            t_warn = time.monotonic() - t0
            fm_tx.wait_for(lambda v: v.get("state") != "tx", 6.0, what="the time-out")
            t_end = time.monotonic() - t0
            deny = fm_tx.core().get("tx_deny")
        finally:
            fm_tx.link.ptt(False)
    print(f"warning at {t_warn:.1f} s, time-out at {t_end:.1f} s, tx_deny {deny}")
    assert 2.5 <= t_warn <= 4.5, t_warn
    assert 5.4 <= t_end <= 7.5, t_end     # nominally 6 s; the host clock starts just before the PTT request
    assert deny == "timeout", deny


@pytest.mark.feature("dmr_voice")
@pytest.mark.radio_tx
@pytest.mark.needs_switch("DMR")
def test_dmr_timeout_setting(radio, pytestconfig):
    """Change just the time-out after tuning. Any other call reconfiguration could hide #1554."""
    if "DMR" not in radio.features():
        skip("not_built", "built without DMR")
    radio.go_home()
    radio.find_channel(round(rig(pytestconfig, "dmr-freq") * 1e6), "dmr", simplex=True)
    radio.lowest_power(absolute=True)
    if int(radio.view(["dmr"])["dmr.own_id"]) == 0:
        skip("state", "the radio has no DMR ID")
    if 0 < int(radio.core()["tot_s"]) <= 6:
        skip("state", "need an initial time-out longer than the test or off")
    with settings(radio, tot_s=3):
        if radio.core()["tot_s"] != "3":
            skip("state", "the channel has its own time-out")
        start = time.monotonic()
        try:
            radio.link.ptt(True, max_ms=6000)
            radio.wait_for(lambda v: v.get("state") == "tx", 1.0, what="DMR TX")
            end = radio.wait_for(lambda v: v.get("state") != "tx", 4.5, what="the new DMR time-out")
            elapsed = time.monotonic() - start
            assert end.get("tx_deny") == "timeout", end.get("tx_deny")
            assert 2.7 <= elapsed <= 5.0, elapsed
        finally:
            radio.link.ptt(False)


@pytest.mark.feature("fm_tx_tones")
@pytest.mark.radio_tx
@pytest.mark.needs_switch("VFO", "FM")
def test_roger_beep(fm_tx):
    if "FM_TX_TONES" not in fm_tx.features():
        skip("not_built", "built without CONFIG_FM_TX_TONES")
    with settings(fm_tx, roger_beep=1):
        fm_tx.link.ptt(True)
        fm_tx.wait_for(lambda v: v.get("state") == "tx", 1.0, what="TX")
        time.sleep(1.5)
        fm_tx.link.ptt(False)
        rogers = []
        end = time.monotonic() + 1.0
        while time.monotonic() < end:
            v = fm_tx.link.view(["core", "features"])
            rogers.append((v.get("state"), v.get("roger")))
            if v.get("state") != "tx":
                break
            time.sleep(0.01)
    print(rogers)
    assert ("tx", "1") in rogers, rogers
    assert rogers[-1][0] != "tx", f"still transmitting 1 s after release: {rogers[-3:]}"


@pytest.mark.feature("fm_tx_tones")
@pytest.mark.radio_tx
@pytest.mark.needs_switch("VFO", "FM")
def test_tone_burst(fm_tx):
    if "FM_TX_TONES" not in fm_tx.features():
        skip("not_built", "built without CONFIG_FM_TX_TONES")
    fm_tx.link.tone_burst(True, 3000)
    try:
        fm_tx.wait_for(lambda v: v.get("state") == "tx" and v.get("tone_burst") == "1", 1.0,
                       sections=("core", "features"), what="burst keyed")
        time.sleep(1.0)
    finally:
        fm_tx.link.tone_burst(False)
    fm_tx.wait_for(lambda v: v.get("state") != "tx", 1.0, what="burst over")


@pytest.mark.feature("fm_tx_tones")
@pytest.mark.radio_tx
@pytest.mark.needs_switch("VFO", "FM")
def test_tone_burst_time_limit(fm_tx):
    """A burst whose "off" never comes (the host went away) ends by itself at its time limit. The radio's own
    transmission may jam the link while it is keyed, so the over is read once the link answers again."""
    if "FM_TX_TONES" not in fm_tx.features():
        skip("not_built", "built without CONFIG_FM_TX_TONES")
    if "tone_burst_max_ms" not in fm_tx.link.version():
        skip("not_built", "firmware without the tone burst's time limit")
    fm_tx.link.tone_burst(True, 1500)
    try:
        deadline = time.monotonic() + 8.0
        time.sleep(1.5)
        v = None
        while time.monotonic() < deadline:
            try:
                v = fm_tx.view(["core", "features"])
            except DebugLinkError:
                v = None	# jammed while keyed: ask again
            if v is not None and v.get("state") != "tx":
                break
            time.sleep(0.2)
        assert v is not None and v.get("state") != "tx", f"still keyed (or no answer) 8 s after a 1.5 s burst: {v}"
        assert v.get("tone_burst") == "0", v
        elapsed = int(v.get("tx_elapsed_ms") or 0)
        print(f"burst over after {elapsed} ms (limit 1500)")
        assert 1000 <= elapsed <= 2500, f"the over lasted {elapsed} ms, limit 1500"
    finally:
        try:
            fm_tx.link.tone_burst(False)
        except DebugLinkError:
            pass


# ── the SDR bench transmits ───────────────────────────────────────────────

@pytest.mark.hil_channels("dmr", "watch")
@pytest.mark.feature("scan")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.needs_switch("DMR")
def test_scan_stops_on_dmr_call(radio, sdr_bench, pytestconfig):
    need_scan(radio)
    if "DMR" not in radio.features():
        skip("not_built", "built without DMR")
    freq, cc, tg = (pytestconfig.getoption(o) for o in ("--dmr-freq", "--dmr-cc", "--dmr-tg"))
    hz = round(freq * 1e6)
    radio.go_home()
    radio.hil_channel("dmr")
    cc, dst, private = radio.dmr_call_target(cc, tg)
    # start somewhere else so the scan has to find it
    radio.hil_channel("watch")
    time.sleep(0.2)
    held, done, steps = [], threading.Event(), []
    t0 = time.monotonic()

    def watch():
        last = None
        while not done.is_set():
            v = radio.link.view(["core", "features", "dmr"])
            if v.get("scan_phase") == "hold":
                held.append(v.get("rx_hz"))
            now = (v.get("rx_hz"), v.get("scan_phase"), v.get("dmr.state"))
            if now != last:	# the stops and what the radio did at each, for the failure report
                steps.append(f"{time.monotonic() - t0:6.2f} {now[0]} {now[1]} dmr={now[2]}")
                last = now
            time.sleep(0.05)

    with settings(radio, scan_resume=1):
        radio.link.scan("zone")
        t = threading.Thread(target=watch, daemon=True)
        try:
            wait_features(radio, lambda v: v.get("scan") == "zone", 1.0, "scan=zone")
            t.start()
            with sdr_bench.lease():
                sdr_bench.voice_call(freq, cc, dst, private=private, superframes=20, calls=1)
        finally:
            done.set()
            t.join(2)
            scan_off(radio)
    f = radio.link.view(["features"])
    # scan_probes: stops probed (a carrier at the end of the dwell); scan_synced: stops where bursts with the channel's
    # color code were heard (the probe then waits up to 1.5 s for the call to play). Probes but no syncs: the modem
    # never delivered a burst there; no probes at all: no carrier seen on the DMR channel (the noise reading)
    print(f"held on {sorted(set(held))} ({len(held)} views); scan_probes={f.get('scan_probes')} "
          f"scan_synced={f.get('scan_synced')}")
    if str(hz) not in held:
        print("\n".join(["steps (s, rx_hz, scan phase, dmr state):"] + steps))
        _, text = radio.log()
        print("\n".join(line for line in text.splitlines() if " dle " in f" {line}"))
    assert str(hz) in held, f"the scan never held on {freq} MHz: {sorted(set(held))}"



SCAN_DMON_OTHER_TG = 999901	# a talkgroup no test channel's contact or RX group list has
# From the scan's arrival on the call's channel to the call playing there, mid-call (late entry). Measured 0.3-0.7 s on
# an HR_C6000 radio: the receiver's restart at the retune, burst A, then the LC of the next superframe
SCAN_DMON_PLAY_S = 1.2
# The bench job's start to its call on the air (about 0.6 s): a scan that got there first waits that long
SCAN_DMON_KEYUP_S = 0.8


def _dmon_on(radio):
    if radio.link.view(["dmr"]).get("dmr.hear_all_latch") != "1":	# Monitor by default may have it on already
        radio.press("quick")	# find_channel left the radio on it
        radio.wait_for(lambda v: v.get("ui.screen") == "quick", sections=("link",), what="quick screen")
        radio.press("5")
        radio.wait_for(lambda v: v.get("dmr.hear_all_latch") == "1", sections=("dmr",), what="digital monitor on")
        if radio.screen() == "quick":
            radio.press("back")


@pytest.mark.hil_channels("dmr", "watch")
@pytest.mark.feature("scan")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.needs_switch("DMR")
@pytest.mark.parametrize("how", ["latched", "key_mid_scan", "other_cc"])
def test_scan_digital_monitor_any_talkgroup(radio, sdr_bench, pytestconfig, how):
    """#595: digital monitor on when a zone scan starts stays on at every stop. A call to a talkgroup the channel
    doesn't listen to holds the scan and plays within SCAN_DMON_PLAY_S of the scan reaching it, and the channel the
    scan ends on keeps digital monitor. key_mid_scan: off at the start, turned on by a short press of the monitor key
    on a DMR stop, for the rest of the scan. other_cc: the call in a color code the channel doesn't have (digital
    monitor hears any)."""
    need_scan(radio)
    if "DMR" not in radio.features():
        skip("not_built", "built without DMR")
    freq, cc = (pytestconfig.getoption(o) for o in ("--dmr-freq", "--dmr-cc"))
    hz = round(freq * 1e6)
    call_cc = (cc + 3) % 16 if how == "other_cc" else cc
    radio.go_home()
    radio.hil_channel("dmr")
    # The scan reaches the call at this channel: the zone's FM channels may share its frequency (--fm-mhz), and an FM
    # stop there isn't where the call plays
    dmr_number = radio.core().get("channel_number")
    if how == "key_mid_scan":
        if radio.link.view(["dmr"]).get("dmr.hear_all_latch") == "1":
            radio.press("back")	# Monitor by default: off, the key turns it on
            radio.wait_for(lambda v: v.get("dmr.hear_all_latch") == "0", sections=("dmr",), what="digital monitor off")
    else:
        _dmon_on(radio)
    held, latched, done = [], set(), threading.Event()
    arrived, played, pressed, missed = [], [], [], []

    def watch():
        was_here = False
        while not done.is_set():
            v = radio.link.view(["core", "features", "dmr"])
            t = time.monotonic()
            scanning = v.get("scan") == "zone"
            here = scanning and v.get("channel_number") == dmr_number
            if here and not was_here:
                arrived.append(t)
            was_here = here
            if here and v.get("dmr.state") == "rx":
                played.append(t)
            if v.get("scan_phase") == "hold":
                held.append(v.get("rx_hz"))
            # A DMR stop by the core's mode and the dmr section's own dmr.active: the sections are read one request
            # each, and a scan step between them pairs one stop's mode with another's latch (an FM stop has none)
            dmr_stop = scanning and v.get("mode") == "dmr" and v.get("dmr.active") == "1"
            if how == "key_mid_scan" and not pressed and dmr_stop:
                if missed and v.get("dmr.hear_all_latch") == "1":
                    pressed.append(t)       # the press counted as missed took after all
                else:
                    # A short press: down then up, as the key sends it (a click gesture doesn't reach the radio task)
                    radio.link.monitor(True)
                    time.sleep(0.1)
                    radio.link.monitor(False)
                    # A DMR stop lasts a few hundred ms when nothing is heard: the scan may have stepped to an FM
                    # stop by the time the press arrived, where the key is FM monitor. Pressed again at the next one
                    a = radio.link.view(["core", "dmr"])
                    if a.get("channel_number") == v.get("channel_number") and a.get("dmr.active") == "1":
                        pressed.append(t)
                    else:
                        missed.append((v.get("channel_number"), a.get("channel_number"), a.get("mode")))
            elif dmr_stop:
                # The latch at every DMR stop; after the key, once the press took
                if how != "key_mid_scan" or (pressed and t > pressed[0] + 0.3):
                    latched.add(v.get("dmr.hear_all_latch"))
            time.sleep(0.05)

    try:
        with settings(radio, scan_resume=1):
            radio.link.scan("zone")
            t = threading.Thread(target=watch, daemon=True)
            try:
                wait_features(radio, lambda v: v.get("scan") == "zone", 1.0, "scan=zone")
                t.start()
                with sdr_bench.lease():
                    # Two calls: the scan starts on the test channel, so it comes back only after a lap of the zone
                    t_bench = time.monotonic()
                    sdr_bench.voice_call(freq, call_cc, SCAN_DMON_OTHER_TG, superframes=20, calls=2)
            finally:
                done.set()
                t.join(2)
                scan_off(radio)
        # From the scan's arrival before the first play, or the call's start when the scan got there first
        first = played[0] if played else None
        came = max((a for a in arrived if first is not None and a <= first), default=None)
        took = first - max(came, t_bench + SCAN_DMON_KEYUP_S) if first is not None and came is not None else None
        if missed:
            print(f"monitor key presses that left the DMR stop (stop, channel after, mode after): {missed}")
        print(f"held on {sorted(set(held))}; dmr.hear_all_latch while scanning {sorted(latched)}; "
              f"played {'%.2f s' % took if took is not None else 'never'} after the scan reached channel {dmr_number}")
        assert str(hz) in held, f"the scan never held on {freq} MHz for TG {SCAN_DMON_OTHER_TG} (CC {call_cc})"
        assert how != "key_mid_scan" or pressed, "the monitor key was never pressed (no DMR stop seen while scanning)"
        assert latched == {"1"}, "digital monitor off during the scan"
        assert took is not None and took <= SCAN_DMON_PLAY_S, \
            f"the call played {took} s after the scan reached it (at most {SCAN_DMON_PLAY_S} s)"
        radio.wait_for(lambda v: v.get("dmr.hear_all_latch") == "1", sections=("dmr",),
                       what="digital monitor kept after the scan")
    finally:
        radio.go_home()
        if radio.link.view(["dmr"]).get("dmr.hear_all_latch") == "1":
            radio.press("back")	# BACK on Home drops digital monitor

# ── every mode in one zone scan, on one frequency ───────────

MIX_ZONE = "HIL every mode"
MIX_HOLD_S = 2.0	# the hold on the call's channel at the end of a call: the scan stayed there
MIX_CALLS = 3		# P25, NXDN and YSF calls the bench sends while the scan comes round
MIX_CLEAR_S = 30.0	# the longest wait for the frequency to be clear (someone else on it holds the scan)
# The squelch: the loosest level whose open line is this far under the quietest noise reading on the frequency. One
# too loose opens on the noise, and the FM stop holds on nothing before the bench keys; the radios' noise scales differ,
# so a fixed level (the default too) may never open on the bench's signal on some
MIX_SQL_MARGIN = 4
SQL_OPEN_L1, SQL_PER_LEVEL, SQL_LEVELS = 64, 3, 9	# level n opens under 64 - 3 (n - 1) (radio_sm.h RADIO_SQL_*)


def _quiet_squelch(radio, reads=20):
    """(level, noise readings): the loosest squelch level that stays shut on the noise the radio reads now"""
    noise = []
    for _ in range(reads):
        noise.append(int(radio.core()["noise"]))
        time.sleep(0.05)
    for level in range(1, SQL_LEVELS + 1):
        if SQL_OPEN_L1 - SQL_PER_LEVEL * (level - 1) + MIX_SQL_MARGIN <= min(noise):
            return level, noise
    return SQL_LEVELS, noise


@contextlib.contextmanager
def squelch_at(radio, level):
    """The radio's squelch at level for the block, then back to what it was. Set in the VFO: there it is the radio's
    own level, where on a channel it is a temporary change, which the scan's next stop drops"""
    from test_fm import _squelch_to

    def in_vfo(job):
        vfo = radio.core().get("vfo") == "1"
        if not vfo:
            radio._req_until(lambda: radio.link.vfo(True), lambda v: v.get("vfo") == "1", "VFO")
        try:
            return job()
        finally:
            if not vfo:
                radio._req_until(lambda: radio.link.vfo(False), lambda v: v.get("vfo") == "0", "channel mode")

    # Read in the VFO too: a channel's level may differ, and restoring that would change the radio's own
    was = in_vfo(lambda: int(radio.core()["squelch"]))
    in_vfo(lambda: _squelch_to(radio, level))
    try:
        yield
    finally:
        in_vfo(lambda: _squelch_to(radio, was))


def _mixed_zone(img, hz, dmr_number, modes):
    """img with a scratch zone MIX_ZONE of new channels (hil_zone.scratch_zone), all receiving on hz: FM, then a copy
    of the HIL zone's DMR channel dmr_number, then a stored P25, NXDN and YSF channel for those in modes. Returns
    {mode: channel number}"""
    import cps_client
    import hil_zone
    from test_nxdn import make_nxdn
    from test_p25 import make_p25
    from test_ysf import make_ysf
    _, dmr_at = cps_client.channel_addr(dmr_number)
    records = [(f"HIL mix {m.upper()}", bytes(img[dmr_at:dmr_at + cps_client.CHANNEL_SIZE]) if m == "dmr"
                else cps_client._channel_record("", hz, hz, False)) for m in modes]
    try:
        _, free = hil_zone.scratch_zone(img, MIX_ZONE, records)
    except hil_zone.PlanError as e:
        skip("state", f"no scratch zone: {e}")
    numbers = dict(zip(modes, free))
    for mode, n in numbers.items():
        if mode == "p25":
            make_p25(img, n)
        elif mode == "nxdn":
            make_nxdn(img, n)
        elif mode == "ysf":
            make_ysf(img, n)
    return numbers


@pytest.mark.feature("scan")
@pytest.mark.rf
@pytest.mark.codeplug_write
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.needs_switch("DMR")
@pytest.mark.hil_channels("dmr")
def test_scan_every_mode(radio, sdr_bench, pytestconfig):
    """A zone scan over FM, DMR, P25, NXDN and YSF channels on one frequency (radio-features.md 2.1, the mixed frequency):
    the bench sends each mode in turn and the scan holds on that mode's channel only. A digital call opens the FM
    squelch, so the FM stop (first in the zone) checks the frequency's digital channels before it holds; an FM
    signal, which none of them hears, holds the FM stop. P25, NXDN and YSF where the radio has them, YSF only with
    --callsign (its call carries the operator's callsign)"""
    import tempfile
    import cps_client
    need_scan(radio)
    if "DMR" not in radio.features():
        skip("not_built", "built without DMR")
    freq, cc, tg = (pytestconfig.getoption(o) for o in ("--dmr-freq", "--dmr-cc", "--dmr-tg"))
    hz = round(freq * 1e6)
    radio.go_home()
    radio.hil_channel("dmr")
    dmr_number = as_int(radio.core().get("channel_number"), 0)
    # The DMR call goes in the channel's color code (an HR_C5000 hears no other) to its talk target, so it plays there
    cc, dmr_tg, _ = radio.dmr_call_target(cc, tg)
    modes = ["fm", "dmr"]
    digital = sdr_bench.can_fsk4_symbols()      # P25, NXDN and YSF are FSK4 symbols the bench sends
    if not digital:
        print("the bench board sends no arbitrary FSK4 symbols: FM and DMR only")
    if digital and "P25" in radio.features():
        modes.append("p25")
    if digital and "NXDN" in radio.features():
        from test_nxdn import AIR_FIT_RX
        if (as_int(radio.link.view(["nxdn"]).get("nxdn.fit4800")) or 0) & AIR_FIT_RX:
            modes.append("nxdn")
    if digital and "YSF" in radio.features():
        from test_ysf import AIR_FIT_RX
        if (as_int(radio.link.view(["ysf"]).get("ysf.fit")) or 0) & AIR_FIT_RX:
            if pytestconfig.getoption("--callsign"):
                modes.append("ysf")
            else:
                print("no --callsign: the scan leaves YSF out (a YSF call carries the operator's callsign)")
    probe = radio.codeplug_read()
    lo, hi = cps_client.SETTINGS_AREA
    if len(modes) > 2 and cps_client.area_state(probe[lo:hi]) != "valid":
        skip("state", "the codeplug settings area isn't valid: the edit couldn't be taken back")
    numbers = {}
    dmr_dst = [dmr_tg]

    def edit(img):
        numbers.update(_mixed_zone(img, hz, dmr_number, modes))

    def send(mode, tmp):
        """The bench's signal of mode on freq, started; returns its job"""
        if mode == "fm":
            tone = [{"kind": "tone", "hz": 1000, "s": BENCH_FM_CALL_S, "level": 0.6}]
            return sdr_bench.fm_tx_start(freq, tone, max_s=BENCH_FM_CALL_S + 2)
        if mode == "dmr":
            return sdr_bench.voice_call(freq, cc, dmr_dst[0], superframes=20, calls=1, background=True)
        path, exp = os.path.join(tmp, f"{mode}.dibits"), os.path.join(tmp, f"{mode}.json")
        if mode == "p25":
            import p25tool
            from test_p25 import RX_SRC, RX_TG, STORED_NAC
            p25tool.run(["gen", path, exp, "--nac", f"{STORED_NAC:x}", "--tg", RX_TG, "--src", RX_SRC,
                         "--pairs", 16, "--lead", 96, "--tail", 48,
                         "--voice-file", speech_file(pytestconfig, "--imbe", 11)])
            with open(path, "rb") as f:
                data = f.read()
            n = len(data) * 4
            return sdr_bench.tx_start("fsk4", freq, None, air="p25", max_s=n / 4800 + 2, symbols=n, hex=data.hex(),
                                      shape="c4fm", clip_hz=4064)
        if mode == "ysf":
            # To the channel's receive DG-ID, repeated for a zone round or more inside the board's key-up
            from test_ysf import BAUD, DEV_HZ, RX_VOICE_FRAMES, SCAN_KEY_S, STORED_RX_DGID, bench_call
            data, n = bench_call(tmp, pytestconfig, pytestconfig.getoption("--callsign"), "dn", RX_VOICE_FRAMES,
                                 STORED_RX_DGID)
            key_s = min(SCAN_KEY_S, sdr_bench.max_key_s(SCAN_KEY_S + 2) - 2)
            reps = max(1, int(key_s * BAUD / n))
            return sdr_bench.tx_start("fsk4", freq, None, max_s=reps * n / BAUD + 1, symbols=n, hex=data,
                                      shape="rrc", baud=BAUD, dev_hz=DEV_HZ, clip_hz=4064, repeat=reps)
        import nxdntool
        from test_nxdn import FSK4_HEX_MAX, RATES, SCAN_VOICE_FRAMES, SHAPE, STORED_RAN, TEST_UNIT
        baud, dev = RATES["4800"]
        nxdntool.run(["gen", path, exp, "--ran", STORED_RAN, "--group", 1, "--src", TEST_UNIT,
                      "--voice-frames", SCAN_VOICE_FRAMES, "--lead", baud // 4,
                      "--voice-file", speech_file(pytestconfig, "--ambe", 9)])
        with open(path, "rb") as f:
            data = f.read()
        n = len(data) * 4
        assert n <= FSK4_HEX_MAX, f"the NXDN call holds {n} symbols, past {FSK4_HEX_MAX}"
        return sdr_bench.tx_start("fsk4", freq, None, air="nxdn", max_s=n / baud + 2, symbols=n, hex=data.hex(), shape=SHAPE,
                                  baud=baud, dev_hz=dev, clip_hz=4064)

    results = {}
    with radio.hil_edit(edit) as (_, edited):
        index = next(i for i, z in enumerate(cps_client.zones(edited)) if z[1] == MIX_ZONE)
        radio.go_home()
        radio._req_until(lambda: radio.link.zone(index), lambda v: v.get("zone_name") == MIX_ZONE, MIX_ZONE)
        print(f"\nzone {MIX_ZONE!r} on {freq} MHz: " + ", ".join(f"{m} channel {n}" for m, n in numbers.items())
              + f"; DMR calls to TG {dmr_dst[0]} CC {cc}")
        by_number = {str(n): m for m, n in numbers.items()}
        # The zone's first channel, the FM one: its noise with the bench off sets the squelch
        radio._req_until(lambda: radio.link.zone_pos(0),
                         lambda v: v.get("channel_number") == str(numbers["fm"]) and v.get("mode") == "fm",
                         "the zone's FM channel")
        time.sleep(0.3)
        sql, noise = _quiet_squelch(radio)
        print(f"  squelch {sql} (noise {min(noise)}-{max(noise)} with the bench off)")
        with tempfile.TemporaryDirectory() as tmp, squelch_at(radio, sql), sdr_bench.lease():
            for mode in modes:
                held, last, done, trail, on_air = {}, [None, 0.0], threading.Event(), [], [False]

                def watch():
                    prev = None
                    t0 = t_watch
                    while not done.is_set():
                        v = radio.link.view(["core", "features", "dmr"])
                        now = time.monotonic()
                        at = by_number.get(v.get("channel_number"), v.get("channel_number"))
                        # resume: the call that held the stop ended, and the scan waits there before going on
                        hold = v.get("scan") == "zone" and v.get("scan_phase") in ("hold", "resume")
                        step = (at, v.get("scan_phase"), v.get("dmr.state"))
                        if not trail or trail[-1][1:4] != step:
                            trail.append((round(now - t0, 1),) + step + (v.get("rssi_dbm"), v.get("scan_synced")))
                        # A hold counts when two reads in a row see it on one channel: the sections are read one
                        # request each, and a scan step between them pairs one stop's channel with another's phase
                        if hold and prev == at and on_air[0]:
                            held[at] = held.get(at, 0) + 1
                            if last[0] != at:
                                last[:] = [at, now]
                        elif not hold:
                            last[:] = [None, now]
                        prev = at if hold else None
                        time.sleep(0.1)

                radio.link.scan("zone")
                wait_features(radio, lambda v: v.get("scan") == "zone", 1.0, "scan=zone")
                # Only the bench's own signal counts: another user of the frequency holds the scan too (the bench
                # also waits for a clear channel before it keys). Wait for no hold first
                clear_by = time.monotonic() + MIX_CLEAR_S
                while radio.link.view(["features"]).get("scan_phase") in ("hold", "resume"):
                    if time.monotonic() > clear_by:
                        scan_off(radio)
                        skip("bench", f"{freq} MHz busy for {MIX_CLEAR_S:.0f} s (another user holds the scan)")
                    time.sleep(0.5)
                t_watch, sent = time.monotonic(), []
                t = threading.Thread(target=watch, daemon=True)
                t.start()
                try:
                    for _ in range(1 if mode in ("fm", "dmr") else MIX_CALLS):
                        sent.append(round(time.monotonic() - t_watch, 1))
                        job = send(mode, tmp)
                        on_air[0] = True
                        sent.append(round(time.monotonic() - t_watch, 1))
                        while not job.req.done.is_set():
                            time.sleep(0.1)
                            if last[0] == mode and time.monotonic() - last[1] >= MIX_HOLD_S:
                                break
                        r = job.wait(60)
                        on_air[0] = False
                        if isinstance(r, dict):
                            sent.append({k: r.get(k) for k in ("on_air_s", "cut") if k in r})
                        if mode in held:
                            break
                finally:
                    done.set()
                    t.join(2)
                    scan_off(radio)
                results[mode] = dict(held)
                print(f"  {mode} signal: holds (reads) {held}")
                if mode not in held or len(held) > 1:
                    print(f"    the bench (s from the scan's start, keyed, done): {sent}")
                    print("    the scan's path (s, channel, phase, dmr.state, dBm, synced): "
                          + " ".join(map(str, trail[:80])))
                time.sleep(1.0)
    for mode in modes:
        assert mode in results[mode], f"the {mode} signal never held the scan on its channel: holds {results[mode]}"
        others = {m: k for m, k in results[mode].items() if m != mode}
        assert not others, f"the {mode} signal held the scan on other channels: {others}"


# ── scans and battery save against a signal from the SDR bench ───────────

TONE_ZONE = "HIL tone scan"
TONE_SCAN_TRIALS = 3
TONE_SCAN_CALL_S = 6.0
NARROW_SUB_DEV_HZ = 300     # a narrow-band repeater's sub-audio deviation (the bench's default, 500, is a wide one's)


@pytest.mark.feature("scan")
@pytest.mark.rf
@pytest.mark.codeplug_write
@pytest.mark.bench_service
@pytest.mark.hil_channels("dmr")
@pytest.mark.parametrize("tone", ["ctcss", "dcs"])
def test_scan_stops_on_narrow_tone(radio, sdr_bench, pytestconfig, tone):
    """A zone scan over a channel receiving with a tone (CTCSS 156.7 Hz or DCS 023) and a toneless one on another
    frequency (radio-features.md 2.1, the probe): the bench sends FM with that tone at a narrow-band channel's
    sub-audio deviation, and the scan holds on the tone channel in every trial. The probe must outlast the tone
    decoder (#1706: a 350 ms probe missed every such CTCSS call on a software decoder)"""
    import cps_client
    import hil_zone
    need_scan(radio)
    freq = pytestconfig.getoption("--fm-mhz")
    word, sub = (0x1567, {"ctcss": 156.7}) if tone == "ctcss" else (0x8023, {"dcs": "023N"})
    numbers = []

    def edit(img):
        recs = [(name, cps_client._channel_record("", round(mhz * 1e6), round(mhz * 1e6), False))
                for name, mhz in (("HIL scan tone", freq), ("HIL scan plain", freq + 0.1))]
        try:
            _, free = hil_zone.scratch_zone(img, TONE_ZONE, recs)
        except hil_zone.PlanError as e:
            skip("state", f"no scratch zone: {e}")
        cps_client.set_channel_fm(img, free[0], word)
        cps_client.set_channel_fm(img, free[1], 0)
        numbers.extend(free)

    radio.go_home()
    with radio.hil_edit(edit) as (_, edited):
        index = next(i for i, z in enumerate(cps_client.zones(edited)) if z[1] == TONE_ZONE)
        radio.go_home()
        radio._req_until(lambda: radio.link.zone(index), lambda v: v.get("zone_name") == TONE_ZONE, TONE_ZONE)
        held = []
        with sdr_bench.lease():
            for k in range(TONE_SCAN_TRIALS):
                radio.link.scan("zone")
                wait_features(radio, lambda v: v.get("scan") == "zone", 1.0, "scan=zone")
                time.sleep(1.0)
                prog = [{"kind": "tone", "hz": 1000, "s": TONE_SCAN_CALL_S, "level": 0.6}]
                job = sdr_bench.fm_tx_start(freq, prog, max_s=TONE_SCAN_CALL_S + 2, sub_dev_hz=NARROW_SUB_DEV_HZ, **sub)
                t0, hold_at = time.monotonic(), None
                while time.monotonic() - t0 < TONE_SCAN_CALL_S and hold_at is None:
                    v = radio.link.view(["core", "features"])
                    if v.get("channel_number") == str(numbers[0]) and v.get("scan_phase") in ("hold", "resume"):
                        hold_at = time.monotonic() - t0
                    time.sleep(0.1)
                job.wait(TONE_SCAN_CALL_S + 15)
                scan_off(radio)
                held.append(hold_at)
                print(f"\n{tone} trial {k + 1}: " + ("missed" if hold_at is None else f"held after {hold_at:.1f} s"))
                time.sleep(2.0)
    assert all(h is not None for h in held), f"the scan passed the {tone} channel's call: {held}"


BENCH_FM_CALL_S = 6.0      # the FM signal's length, as long as the DMR call and under the 10 s key limit


def _bench_call_watch(radio, sdr_bench, pytestconfig, call=None, keys=("core", "features"), fm_mhz=None):
    """The bench sends a 20 superframe group call on the DMR test channel, or with fm_mhz a 1 kHz FM tone as long,
    while a thread records the view; returns (views with their monotonic time, the time the bench started). An FM
    receiver gets the FM tone: the bench's DMR call keys one slot, so its carrier comes and goes every 30 ms, and a
    noise squelch reads that as noise (whether it opens depends on the receiver chip). call: (cc, dst, private) of
    the DMR call, dmr_call_target's answer while the radio was on the test channel."""
    freq = pytestconfig.getoption("--dmr-freq")
    seen, done = [], threading.Event()

    def watch():
        while not done.is_set():
            seen.append((time.monotonic(), radio.link.view(list(keys))))
            time.sleep(0.05)

    t = threading.Thread(target=watch, daemon=True)
    with sdr_bench.lease():
        t.start()
        try:
            t_start = time.monotonic()
            if fm_mhz is not None:
                tone = [{"kind": "tone", "hz": 1000, "s": BENCH_FM_CALL_S, "level": 0.6}]
                sdr_bench.fm_tx_start(fm_mhz, tone).wait(BENCH_FM_CALL_S + 15)
            else:
                cc, dst, private = call
                sdr_bench.voice_call(freq, cc, dst, private=private, superframes=20, calls=1)
        finally:
            done.set()
            t.join(2)
    return seen, t_start


@pytest.mark.feature("scan")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.needs_switch("VFO", "FM")
def test_vfo_scan_stops_on_signal(radio, sdr_bench, pytestconfig):
    need_scan(radio)
    if not {"VFO", "FM"} <= radio.features():
        skip("not_built", "built without the FM VFO")
    if features(radio).get("rx_save.hw") == "0":
        skip("no_hw", "this radio's driver can't switch the receiver off (no rx_sleep)")
    mhz = rig(pytestconfig, "fm-mhz")
    hz = round(mhz * 1e6)
    radio.go_home()
    with radio.vfo_session():
        radio.link.vfo_set(hz)
        radio.wait_for(lambda v: v.get("rx_hz") == str(hz) and v.get("mode") == "fm", what="FM VFO tuned")
        step = as_int(radio.core().get("vfo_step_hz"), 12500) or 12500
        with settings(radio, scan_resume=1):
            radio.link.scan_vfo(hz - 5 * step, hz + 5 * step)
            try:
                wait_features(radio, lambda v: v.get("scan") == "vfo", 1.0, "scan=vfo")
                seen, _ = _bench_call_watch(radio, sdr_bench, pytestconfig, fm_mhz=mhz)
            finally:
                scan_off(radio)
    held = [v.get("rx_hz") for _, v in seen if v.get("scan_phase") == "hold"]
    print(f"held on {sorted(set(held))} ({len(held)} views of {len(seen)})")
    assert str(hz) in held, f"the VFO scan never held on {hz}: {sorted(set(held))}"


@pytest.mark.hil_channels("dmr", "watch")
@pytest.mark.feature("scan")
@pytest.mark.feature("dual_watch")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.needs_switch("DMR")
def test_dual_watch_stops_on_call(radio, sdr_bench, pytestconfig):
    """A bench call on the channel not selected: one receiver holds there; a second receiver hears it while the main
    one stays on the selected channel (radio-features.md 2.2)."""
    need_scan(radio)
    if "DMR" not in radio.features():
        skip("not_built", "built without DMR")
    radio.go_home()
    pos = radio.hil_channel("dmr")
    call = radio.dmr_call_target(pytestconfig.getoption("--dmr-cc"), pytestconfig.getoption("--dmr-tg"))
    other = radio.hil_channel("watch")      # selected: dual watch of it and the test channel
    with settings(radio, scan_resume=1):
        radio.link.scan("dual", pos)
        try:
            wait_features(radio, lambda v: v.get("scan") == "dual", 1.0, "scan=dual")
            two = features(radio).get("dual.receivers") == "2"
            if two:
                wait_features(radio, lambda v: v.get("dual.both") == "1", 12.0,
                              "the second receiver on the test channel (the core tries it every 10 s)")
            seen, _ = _bench_call_watch(radio, sdr_bench, pytestconfig, call,
                                       keys=("core", "channel") if two else ("core", "features"))
        finally:
            scan_off(radio)
    positions = {v.get("zone_pos") for _, v in seen}
    if two:
        calls = [v for _, v in seen if v.get("rx2.active") == "1"]
        print(f"positions {sorted(positions)}, the second receiver heard the call in {len(calls)} views")
        assert positions == {str(other)}, f"the main receiver left the selected channel: {sorted(positions)}"
        assert calls, "the second receiver never reported the bench call"
        assert all(v.get("rx2.src") not in ("0", None) for v in calls), calls[:3]
        return
    held = [v.get("zone_pos") for _, v in seen if v.get("scan_phase") == "hold"]
    print(f"positions {sorted(positions)}, held on {sorted(set(held))} ({len(held)} views)")
    assert positions <= {str(pos), str(other)}, positions
    assert str(pos) in held, f"dual watch never held on position {pos} (the test channel): {sorted(set(held))}"


@pytest.mark.hil_channels("dmr", "watch")
@pytest.mark.feature("dual_watch")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.needs_switch("DMR")
def test_dual_watch_second_receiver_dmr_bench(radio, sdr_bench, pytestconfig):
    need_scan(radio)
    if features(radio).get("dual.receivers") != "2":
        skip("other_board", "a test of two-receiver radios; this one alternates (test_dual_watch_stops_on_call)")
    if "DMR" not in radio.features():
        skip("not_built", "built without DMR")
    cc = int(pytestconfig.getoption("--dmr-cc"))
    radio.go_home()
    pos = radio.hil_channel("dmr")
    call = radio.dmr_call_target(cc, pytestconfig.getoption("--dmr-tg"))
    cc = call[0]
    other = radio.hil_channel("watch")
    results = []
    # A as it is in the codeplug, then A as a DMR channel too (a temporary change: both channels digital)
    for a_dmr in (False, True):
        radio.link.zone_pos(other)
        radio.wait_for(lambda v: v.get("zone_pos") == str(other), what=f"zone position {other}")
        if a_dmr and radio.core().get("mode") != "dmr":
            radio.link.dmr_fields(mode="dmr", cc=cc, ts=1)
            radio.wait_for(lambda v: v.get("mode") == "dmr", what="A as a DMR channel")
        with settings(radio, scan_resume=1):
            radio.link.scan("dual", pos)
            try:
                wait_features(radio, lambda v: v.get("scan") == "dual", 1.0, "scan=dual")
                radio.wait_for(lambda v: v.get("rx2.tuned") == "1", 3.0, what="the second receiver on B")
                sense = radio.core().get("rx2.sense") == "1"
                calls0 = as_int(radio.link.view(["dmr_stats"]).get("call.rx_calls_played"), 0)
                seen, t0 = _bench_call_watch(radio, sdr_bench, pytestconfig, call, keys=("core", "features", "dmr"))
                back = None
                t_end = time.monotonic()
                while time.monotonic() - t_end < 6.0:
                    if features(radio).get("dual.at") == "a":
                        back = time.monotonic() - t_end
                        break
                    time.sleep(0.1)
                st = radio.link.view(["dmr_stats"])
            finally:
                scan_off(radio)
        positions = {v.get("zone_pos") for _, v in seen}
        on_b = [(t - t0, v.get("dmr.state")) for t, v in seen if v.get("dual.at") == "b"]
        played = [t for t, s in on_b if s == "rx"]
        print(f"A {'DMR' if a_dmr else 'as set'}: sense {sense}; positions {sorted(positions)}; on B from "
              f"{on_b[0][0] if on_b else None} s, call from {played[0] if played else None} s; back on A {back} s "
              f"after the call; calls played {as_int(st.get('call.rx_calls_played'), 0) - calls0}, late entries "
              f"{st.get('call.rx_late_entries')}, lost frames {st.get('call.rx_lost_frames')}")
        results.append((a_dmr, sense, positions, played, back, seen))
    for a_dmr, sense, positions, played, back, seen in results:
        assert positions <= {str(pos), str(other)}, positions
        if sense:
            assert played, f"A {'DMR' if a_dmr else 'as set'}: the call on B was never decoded"
            assert back is not None, "the main receiver didn't come back to A"
        else:
            assert any(v.get("rx2.active") == "1" for _, v in seen), "the second receiver never heard the call on B"


@pytest.mark.feature("dual_watch")
@pytest.mark.rf
@pytest.mark.bench_service
def test_dual_watch_second_receiver_bench(radio, sdr_bench, pytestconfig):
    need_scan(radio)
    if features(radio).get("dual.receivers") != "2":
        skip("other_board", "a test of two-receiver radios; this one alternates (test_dual_watch)")
    if not {"VFO", "FM"} <= radio.features():
        skip("not_built", "built without the FM VFO")
    if not hasattr(sdr_bench, "fm_tx_start"):
        skip("bench", "this bench can't send FM")
    mhz = rig(pytestconfig, "fm-mhz")
    hz, other = round(mhz * 1e6), round(mhz * 1e6) + 25000
    L = radio.link
    radio.go_home()
    if radio.screen() == "hotspot":
        skip("state", "the radio is in hotspot mode")

    def watch_back(sel):
        # retuning the selected VFO restarts the watch (scan off for about 1 s)
        wait_features(radio, lambda v: v.get("scan") == "dual" and v.get("dual.sel") == sel, 3.0, "the watch back")

    def fm_vfo(f, sel):
        L.vfo_set(f)
        radio.wait_for(lambda v: v.get("rx_hz") == str(f), what="VFO tuned")
        watch_back(sel)
        if radio.core().get("mode") != "fm":
            L.dmr_fields(mode="fm")
            radio.wait_for(lambda v: v.get("mode") == "fm", what="FM VFO")
            watch_back(sel)

    b0 = None       # VFO B's frequency and mode, put back afterwards
    with radio.vfo_session():
        L.scan("dual_vfo")
        try:
            wait_features(radio, lambda v: v.get("scan") == "dual" and v.get("dual.b") == "vfo2", 1.0, "VFO dual watch")
            wait_ui_dual(radio)     # else a retune ends the watch for good
            L.scan("select", 1)
            wait_features(radio, lambda v: v.get("dual.sel") == "b", 1.0, "B selected")
            b0 = radio.core()
            fm_vfo(hz, "b")
            L.scan("select", 0)
            wait_features(radio, lambda v: v.get("dual.sel") == "a", 1.0, "A selected")
            fm_vfo(other, "a")
            radio.wait_for(lambda v: v.get("rx2.tuned") == "1" and v.get("rx2.active") == "0", 3.0,
                           what="the second receiver on B, quiet")
            seen = []
            with sdr_bench.lease():
                tx = sdr_bench.fm_tx_start(mhz, [{"kind": "tone", "hz": 1000, "s": 3.0, "level": 0.6}])
                while tx.poll() is None:
                    v = {**radio.core(), **features(radio)}
                    seen.append((v.get("rx2.active"), v.get("rx2.heard"), v.get("dual.at"), v.get("rx2.rssi_dbm")))
                done = tx.wait(5)
            print(f"second receiver (active, heard, dual.at, dBm): {sorted(set(seen))}; bench {done}")
            assert ("1", "1") in {s[:2] for s in seen}, f"the second receiver never heard the bench on B: {seen}"
            assert {s[2] for s in seen} == {"a"}, f"the main receiver left A: {seen}"
            radio.wait_for(lambda v: v.get("rx2.active") == "0", 3.0, what="the second receiver quiet again")
        finally:
            if b0 is not None:
                L.scan("select", 1)
                wait_features(radio, lambda v: v.get("dual.sel") == "b", 1.0, "B selected")
                L.vfo_set(int(b0["rx_hz"]))
                radio.wait_for(lambda v: v.get("rx_hz") == b0["rx_hz"], what="VFO B frequency back")
                watch_back("b")
                if radio.core().get("mode") != b0.get("mode"):
                    L.dmr_fields(mode=b0["mode"])
                    radio.wait_for(lambda v: v.get("mode") == b0["mode"], what="VFO B mode back")
                    watch_back("b")
                L.scan("select", 0)
                wait_features(radio, lambda v: v.get("dual.sel") == "a", 1.0, "A selected")
            scan_off(radio)


@contextlib.contextmanager
def _dual_dmr_fm(radio, pytestconfig):
    """Dual watch at the lowest power: the FM VFO, selected, on --fm-mhz, and the duplex DMR channel receiving the bench's
    repeater outbound (--outbound-mhz). Yields that channel's (MHz, color code, talk group, timeslot); the VFO, the
    channel and the watch are put back after"""
    need_scan(radio)
    if features(radio).get("dual.receivers") == "2":
        skip("no_hw", "two receivers: no look at the other channel in the wait")
    need_radio_tx(radio)
    dmr = rig(pytestconfig, "outbound-mhz", "the repeater outbound the bench board sends on:")
    fm = rig(pytestconfig, "fm-mhz")
    if abs(dmr - fm) < 0.0125:
        skip("opt_in", "needs --fm-mhz on another frequency than --outbound-mhz: the VFO would hear the repeater itself")
    radio.go_home()
    # radio.link, not a copy: the codeplug edit reopens the port. The radio's own wait may be off, and without one
    # there are no looks
    with settings(radio, dual_delay_ms=1000), duplex_channel(radio, dmr):
        ch = radio.view(["core", "channel", "dmr"])
        pos, ts = int(ch["zone_pos"]), int(ch.get("ch.timeslot") or 1)
        cc, tg = int(ch["dmr.cc"]), int(ch.get("dmr.target_id") or 9)
        with radio.vfo_session():
            hz = round(fm * 1e6)
            radio.link.vfo_set(hz)
            radio.wait_for(lambda v: v.get("rx_hz") == str(hz), 4.0, what="VFO tuned")
            if radio.core().get("tx_hz") not in (None, str(hz)):
                skip("state", "the VFO transmits on a split (a TX offset): make it simplex")
            old_power = radio.core()["power"]
            for _ in range(4):
                if radio.core().get("power") == "0":
                    break
                with contextlib.suppress(DebugLinkError):
                    radio.link.power_level(0)
                time.sleep(0.4)
            assert radio.core().get("power") == "0", "the VFO's power level isn't the lowest"
            radio.link.scan("dual", pos)
            try:
                wait_features(radio, lambda v: v.get("scan") == "dual" and v.get("dual.sel") == "a", 2.0,
                              "the watch of the VFO and the channel")
                wait_ui_dual(radio)     # else a retune ends the watch for good
                yield dmr, cc, tg, ts
            finally:
                scan_off(radio)
                with contextlib.suppress(DebugLinkError):
                    radio.link.power_level(int(old_power))


OVERS_PER_SLOT = 6     # test_dual_watch_busy_for_a_call


def _over_busy(radio, wait_s=1.5):
    """A 1 s over on the selected channel, then (scan_phase, dual.busy) read through the wait after it; and the over's length"""
    radio.ptt_for(1.0)
    busy, end = [], time.monotonic() + wait_s
    v = {}
    while time.monotonic() < end:
        v = {**radio.core(), **features(radio)}
        busy.append((v.get("scan_phase"), v.get("dual.busy")))
    return busy, as_int(v.get("tx_elapsed_ms"), 0)


@pytest.mark.hil_channels("dmr_duplex")
@pytest.mark.feature("dual_watch")
@pytest.mark.rf
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.needs_switch("DMR", "VFO", "FM")
def test_dual_watch_busy_needs_a_call(radio, sdr_bench, pytestconfig):
    """A repeater between calls on the other channel isn't a call: no Busy after an over, and a steady level."""
    with _dual_dmr_fm(radio, pytestconfig) as (dmr, cc, _, _):
        with sdr_bench.lease():
            out = sdr_bench.outbound_start(dmr, cc, 14)
            time.sleep(1.0)
            levels, end = [], time.monotonic() + 4.0
            while time.monotonic() < end:
                levels.append(int(radio.core()["rssi_dbm"]))
            busy, overs = [], []
            for _ in range(3):
                b, over = _over_busy(radio)
                busy += b
                overs.append(over)
            sdr_bench.repeater_result(out)
        jumps = [(a, b) for a, b in zip(levels, levels[1:]) if abs(a - b) >= 15]
        print(f"level {min(levels)}..{max(levels)} dBm in {len(levels)} reads, jumps {jumps}; "
              f"(phase, dual.busy) {sorted(set(busy))} in {len(busy)} reads; overs {overs} ms")
        assert min(overs) > 500, f"the radio didn't key: {overs}"
        assert "resume" in {p for p, _ in busy}, f"the watch never waited after an over: {busy}"
        assert {b for _, b in busy} == {"0"}, f"an idle repeater showed Busy: {busy}"
        assert not jumps, f"the level follows the hops: {jumps}"


@pytest.mark.hil_channels("dmr_duplex")
@pytest.mark.feature("dual_watch")
@pytest.mark.rf
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.needs_switch("DMR", "VFO", "FM")
def test_dual_watch_busy_for_a_call(radio, sdr_bench, pytestconfig):
    """A call in progress on the other channel shows Busy in the wait after an over; one on the other slot doesn't."""
    with _dual_dmr_fm(radio, pytestconfig) as (dmr, cc, tg, ts):
        seen = {}
        for slot in (ts, 3 - ts):
            with sdr_bench.lease():
                for _ in range(OVERS_PER_SLOT):
                    # the call starts during the over and goes on through the wait: no header in a look
                    voice = [{"slot": slot, "src": 9990301, "dst": tg, "group": True, "start_s": 0.5,
                              "superframes": 12}]
                    out = sdr_bench.outbound_start(dmr, cc, 6, voice=voice)
                    time.sleep(1.0)
                    busy, over = _over_busy(radio)
                    sdr_bench.repeater_result(out)
                    assert over > 500, f"the radio didn't key: {over} ms"
                    assert "resume" in {p for p, _ in busy}, f"the watch never waited after the over: {busy}"
                    seen.setdefault(slot, []).append(any(b not in ("0", None) for _, b in busy))
                    time.sleep(1.0)
        print(f"Busy per over: TS{ts} (the channel's) {seen[ts]}, TS{3 - ts} {seen[3 - ts]}")
        # a look can miss a call in progress (radio-features.md 2.1): most waits, not every one
        assert 2 * sum(seen[ts]) >= len(seen[ts]), f"a call on the channel's slot showed Busy in few waits: {seen[ts]}"
        assert not any(seen[3 - ts]), f"a call on the other slot showed Busy: {seen[3 - ts]}"


@contextlib.contextmanager
def _battery_save(radio, pytestconfig, mhz=None):
    """The FM VFO on mhz (None: the DMR test frequency) with the receiver asleep"""
    if "BATTERY_SAVE" not in radio.features():
        skip("not_built", "built without CONFIG_BATTERY_SAVE")
    if not {"VFO", "FM"} <= radio.features():
        skip("not_built", "built without the FM VFO")
    if features(radio).get("rx_save.hw") == "0":
        skip("no_hw", "this radio's driver can't switch the receiver off (no rx_sleep)")
    hz = round((mhz or rig(pytestconfig, "dmr-freq")) * 1e6)
    radio.go_home()
    if radio.screen() == "hotspot":
        skip("state", "the radio is in hotspot mode")
    with radio.vfo_session():
        radio.link.vfo_set(hz)
        radio.wait_for(lambda v: v.get("rx_hz") == str(hz) and v.get("mode") == "fm", what="FM VFO tuned")
        # VOX listens to the microphone and keeps the receiver awake, so it goes off for the test
        with settings(radio, rx_save=1, rx_save_idle_s=3, vox=0):
            v = radio.wait_for(lambda x: x.get("rx_sleeping") == "1", 8.0, interval=0.05, sections=("features",),
                               what="the receiver asleep (rx_sleeping=1)")
            yield v


@pytest.mark.feature("battery_save")
@pytest.mark.needs_switch("VFO", "FM")
def test_battery_save(radio, pytestconfig):
    with _battery_save(radio, pytestconfig):
        seen, _ = collect(radio, "rx_sleeping", 2.0, sections=("features",))
        print("rx_sleeping:", seen[:20])
        assert {"0", "1"} <= set(seen), f"the receiver doesn't cycle: {seen}"
        radio.link.monitor(True)
        try:
            radio.wait_for(lambda x: x.get("rx_sleeping") == "0", 0.5, interval=0.03, sections=("features",),
                           what="awake with MONITOR")
            seen, _ = collect(radio, "rx_sleeping", 2.0, sections=("features",))
            assert seen == ["0"], f"asleep again while MONITOR is on: {seen}"
        finally:
            radio.link.monitor(False)


@pytest.mark.feature("battery_save")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.needs_switch("VFO", "FM")
def test_battery_save_wakes_for_signal(radio, sdr_bench, pytestconfig):
    mhz = rig(pytestconfig, "fm-mhz")
    with _battery_save(radio, pytestconfig, mhz):
        seen, t_start = _bench_call_watch(radio, sdr_bench, pytestconfig, fm_mhz=mhz)
    rx = [(t, v) for t, v in seen if v.get("state") == "rx"]
    assert rx, "the receiver never opened for the bench's signal"
    # the bench's job needs up to about 2 s (port, tuning, settle) before it keys: measure from the first open
    t_open = rx[0][0]
    asleep_during = [t - t_open for t, v in seen if t_open <= t <= rx[-1][0] and v.get("rx_sleeping") == "1"]
    before = [v.get("rx_sleeping") for t, v in seen if t < t_open]
    print(f"opened {t_open - t_start:.2f} s after the bench started; open for {rx[-1][0] - t_open:.1f} s; "
          f"asleep while open at {asleep_during[:5]}; sleeping before: {before.count('1')} of {len(before)} views")
    assert "1" in before, "the receiver wasn't asleep when the call started"
    assert t_open - t_start <= 4.0, f"opened {t_open - t_start:.2f} s after the bench started (it keys after ~2 s)"
    assert not asleep_during, f"asleep during the call at {asleep_during}"
    assert rx[-1][0] - t_open >= 3.0, f"open for only {rx[-1][0] - t_open:.1f} s of the {BENCH_FM_CALL_S:g} s signal"


def _mic_meter_line(radio):
    for line in radio.link.diag()[1]:
        if line.startswith("mic lvl "):
            return line
    return None


@pytest.mark.feature("vox")
def test_mic_level(fm_tx):
    # fm_tx only puts the radio on the FM VFO at its lowest power: nothing here keys, and VOX stays off
    if "VOX" not in fm_tx.features():
        skip("not_built", "built without CONFIG_VOX")
    if features(fm_tx).get("vox.mic") != "1":
        skip("no_hw", "this radio doesn't read its mic level")
    with settings(fm_tx, vox=0):
        levels, end = [], time.monotonic() + 2.0
        while time.monotonic() < end:
            levels.append(as_int(features(fm_tx).get("vox.level"), -1))
            time.sleep(0.05)
        print(f"vox.level over 2 s: min {min(levels)}, max {max(levels)}, last {levels[-5:]}")
        assert all(0 <= x <= 100 for x in levels), levels
        line0 = _mic_meter_line(fm_tx)
        if line0 is not None:
            features(fm_tx)     # keeps the meter asked for (it stops after 1 s without a reader)
            time.sleep(0.5)
            features(fm_tx)
            line1 = _mic_meter_line(fm_tx)
            n0, n1 = (int(re.search(r" n (\d+)", x).group(1)) for x in (line0, line1))
            print(f"meter: {line0!r} -> {line1!r}")
            assert line1.endswith(" on"), f"the mic meter isn't running while vox.level is read: {line1}"
            assert n1 - n0 >= 30, f"only {n1 - n0} mic PCM halves in 0.5 s (100 a second expected): {line1}"
        fm_tx.link.beep("tot_warn")
        heard = []
        for _ in range(10):
            heard.append(as_int(features(fm_tx).get("vox.level"), -1))
            time.sleep(0.05)
        print(f"vox.level while a beep plays in the speaker: max {max(heard)} ({heard})")


@pytest.mark.feature("vox")
@pytest.mark.radio_tx
def test_vox_quiet(fm_tx):
    if "VOX" not in fm_tx.features():
        skip("not_built", "built without CONFIG_VOX")
    if fm_tx.view(["features"]).get("vox.mic") == "0":
        skip("no_hw", "this radio doesn't read its mic level, so VOX can't key")
    with settings(fm_tx, tot_s=5, vox_tail_ms=500, vox_level=5, vox=2):
        try:
            wait_features(fm_tx, lambda x: x.get("vox_on") == "1", 1.0, "VOX armed (vox_on)")
            seen, f = collect(fm_tx, "state", 5.0, sections=("core", "features"))
            keyed = f.get("vox_keyed")
            print(f"quiet: states {seen}, vox_keyed {keyed}")
            assert "tx" not in seen, f"VOX keyed with nobody talking (level 5): {seen}"
            fm_tx.link.beep("tot_warn")
            seen, f = collect(fm_tx, "state", 3.0, sections=("core", "features"))
            print(f"beep in the speaker: states {seen} (VOX {'keyed' if 'tx' in seen else 'did not key'})")
        finally:
            fm_tx.link.setting("vox", 0)
            fm_tx.wait_for(lambda x: x.get("state") != "tx", 3.0, what="VOX off, not transmitting")


@pytest.mark.feature("scan_location")
def test_location_scan_view(radio):
    """Read-only observability for an owner-driven location scan; no scan or GPS setting changes."""
    view = radio.view(["features"])
    if view.get("scan.location_built") != "1":
        skip("not_built", "location scanning is not built")
    assert view.get("truncated") != "1"
    assert view.get("scan.location") in ("0", "1")
    assert view.get("scan.location_waiting") in ("0", "1")
    assert 0 <= int(view["scan.location_zones"]) <= 68
