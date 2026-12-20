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
    return zones, {n: c for n, c in chans.items() if not c["name"].startswith("HIL ")}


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
