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
