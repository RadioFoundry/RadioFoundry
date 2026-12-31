# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""hil_zone.plan on images made with tools/cps_client.py, no radio: the HIL zone added after the user's zones, the
user's zones and channels unchanged, a second plan over its result changing nothing, an option change rewriting only
that channel, and the codeplugs that can't take one. tools/ci.sh runs these."""
import os
import sys

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools"))
import cps_client  # noqa: E402
import hil_zone  # noqa: E402

OPTS = {"--dmr-freq": 438.5, "--fm-mhz": 438.5, "--dmr-cc": 1, "--outbound-mhz": None, "--split-tx-mhz": None}


def user_codeplug():
    img = bytearray(b"\xff" * cps_client.IMAGE_SIZE)
    return cps_client.make_test_codeplug(img, 438.75, 9, 1, zone2=True)


def wanted(keys, opts=OPTS):
    s = hil_zone.specs(opts.get)
    return {k: s[k] for k in keys}


def user_part(img):
    """The user's zones and every channel not named HIL"""
    zones = [z for z in cps_client.zones(img) if z[1] != hil_zone.ZONE_NAME]
    chans = {n: cps_client.decode_channel(img, n) for n in range(1, hil_zone.CHANNELS + 1) if hil_zone._used(img, n)}
    return zones, {n: c for n, c in chans.items() if not hil_zone.harness_channel(c["name"])}


def test_added_after_the_users_zones():
    img = user_codeplug()
    before = user_part(img)
    slot, pos = hil_zone.plan(img, wanted(["dmr", "watch"]))
    assert slot == 2 and hil_zone.zone_index(img, slot) == 2      # after zones 0 and 1: their numbers stay
    assert pos == {"dmr": 0, "watch": 1}
    assert user_part(img) == before
    members = next(m for s, name, m in cps_client.zones(img) if name == hil_zone.ZONE_NAME)
    assert members == [1024, 1023]
    dmr = cps_client.decode_channel(img, 1024)
    assert dmr == {"name": "HIL DMR", "rx_hz": 438500000, "tx_hz": 438500000}
    assert cps_client.channel_dmr(img, 1024)[:2] == (True, 1)
    assert img[cps_client.channel_addr(1023)[1] + 0x33] & hil_zone.FLAG_RX_ONLY


def test_second_plan_changes_nothing():
    img = user_codeplug()
    hil_zone.plan(img, wanted(["dmr", "watch"]))
    again = bytearray(img)
    assert hil_zone.plan(again, wanted(["dmr", "watch"])) == hil_zone.plan(bytearray(img), wanted(["dmr", "watch"]))
    assert again == img
    # Another run's selection keeps the zone's channels and appends its own
    _, pos = hil_zone.plan(again, wanted(["fm"]))
    assert pos == {"fm": 2}
    unchanged = bytearray(again)
    hil_zone.plan(unchanged, wanted(["dmr"]))
    assert unchanged == again


def test_option_change_rewrites_that_channel():
    img = user_codeplug()
    hil_zone.plan(img, wanted(["dmr", "fm"]))
    moved = bytearray(img)
    hil_zone.plan(moved, wanted(["dmr", "fm"], dict(OPTS, **{"--dmr-freq": 438.25})))
    diff = [a for a in range(len(img)) if img[a] != moved[a]]
    _, rec = cps_client.channel_addr(1024)
    assert diff and all(rec <= a < rec + cps_client.CHANNEL_SIZE for a in diff)


def test_no_zones_refused():
    img = bytearray(b"\xff" * cps_client.IMAGE_SIZE)
    with pytest.raises(hil_zone.PlanError):
        hil_zone.plan(img, wanted(["dmr"]))


def test_missing_option_is_a_reason():
    s = hil_zone.specs(dict(OPTS, **{"--fm-mhz": None}).get)
    assert isinstance(s["fm"], str) and isinstance(s["dmr_duplex"], str) and isinstance(s["dmr"], tuple)


def test_receive_tone_channel():
    img = user_codeplug()
    _, pos = hil_zone.plan(img, wanted(["dmr", "fm_tone"]))
    _, a = cps_client.channel_addr(1023)
    assert pos == {"dmr": 0, "fm_tone": 1}
    assert cps_client.channel_dmr(img, 1023)[0] is False
    assert img[a + cps_client.CH_RX_TONE:a + cps_client.CH_RX_TONE + 2] == (0x2336).to_bytes(2, "little")
    assert img[a + 0x33] & hil_zone.FLAG_RX_ONLY


def test_channels_past_the_end_not_taken():
    img = user_codeplug()
    bank8, _ = cps_client.channel_addr(1024)
    hil_zone.plan(img, wanted(["dmr"]), end=bank8)
    members = next(m for s, name, m in cps_client.zones(img) if name == hil_zone.ZONE_NAME)
    assert members == [896]     # the last channel of bank 7


def hil_codeplug():
    img = user_codeplug()
    lo, hi = cps_client.SETTINGS_AREA
    img[lo:hi] = hil_zone.area_build(b"RFKV\x01\x10" + bytes(10) + b"\xff" * (hi - lo - 16), {0x0010: b"\x01"})
    assert cps_client.area_state(img[lo:hi]) == "valid"
    hil_zone.plan(img, wanted(["dmr", "watch"]))
    return img


def test_edit_of_a_hil_channel_and_its_tag_is_allowed_and_undone():
    before = hil_codeplug()
    lo, hi = cps_client.SETTINGS_AREA
    edited = bytearray(before)
    cps_client.set_channel_tx(edited, 1024, 438_750_000)
    entries = hil_zone.area_entries(edited[lo:hi])
    entries[hil_zone.KEY_CH_TAG + 1024 - 1] = b"\x02\xff"
    edited[lo:hi] = hil_zone.area_build(edited[lo:hi], entries)
    assert hil_zone.check_edit(before, edited) == []
    # The radio changed a setting of its own meanwhile: the undo keeps it
    now = bytearray(edited)
    entries = hil_zone.area_entries(now[lo:hi])
    entries[0x0010] = b"\x02"
    now[lo:hi] = hil_zone.area_build(now[lo:hi], entries)
    out = hil_zone.undo(now, before, edited)
    assert hil_zone.area_entries(out[lo:hi]) == {0x0010: b"\x02"}
    assert bytes(out[:lo]) == bytes(before[:lo]) and bytes(out[hi:]) == bytes(before[hi:])


def test_edit_of_the_users_entries_is_refused():
    before = hil_codeplug()
    lo, hi = cps_client.SETTINGS_AREA
    edited = bytearray(before)
    cps_client.set_channel_tx(edited, 1, 438_250_000)          # a channel of the user's
    assert any("channel 1 " in p for p in hil_zone.check_edit(before, edited))
    edited = bytearray(before)
    entries = hil_zone.area_entries(edited[lo:hi])
    entries[0x0010] = b"\x05"                                  # a setting of the user's
    edited[lo:hi] = hil_zone.area_build(edited[lo:hi], entries)
    assert any("0x0010" in p for p in hil_zone.check_edit(before, edited))


def test_scratch_zone_of_new_hil_channels_is_allowed_and_undone():
    before = hil_codeplug()
    edited = bytearray(before)
    rec = cps_client._channel_record("", 438_500_000, 438_500_000, False)
    slot, numbers = hil_zone.scratch_zone(edited, "HIL every mode", [("HIL mix FM", rec), ("HIL mix DMR", rec)])
    assert slot == 3 and numbers == [1022, 1021]          # after the last zone; below the HIL zone's channels
    assert cps_client.zones(edited)[-1] == (3, "HIL every mode", [1022, 1021])
    assert hil_zone.check_edit(before, edited) == []
    assert hil_zone.undo(edited, before, edited) == before


def test_scratch_zone_names_must_be_declared():
    img = hil_codeplug()
    for zone, ch in (("Mix", "HIL mix FM"), ("HIL North", "HIL mix FM"), ("HIL every mode", "HIL North")):
        with pytest.raises(AssertionError):
            hil_zone.scratch_zone(img, zone, [(ch, bytes(cps_client.CHANNEL_SIZE))])


def test_leftovers_of_a_stopped_edit_removed():
    clean = hil_codeplug()
    img = bytearray(clean)
    rec = cps_client._channel_record("", 438_500_000, 438_500_000, False)
    hil_zone.scratch_zone(img, "HIL every mode", [("HIL mix FM", rec)])
    lo, hi = cps_client.SETTINGS_AREA
    entries = hil_zone.area_entries(img[lo:hi])
    entries[hil_zone.KEY_CH_TAG + 1024 - 1] = b"\x02\xff"
    img[lo:hi] = hil_zone.area_build(img[lo:hi], entries)
    gone = hil_zone.leftovers(img)
    assert gone == ["zone 'HIL every mode'", "channel 1022", "tag of channel 1024"]
    assert cps_client.zones(img) == cps_client.zones(clean) and hil_zone.leftovers(img) == []
    assert hil_zone.area_entries(img[lo:hi]) == {0x0010: b"\x01"}
    assert hil_zone.check_edit(clean, img) == []


# --- The harness's names, matched exactly: a user's entries that only start with "HIL" stay the user's ---

def set_zone(img, slot, name, numbers):
    """A zone of the user's in slot: name, the numbers listed (used or not)"""
    _, size = hil_zone._zone_size(img)
    a = cps_client.ZONE_DATA + slot * size
    rec = name.encode("ascii").ljust(16, b"\xff") + b"".join(n.to_bytes(2, "little") for n in numbers)
    img[a:a + size] = rec.ljust(size, b"\0")
    img[cps_client.ZONE_BITMAP + slot // 8] |= 1 << (slot % 8)


def set_channel(img, n, name, hz=438_500_000):
    _, a = cps_client.channel_addr(n)
    img[a:a + cps_client.CHANNEL_SIZE] = cps_client._channel_record("", hz, hz, False)
    cps_client.set_channel_name(img, n, name)
    hil_zone._set_used(img, n)


def set_entries(img, **changes):
    lo, hi = cps_client.SETTINGS_AREA
    entries = hil_zone.area_entries(img[lo:hi])
    for k, v in changes.items():
        entries[int(k[1:], 16)] = v
    img[lo:hi] = hil_zone.area_build(img[lo:hi], entries)


def test_users_hil_like_names_stay():
    """A user's channel "HIL North" outside any zone and a zone "HILLTOP": not the harness's, so leftovers keeps
    them and an edit of either is refused"""
    clean = hil_codeplug()
    set_channel(clean, 900, "HIL North")
    set_zone(clean, 3, "HILLTOP", [1])
    img = bytearray(clean)
    assert hil_zone.leftovers(img) == [] and img == clean
    edited = bytearray(clean)
    cps_client.set_channel_tx(edited, 900, 438_750_000)
    assert any("channel 900 " in p for p in hil_zone.check_edit(clean, edited))
    edited = bytearray(clean)
    set_zone(edited, 3, "HILLTOP", [1, 2])
    assert any("zone 3 " in p for p in hil_zone.check_edit(clean, edited))
    # A scratch zone goes after HILLTOP, and its channels and the plan's skip the user's HIL North
    edited = bytearray(clean)
    rec = cps_client._channel_record("", 438_500_000, 438_500_000, False)
    slot, numbers = hil_zone.scratch_zone(edited, "HIL roam", [("HIL roam bench", rec)])
    assert slot == 4 and 900 not in numbers and hil_zone.check_edit(clean, edited) == []


def test_imported_hil_zone_is_the_harness():
    """A zone share import of the HIL zone on a radio that has one is named "HIL 2": the harness's"""
    assert hil_zone.harness_zone("HIL 2") and hil_zone.harness_zone("HIL")
    assert not hil_zone.harness_zone("HILLTOP") and not hil_zone.harness_zone("HIL North")
    clean = hil_codeplug()
    img = bytearray(clean)
    set_zone(img, 3, "HIL 2", [1024])
    assert hil_zone.check_edit(clean, img) == []
    assert hil_zone.leftovers(img) == ["zone 'HIL 2'"]


def test_stale_entries_of_a_users_zone_not_taken():
    """A user's zone that still lists free channel numbers (1024, 1022): neither the plan nor a scratch zone takes
    them, or the harness's channel would turn up in that zone"""
    img = user_codeplug()
    set_zone(img, 1, "Two", [1, 1024, 1022])
    _, pos = hil_zone.plan(img, wanted(["dmr", "watch"]))
    members = next(m for s, name, m in cps_client.zones(img) if name == hil_zone.ZONE_NAME)
    assert members == [1023, 1021]
    rec = cps_client._channel_record("", 438_500_000, 438_500_000, False)
    _, numbers = hil_zone.scratch_zone(img, "HIL every mode", [("HIL mix FM", rec)])
    assert numbers == [1020]


def test_renamed_member_dropped():
    """A test stopped with the HIL DMR channel renamed ("HIL renamed"): leftovers frees it and the plan makes a
    new HIL DMR channel in its place in the zone, so the zone doesn't grow run by run"""
    img = hil_codeplug()
    cps_client.set_channel_name(img, 1024, "HIL renamed")
    assert hil_zone.leftovers(img) == ["channel 1024"]
    hil_zone.plan(img, wanted(["dmr", "watch"]))
    members = next(m for s, name, m in cps_client.zones(img) if name == hil_zone.ZONE_NAME)
    assert members == [1023, 1024] and cps_client.decode_channel(img, 1024)["name"] == "HIL DMR"
    # The plan alone drops a member not named as a spec
    img = hil_codeplug()
    cps_client.set_channel_name(img, 1024, "HIL TFTP")
    hil_zone.plan(img, wanted(["watch"]))
    assert next(m for s, name, m in cps_client.zones(img) if name == hil_zone.ZONE_NAME) == [1023]


def test_leftovers_take_the_radio_wide_entries_an_edit_added():
    """What a stopped P25 trunk edit and NXDN edit leave in the settings area: the harness's system and its entries,
    the tags of the HIL channel and of a freed scratch channel, and the NXDN unit ID record beside the harness's NXDN
    tag. A system and entries of the user's, and the user's own unit ID record, stay."""
    clean = hil_codeplug()
    user_system = bytes([3, 2, 0, 5]) + bytes(8) + b"Metro".ljust(16, b"\0") + bytes(10)
    set_entries(clean, k0100=user_system, k0200=bytes([0, 0, 0, 1]) + bytes(10))
    img = bytearray(clean)
    hil_system = bytes([3, 2, 0, 5]) + bytes(8) + b"HIL P25T".ljust(16, b"\0") + bytes(10)
    rec = cps_client._channel_record("", 438_500_000, 438_500_000, False)
    hil_zone.scratch_zone(img, "HIL every mode", [("HIL mix NXDN", rec)])
    set_entries(img, k0101=hil_system, k0201=bytes([1, 0, 0, 1]) + bytes(10), k0202=bytes([1, 2, 1, 0]) + bytes(18),
                k07ff=bytes([5, 1, 0, 0, 1, 0]), k07fd=bytes([4, 0xFF, 0, 0, 0]),
                k0a04=hil_zone.HARNESS_RADIO_WIDE[0x0A04])
    gone = hil_zone.leftovers(img)
    assert gone == ["zone 'HIL every mode'", "channel 1022", "tag of channel 1024", "tag of channel 1022",
                    "system 1", "system entry 1", "system entry 2", "radio-wide record 0x0a04"]
    lo, hi = cps_client.SETTINGS_AREA
    assert bytes(img[lo:hi]) == bytes(clean[lo:hi]) and cps_client.zones(img) == cps_client.zones(clean)
    assert hil_zone.leftovers(img) == []
    # The same unit ID value with no harness NXDN tag beside it is the user's
    set_entries(clean, k0a04=hil_zone.HARNESS_RADIO_WIDE[0x0A04])
    img = bytearray(clean)
    assert hil_zone.leftovers(img) == [] and img == clean


def test_nxdn_edit_keeps_the_users_unit_id():
    """make_nxdn on the HIL DMR channel: with no radio-wide NXDN record it adds the harness's (taken back by the
    undo); with one of the user's it leaves that as it is, so the edit check passes either way"""
    from test_nxdn import KEY_UNIT, make_nxdn
    lo, hi = cps_client.SETTINGS_AREA
    for user in (None, (777).to_bytes(2, "little")):
        before = hil_codeplug()
        if user:
            set_entries(before, k0a04=user)
        edited = bytearray(before)
        make_nxdn(edited, 1024)
        assert hil_zone.check_edit(before, edited) == []
        unit = hil_zone.area_entries(edited[lo:hi])[KEY_UNIT]
        assert unit == (user or hil_zone.HARNESS_RADIO_WIDE[KEY_UNIT])
        assert hil_zone.undo(edited, before, edited) == before


def test_scan_bench_zone_is_allowed_and_undone():
    import scan_bench
    before = hil_codeplug()
    edited = bytearray(before)
    modes = scan_bench.MODES + ("ysf",)
    plan = scan_bench.bench_plan(before, [438_000_000 + 25_000 * k for k in range(len(modes))], modes)
    slot = scan_bench.make_bench_zone(edited, plan)
    assert cps_client.zones(edited)[-1] == (slot, scan_bench.ZONE_NAME, [n for n, _, _ in plan])
    assert hil_zone.check_edit(before, edited) == []
    assert hil_zone.undo(edited, before, edited) == before


def test_scan_bench_first_visit():
    from scan_bench import first_visit
    def t(ms, *trace):
        return {"ms": ms, "trace": trace}
    assert first_visit(t(150, ("l", 100), ("h", 150)))
    assert first_visit(t(700, ("l", -100), ("-", 50), ("l", 650), ("h", 700)))       # under way when the carrier came
    assert not first_visit(t(700, ("l", 10), ("-", 160), ("l", 650), ("h", 700)))    # a whole stop passed it by
    assert not first_visit(t(None, ("l", 10), ("-", 160)))


def test_scan_bench_unseen_stops():
    from scan_bench import first_visit, unseen_stops
    # (pos, phase, since, the poll's time, steps, holds): four steps between two polls, over the zone's end
    prev, v = (3, "listen", 900, 1000, 10, 0), (2, "listen", 1190, 1200, 14, 0)
    assert [e[0] for e in unseen_stops(prev, v, 5)] == [4, 0, 1]
    assert all(1000 < e[2] < 1190 and e[1] == "listen" for e in unseen_stops(prev, v, 5))
    # A default build counts a step per change of position it saw: the positions passed over say the rest
    assert [e[0] for e in unseen_stops(prev, v[:4] + (11, 0), 5)] == [4, 0, 1]
    assert unseen_stops(prev, (4, "listen", 1100, 1200, 11, 0), 5) == []        # the next stop: none between
    assert unseen_stops(prev, (3, "probe", 1100, 1200, 10, 0), 5) == []         # the same stop
    assert unseen_stops(prev, v, None) == []                                    # parked
    # Why it matters: the call's channel passed by between two polls, then held a round later
    assert not first_visit({"ms": 700, "trace": [("l", 40), ("-", 90), ("l", 650), ("h", 700)]})


def test_scan_bench_failed_job_is_no_call():
    import scan_bench

    class Job:
        lines, returncode = ["no modem\n"], 1

        def wait(self, timeout):
            return self.returncode
    with pytest.raises(scan_bench.RigError, match="no modem"):
        scan_bench.finish(Job(), 1)
    Job.returncode = 0
    scan_bench.finish(Job(), 1)

    class Signals:
        def key(self, mode, mhz):
            raise scan_bench.RigError("busy")
    with pytest.raises(scan_bench.BenchCallError, match="busy"):        # refused: sent again by the caller
        scan_bench.trial(None, Signals(), 0, "dmr", 438_500_000, 4.0)


def test_scan_bench_port_lock_by_any_name(tmp_path, monkeypatch):
    import scan_bench
    monkeypatch.setenv("XDG_RUNTIME_DIR", str(tmp_path))
    port, link = tmp_path / "ttyACM7", tmp_path / "by-id-radio"
    port.touch()
    link.symlink_to(port)
    with scan_bench.port_lock(str(port)):
        with pytest.raises(scan_bench.SetupError):
            with scan_bench.port_lock(str(link)):
                pass


def test_scan_tune_dwell_not_under_the_settle(monkeypatch):
    sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools", "bench"))
    import scan_tune
    ran = []

    class Bench:
        def timing(self, label, modes, reps, levers=None):
            ran.append(levers["dwell"])
            return []
    monkeypatch.setattr(scan_tune.sb, "clean", lambda rows: True)       # every set passes: down to the floor
    base = dict(scan_tune.DEFAULT, settle=40)
    least, _ = scan_tune.home(Bench(), "dwell", "fm", 1, base, 60, lambda *a: None)
    assert least == 40 and min(ran) == 40


def test_scan_bench_air_calls():
    """P25 and NXDN name their air, so a bench modem that sends only airs takes them, and NXDN has its own pulse"""
    import scan_bench
    import test_nxdn
    sent = []

    class Bench:
        power_dbm = None

        def tx_start(self, mode, freq, program, **fields):
            sent.append(fields)
    s = scan_bench.Signals(Bench(), 4.0, None, fm_signal="carrier")
    s.p25 = s.nxdn = (4, b"\0")
    for mode in ("p25", "nxdn"):
        s._key(mode, 438.5)
    assert [f["air"] for f in sent] == ["p25", "nxdn"]
    assert sent[1]["shape"] == test_nxdn.SHAPE


def test_scan_bench_4fsk_calls_fit_the_request(tmp_path):
    """The bench board takes FSK4_HEX_MAX symbols in a request: a longer call repeats, for about the length asked"""
    import scan_bench
    import test_nxdn
    sent = {}

    class Bench:
        power_dbm = None

        def tx_start(self, mode, freq, program, **fields):
            sent[fields["air"]] = fields
    s = scan_bench.Signals(Bench(), 4.0, str(tmp_path), fm_signal="carrier")
    s.callsign = "N0CALL"
    for mode in ("p25", "nxdn", "ysf"):
        s._key(mode, 438.5)
        f = sent[mode]
        assert f["symbols"] <= test_nxdn.FSK4_HEX_MAX and len(f["hex"]) * 2 >= f["symbols"]
        assert 3.0 <= f["symbols"] * f.get("repeat", 1) / f.get("baud", 4800) <= 5.0, mode


def test_scan_bench_span_is_the_whole_overlap():
    import types
    import scan_bench
    radio = types.SimpleNamespace(bands=lambda: "136000000-174000000,400000000-480000000")
    bench = types.SimpleNamespace(_api_info=lambda: {"window": {"lo": 430.0, "hi": 450.0, "tx_lo": 0, "tx_hi": 0}})
    assert scan_bench.bench_span(radio, bench) == (430.0, 450.0)


def test_scan_bench_vfo_split_put_back(monkeypatch):
    """The radio's VFO on a repeater keeps its TX frequency through the bench's own use of the VFO"""
    import contextlib
    import types
    import scan_bench
    monkeypatch.setattr(scan_bench.time, "sleep", lambda s: None)
    vfo = {"rx_hz": "442000000", "tx_hz": "447000000", "mode": "dmr", "rssi_dbm": "-120", "noise": "10"}
    found = dict(vfo)

    def vfo_set(hz, tx_hz=None):        # as the debug link's: simplex without a TX frequency
        vfo.update(rx_hz=str(hz), tx_hz=str(tx_hz or hz))
    link = types.SimpleNamespace(vfo=lambda on: None, vfo_set=vfo_set, dmr_fields=lambda mode: vfo.update(mode=mode))
    radio = types.SimpleNamespace(link=link, core=lambda: dict(vfo), leave_vfo=lambda: None)
    scan_bench.quiet_levels(radio, [438_500_000], reads=1)
    assert vfo == found

    req = types.SimpleNamespace(replies=[], stamps=[], done=types.SimpleNamespace(is_set=lambda: False))
    job = types.SimpleNamespace(req=req, wait=lambda timeout: None)
    signals = types.SimpleNamespace(onset={}, key=lambda m, mhz: (job, 0.0, None), ended=lambda m, mhz: None)
    bench = types.SimpleNamespace(lease=contextlib.nullcontext)
    run = scan_bench.Bench(radio, bench, signals, [(1, "fm", 438_500_000)], say=lambda *a: None)
    run.onsets(["fm"], 5, reps=1)
    assert vfo == found and "fm" in signals.onset


def test_scan_bench_lease_covers_the_set():
    import contextlib
    import types
    import scan_bench
    asked = []

    @contextlib.contextmanager
    def lease():
        asked.append(bench.lease_max)
        yield
    bench = types.SimpleNamespace(lease_max=300, lease=lease)
    for seconds in (60, 840):       # a short set keeps the run's own limit
        with scan_bench.lease_for(bench, seconds):
            pass
    assert asked == [300, 840] and bench.lease_max == 300


def test_scan_bench_leaves_out_what_the_bench_cannot_send():
    import types
    import scan_bench
    modes = ["fm", "dmr", "p25", "nxdn"]

    def left(**signal):
        return scan_bench.sendable(types.SimpleNamespace(_api_info=lambda: {"signal_modes": signal}), modes)
    assert left(tx=["fm"]) == ["fm", "dmr"]
    assert left(tx=["fm", "fsk4"]) == modes
    assert left(tx=["fm", "fsk4"], tx_air=["p25"]) == ["fm", "dmr", "p25"]


def test_scan_bench_every_rx_start_is_kept():
    import types
    import scan_bench
    views = iter([{"scan.timing": "0"}] + [{"bench.rx_ms": str(ms)} for ms in (100, 500, 500, 900)])
    radio = types.SimpleNamespace(link=types.SimpleNamespace(view=lambda sections: next(views)))
    w = scan_bench.Watcher(radio)
    for _ in range(4):
        w.read()
    assert w.rx_starts == [100, 500, 900]


def test_tone_burst_channel():
    img = user_codeplug()
    _, pos = hil_zone.plan(img, wanted(["fm", "fm_burst"]))
    _, plain = cps_client.channel_addr(1024)
    _, burst = cps_client.channel_addr(1023)
    assert pos == {"fm": 0, "fm_burst": 1}
    assert img[burst + hil_zone.CH_SFR_B] not in (0xFF,) and img[burst + hil_zone.CH_SFR_B] & hil_zone.SFRB_TONE_BURST
    assert img[plain + hil_zone.CH_SFR_B] == 0xFF or not img[plain + hil_zone.CH_SFR_B] & hil_zone.SFRB_TONE_BURST
    assert not img[burst + 0x33] & hil_zone.FLAG_RX_ONLY
