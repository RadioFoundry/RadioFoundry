# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The radio's position (docs/spec/position.md): the position service over the debug link, on the radio alone. Nothing
transmits.

The service is there for DMR GPS Info, LRRP, APRS or the GPS receiver, whichever is built, so these tests run on a
build without APRS too (the commercial variant): the pos.* keys and the position settings are in the aprs and aprs_set
view sections of every build with a position service.

- test_position_view: the keys answer.
- test_position_fixed_settings: a fixed position, the source and "Send in DMR calls" round-trip and are what a DMR
  report would carry; the ambiguity blurs it. Every setting is put back.
- test_position_settings_survive_restart (opt-in, --allow-reboot): they are back after a restart, on a build without
  APRS as on one with it.
- test_gps_power_switch: Settings > Location > GPS (debug link SETTING 37) switches the module and its receive path off
  and on again: pos.gps_on follows, no bytes arrive while off, sentences come back once on. Skips without a module.
- test_gps_satellites: the module sends GSA and GSV, which the satellite view (CONFIG_GPS_SKY) is drawn from: GSA's fix
  mode arrives without a fix, so this runs indoors. Skips without a module.
- test_gps_start_timing: turning the GPS off and on starts the timing of its first fix again (pos.gps_start). Skips
  on a build without CONFIG_BENCH_DIAG. The setting is put back.
- test_gps_systems: Settings > Location > Satellites (debug link SETTING 41) is stored and read back, and the module
  keeps sending after each choice. Skips on a build without CONFIG_BENCH_DIAG and on a radio without
  the setting. The setting is put back.
- test_gps_start_clean: no bytes lost to a full receive buffer since the start. Skips on a build without
  CONFIG_BENCH_DIAG and on boards that don't report it.
- test_gps_fix (--manual: the owner takes the radio where it sees the sky): the board GPS is heard and gets a fix.
- test_gps_status_icon: the status strip's GPS icon (ui.gps) is none without a module; with one it follows the fix
  while the setting is on, and is hollow while it is off. The setting is put back.
"""
import time

import pytest

from rfoundry_hil import as_int, skip

POS_AUTO, POS_FIXED = 0, 3
LAT, LON = 33.7490, -84.3880


def _pos(radio):
    v = radio.view(["aprs"])
    s = radio.view(["aprs_set"])
    # A section that outgrows a reply drops its last keys: the board GPS keys once went missing that way
    assert v.get("truncated") != "1" and s.get("truncated") != "1", "aprs or aprs_set outgrew a reply"
    v.update(s)
    if v.get("pos.built") != "1":
        skip("not_built", "no position service (needs CONFIG_GPS, CONFIG_APRS, CONFIG_DMR_LRRP, CONFIG_DMR_GPS or CONFIG_YSF)")
    return v


def _e7(v, k):
    """A coordinate key as 1e-7 degree (the settings are ints; pos.lat / pos.lon are degrees with 7 decimals)."""
    x = v.get(k, "0")
    return round(float(x) * 1e7) if "." in x else int(x)


def _restore(radio, before):
    radio.link.aprs_set("lat", _e7(before, "set.pos_lat"))
    radio.link.aprs_set("lon", _e7(before, "set.pos_lon"))
    radio.link.aprs_set("pos_src", as_int(before.get("set.aprs_pos_src"), 0))
    radio.link.aprs_set("dmr_gps", as_int(before.get("set.aprs_dmr_gps"), 0))
    radio.link.aprs_set("ambiguity", as_int(before.get("set.pos_ambiguity"), 0))


@pytest.mark.feature("position")
def test_position_view(radio):
    v = _pos(radio)
    for k in ("pos.host_built", "pos.src", "set.aprs_pos_src", "set.aprs_dmr_gps", "set.pos_ambiguity", "set.pos_lat",
              "set.pos_lon"):
        assert k in v, (k, v)
    assert v["pos.src"] in ("none", "gps", "host", "fixed"), v
    # The host half comes with APRS, the GPS keys with the GPS driver
    feats = radio.features()
    assert v["pos.host_built"] == ("1" if "APRS" in feats else "0"), v
    assert ("pos.gps_heard" in v) == ("GPS" in feats), v


@pytest.mark.feature("position")
@pytest.mark.feature("dmr_gps", optional=True)
@pytest.mark.feature("dmr_lrrp", optional=True)
def test_position_fixed_settings(radio):
    """A fixed position set over the debug link is the position in use (what GPS Info and LRRP send), with or without
    APRS in the build."""
    before = _pos(radio)
    try:
        radio.link.aprs_set("lat", LAT)
        radio.link.aprs_set("lon", LON)
        radio.link.aprs_set("pos_src", POS_FIXED)
        radio.link.aprs_set("dmr_gps", 1)
        radio.link.aprs_set("ambiguity", 0)
        v = _pos(radio)
        assert v["pos.src"] == "fixed", v
        assert abs(float(v["pos.lat"]) - LAT) < 2e-6 and abs(float(v["pos.lon"]) - LON) < 2e-6, v
        assert as_int(v["pos.err_m"]) == 200, v           # a typed position
        assert v["set.aprs_pos_src"] == str(POS_FIXED) and v["set.aprs_dmr_gps"] == "1", v
        assert _e7(v, "set.pos_lat") == round(LAT * 1e7) and _e7(v, "set.pos_lon") == round(LON * 1e7), v
        # Ambiguity 2: whole minutes, the middle of the cell, 1852 m
        radio.link.aprs_set("ambiguity", 2)
        v = _pos(radio)
        assert v["set.pos_ambiguity"] == "2" and as_int(v["pos.err_m"]) == 1852, v
        assert abs(float(v["pos.lat"]) - (33 + 44.5 / 60)) < 2e-6, v
        # Out of range values are refused and change nothing
        for field, bad in (("pos_src", 9), ("ambiguity", 5)):
            with pytest.raises(Exception):
                radio.link.aprs_set(field, bad)
        assert _pos(radio)["set.pos_ambiguity"] == "2"
    finally:
        _restore(radio, before)


@pytest.mark.feature("position")
@pytest.mark.reboot
def test_position_settings_survive_restart(radio):
    """The position settings are saved by the position service itself: back after a restart, APRS built or not."""
    before = _pos(radio)
    try:
        radio.link.aprs_set("lat", LAT)
        radio.link.aprs_set("lon", LON)
        radio.link.aprs_set("pos_src", POS_FIXED)
        radio.link.aprs_set("dmr_gps", 1)
        radio.wait_for(lambda s: s.get("settings.dirty") == "0", timeout=5.0, sections=("storage",),
                       what="settings saved")
        radio.link.reboot(0, radio.link.chip()["token"])
        radio.link.close()
        time.sleep(2.0)
        radio.reconnect(20.0)
        radio.wait_for(lambda c: c.get("state") is not None, timeout=5.0)
        v = _pos(radio)
        assert v["set.aprs_pos_src"] == str(POS_FIXED) and v["set.aprs_dmr_gps"] == "1", v
        assert _e7(v, "set.pos_lat") == round(LAT * 1e7) and _e7(v, "set.pos_lon") == round(LON * 1e7), v
        assert v["pos.src"] == "fixed", v
    finally:
        _restore(radio, before)


def _nmea(v):
    """pos.gps_nmea as (good, bad, bytes)."""
    return tuple(int(x) for x in v["pos.gps_nmea"].split("/"))


def _heard(radio):
    """The view on a radio whose module was heard, whatever the setting is now, or a skip."""
    v = _pos(radio)
    if "pos.gps_present" not in v:
        skip("not_built", "built without CONFIG_GPS")
    if v["pos.gps_present"] != "1":
        time.sleep(6)  # just started: the driver may still be listening
        v = _pos(radio)
        if v["pos.gps_present"] != "1":
            skip("no_hw", "no GPS module heard on this radio")
    return v


@pytest.mark.feature("gps")
def test_gps_power_switch(radio):
    """Settings > Location > GPS off powers the module down and stops its receive path, on brings both back (a board
    whose module shares a supply it can't cut stops the receive path only). The setting is put back."""
    v = _heard(radio)
    was_on = v["pos.gps_on"] == "1"
    try:
        radio.link.setting("gps", 0)
        v = radio.wait_for(lambda x: x.get("pos.gps_on") == "0", timeout=2.0, sections=("aprs", "aprs_set"),
                           what="GPS off")
        assert v["pos.gps_heard"] == "0", v
        b0 = _nmea(v)[2]
        time.sleep(3)
        assert _nmea(_pos(radio))[2] == b0, "bytes received with the GPS off"
        radio.link.setting("gps", 1)
        v = radio.wait_for(lambda x: x.get("pos.gps_on") == "1" and _nmea(x)[0] > 0 and _nmea(x)[2] > b0,
                           timeout=10.0, sections=("aprs", "aprs_set"), what="sentences again with the GPS on")
        good = _nmea(v)[0]
        radio.wait_for(lambda x: _nmea(x)[0] > good, timeout=5.0, sections=("aprs", "aprs_set"),
                       what="new valid sentences")
    finally:
        radio.link.setting("gps", 1 if was_on else 0)


@pytest.mark.feature("gps_sky")
def test_gps_satellites(radio):
    """The module's GSA reaches the satellite table: a fix mode of 1 to 3, with or without a fix. The setting is put
    back."""
    v = _heard(radio)
    if "pos.gps_sky" not in v:
        skip("not_built", "built without CONFIG_GPS_SKY")
    was_on = v["pos.gps_on"] == "1"
    try:
        radio.link.setting("gps", 1)
        radio.wait_for(lambda x: x["pos.gps_sky"].split("/")[0] in ("1", "2", "3"), timeout=10.0,
                       sections=("aprs", "aprs_set"), what="a GSA fix mode")
    finally:
        radio.link.setting("gps", 1 if was_on else 0)


@pytest.mark.feature("gps")
def test_gps_start_timing(radio):
    """Turning the GPS off and on starts the timing of the first fix again, and the module is heard within 10 s. The steps
    come in order. The setting is put back. On a board that can't cut the module's supply a fix may be there at once."""
    was_on = _heard(radio)["pos.gps_on"] == "1"
    try:
        radio.link.setting("gps", 0)
        time.sleep(2)
        radio.link.setting("gps", 1)
        v = radio.wait_for(lambda x: x["pos.gps_heard"] == "1", timeout=10.0, sections=("aprs", "aprs_set"),
                           what="the GPS heard again")
        if "pos.gps_start" not in v:  # the key is there only once the GPS was heard
            skip("not_built", "built without CONFIG_BENCH_DIAG")
        now, heard, signal, fix, _sats, _snr = (int(x) for x in v["pos.gps_start"].split("/"))
        assert heard <= now <= 12, v["pos.gps_start"]
        assert heard <= signal and heard <= fix, v["pos.gps_start"]
    finally:
        radio.link.setting("gps", 1 if was_on else 0)


@pytest.mark.feature("gps")
def test_gps_systems(radio):
    """Settings > Location > Satellites is stored and read back, and the module keeps talking after each choice. Whether
    it obeys shows only under the sky (Tools > Position, Sky). The setting is put back, "never picked" too."""
    v = _heard(radio)
    if "set.gps_systems" not in v:
        skip("not_built", "built without CONFIG_BENCH_DIAG, or this board's GPS has no choice of satellite systems")
    was, was_on = int(v["set.gps_systems"]), v["pos.gps_on"] == "1"
    try:
        radio.link.setting("gps", 1)
        radio.wait_for(lambda x: x["pos.gps_heard"] == "1", timeout=10.0, sections=("aprs", "aprs_set"),
                       what="the GPS heard")
        for which in (1, 2):
            radio.link.setting("gps_systems", which)
            time.sleep(4)  # the choice goes out on the second of the sentences the board names
            before = _pos(radio)
            assert before["set.gps_systems"] == str(which), before
            good, bad, _ = _nmea(before)
            time.sleep(3)
            good2, bad2, _ = _nmea(_pos(radio))
            assert good2 > good and bad2 == bad, f"{good}/{bad} then {good2}/{bad2} sentences"
    finally:
        radio.link.setting("gps_systems", was)
        radio.link.setting("gps", 1 if was_on else 0)


@pytest.mark.feature("gps")
def test_gps_start_clean(radio):
    """The receive buffer never filled: a start-up that keeps the GPS task off the CPU loses the module's greeting."""
    v = _heard(radio)
    if "pos.gps_errs" not in v:
        skip("not_built", "built without CONFIG_BENCH_DIAG, or the GPS driver doesn't report its errors by kind")
    lines, uart, dropped = (int(x) for x in v["pos.gps_errs"].split("/"))
    assert dropped == 0, f"{dropped} bytes lost to a full buffer ({lines} bad lines, {uart} flagged characters)"


@pytest.mark.feature("gps_icon")
def test_gps_status_icon(radio):
    """The status strip's GPS icon (ui.md 3, view key ui.gps: 0 none, 1 off, 2 searching, 3 a fix): none on a
    radio without a GPS whatever the setting; with one, searching or fixed as pos.gps_fix says while the setting is
    on, off within a second or two of it going off."""
    v = _pos(radio)
    if "pos.gps_present" not in v:
        skip("not_built", "built without CONFIG_GPS")
    if "ui.gps" not in radio.view(["link"]):
        skip("not_built", "firmware without the ui.gps view key")
    if v["pos.gps_present"] != "1":
        time.sleep(6)  # just started: the driver may still be listening
        v = _pos(radio)
    if v["pos.gps_present"] != "1":
        assert radio.view(["link"])["ui.gps"] == "0", "a GPS icon on a radio without a GPS"
        return
    was_on = v["pos.gps_on"] == "1"
    try:
        radio.link.setting("gps", 1)
        radio.wait_for(lambda x: x.get("ui.gps") in ("2", "3"), timeout=3.0, sections=("link",),
                           what="the GPS icon with the GPS on")
        fix = _pos(radio).get("pos.gps_fix") == "1"
        radio.wait_for(lambda x: x.get("ui.gps") == ("3" if fix else "2"), timeout=3.0, sections=("link",),
                           what="the icon as the fix says")
        radio.link.setting("gps", 0)
        radio.wait_for(lambda x: x.get("ui.gps") == "1", timeout=3.0, sections=("link",),
                           what="the hollow icon with the GPS off")
    finally:
        radio.link.setting("gps", 1 if was_on else 0)


@pytest.mark.feature("gps", owner="take the radio where it sees the sky, Settings > Location > GPS on, and wait for "
                                  "a fix (Tools > Position)")
@pytest.mark.manual
def test_gps_fix(radio):
    """The board GPS is heard and has a fix; with the source on Auto it is the position in use."""
    v = _pos(radio)
    if "pos.gps_heard" not in v:
        skip("not_built", "built without CONFIG_GPS")
    before = v
    try:
        radio.link.aprs_set("pos_src", POS_AUTO)
        v = radio.wait_for(lambda x: x.get("pos.gps_fix") == "1", timeout=180.0, sections=("aprs", "aprs_set"),
                           what="a GPS fix")
        assert v["pos.gps_heard"] == "1" and as_int(v["pos.gps_sats"]) >= 3, v
        assert v["pos.src"] == "gps" and as_int(v["pos.err_m"]) == 20, v
    finally:
        radio.link.aprs_set("pos_src", as_int(before.get("set.aprs_pos_src"), 0))
