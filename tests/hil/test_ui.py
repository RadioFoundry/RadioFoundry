# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The UI driven by injected keys over the debug link (docs/spec/ui.md): channel up / down on Home, the Hub and its
destinations, Quick settings, type-to-find, the key lock, long BACK = Home from anywhere, the diagnostics page,
screenshots that change with the screen.

The checks read the UI's state from the link section (ui.screen, ui.depth, ui.focus, ui.locked, ui.query, ui.toast)
rather than from pixels, so they hold on any display; the screenshots are kept for a person to look at. The same
key sequences run on the host in tests/host/uiFlowTest.c (every display class and key map), so a failure here that
the host test doesn't show points at the radio side (input, link, display), not the UI logic."""
import os
import time

import pytest

from hil_config import rig
from rfoundry_hil import HIL_SMS_PREFIX, LONG, as_int, bench_sms, skip, skip_if
from rfoundry_debug import DOWN, SFR_ROLES, UP


def diff_fraction(a, b):
    n = min(len(a), len(b)) // 2
    return sum(1 for i in range(0, n * 2, 2) if a[i:i + 2] != b[i:i + 2]) / max(1, n)


def ui(r):
    return r.view(["link"])


def wait_screen(r, name, what=None):
    return r.wait_for(lambda v: v.get("ui.screen") == name, sections=("link",), what=what or f"screen {name}")


@pytest.fixture
def home(radio):
    radio.ensure_awake()
    radio.unlock()
    if radio.screen() == "hotspot":
        skip("state", "the radio is in hotspot mode")
    if radio.screen() != "home":
        radio.press("back", LONG)
    wait_screen(radio, "home", "Home")
    if radio.core().get("vfo") == "1":
        radio.link.vfo(False)
        radio.wait_for(lambda v: v.get("vfo") == "0", what="VFO off")
    yield radio
    # Leave the radio on Home with the keys unlocked whatever the test did; go_home, not a held Back, which on Home
    # locks the keys on a board with lock_on_back
    radio.go_home()


@pytest.mark.feature("ui_navigation")
def test_keys_move_the_channel(home):
    r = home
    v = r.core()
    if int(v["zone_size"]) < 2:
        skip("state", "the zone has one channel")
    pos = int(v["zone_pos"])
    r.press("up")
    v1 = r.wait_for(lambda x: x["zone_pos"] != str(pos), what="channel change on UP")
    r.press("down")
    r.wait_for(lambda x: x["zone_pos"] == str(pos), what="back on DOWN")
    assert v1["channel_number"] != v["channel_number"] or v1["rx_hz"] != v["rx_hz"]


@pytest.mark.feature("ui_navigation")
def test_hub_and_back(home):
    """OK opens the Hub (seven destinations, numbered); a digit opens one; BACK goes up one level; long BACK goes Home
    from any depth (information-architecture.md, key meanings). A radio without a CONTEXT key has Last caller first,
    number 0; the others keep their numbers."""
    r = home
    r.press("ok")
    s = wait_screen(r, "hub", "the Hub on OK")
    assert s["ui.depth"] == "1" and s["ui.count"] in ("7", "8"), s
    r.press("1")
    s = wait_screen(r, "contacts", "Contacts on 1")
    assert s["ui.depth"] == "2"
    r.press("back")
    wait_screen(r, "hub", "BACK goes up to the Hub")
    if "UI_SETTINGS" in r.features():
        r.press("7")
        wait_screen(r, "settings", "Settings on 7")
        r.press("2")
        wait_screen(r, "group", "a settings group on 2")
    else:
        # Built without the Settings menu: depth 2 through Contacts again
        r.press("1")
        wait_screen(r, "contacts", "Contacts on 1")
    r.press("back", LONG)
    s = wait_screen(r, "home", "long BACK goes Home")
    assert s["ui.depth"] == "0"


@pytest.mark.feature("ui_navigation")
def test_quick_settings_open_and_close(home, shots):
    """QUICK opens the tile grid, a second QUICK or BACK closes it. Screenshots go through Radio.shot_until: a capture
    freezes the UI's redraws for a moment, so one taken right after a key can still show the old screen."""
    r = home
    _, before = r.shot_until(lambda d: True, what="Home")
    r.press("quick")
    s = wait_screen(r, "quick", "Quick settings open")
    assert s["ui.depth"] == "1"
    info, opened = r.shot_until(lambda d: diff_fraction(before, d) > 0.10, what="Quick settings drawn")
    r.save_screenshot(f"{shots}/ui_quick.png", data=opened, info=info)
    r.press("back")
    wait_screen(r, "home", "BACK closes Quick settings")
    r.press("quick")
    wait_screen(r, "quick", "Quick settings again")
    r.press("quick")
    wait_screen(r, "home", "QUICK closes Quick settings")


@pytest.mark.feature("ui_navigation")
def test_find_by_digits(home, shots):
    """Digits on Home start type-to-find (task-flows.md: find a contact by name with the keypad letters)."""
    r = home
    for k in "563":
        r.press(k)
    wait_screen(r, "find", "Find on a digit")
    # The screen opens on the first digit; a slow radio may not have applied the last one yet
    s = r.wait_for(lambda v: v.get("ui.query") == "563", sections=("link",), what="the query 563")
    assert s["ui.screen"] == "find", s
    info, data = r.shot_until(lambda d: True, what="Find")
    r.save_screenshot(f"{shots}/ui_find.png", data=data, info=info)
    r.press("back")
    r.wait_for(lambda v: v.get("ui.screen") in ("home", "find") and v.get("ui.query", "") != "563",
               sections=("link",), what="BACK edits the query or leaves")
    r.press("back", LONG)
    wait_screen(r, "home")


@pytest.mark.feature("key_lock")
def test_key_lock(home):
    """Long QUICK locks the keys; while locked, a key only explains how to unlock; long QUICK unlocks."""
    r = home
    if r.unlock_key() != "quick":
        skip("no_hw", "the radio has no QUICK key: a side key set to key lock locks it")
    r.press("quick", LONG)
    r.wait_for(lambda v: v.get("ui.locked") == "1", sections=("link",), what="keys locked")
    r.press("ok")
    s = ui(r)
    assert s["ui.screen"] == "home", "a locked radio opened a screen"
    assert "unlock" in s.get("ui.toast", ""), s
    r.press("quick", LONG)
    r.wait_for(lambda v: v.get("ui.locked") == "0", sections=("link",), what="keys unlocked")


@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("ui_navigation")
@pytest.mark.needs_switch("DMR")
def test_talk_target_picker_on_long_context(home):
    """Long # opens the talk target picker on a DMR channel (Recent is Hub 3)."""
    r = dmr_home(home)
    r.press("context", LONG)
    wait_screen(r, "picker", "talk target picker on long #")
    r.press("back")
    wait_screen(r, "home")


@pytest.mark.feature("ui_navigation")
def test_recent_from_the_hub(home):
    r = home
    r.press("ok")
    wait_screen(r, "hub")
    r.press("3")
    wait_screen(r, "recent", "Recent on 3")
    r.press("back", LONG)
    wait_screen(r, "home")


@pytest.mark.feature("channel_list")
@pytest.mark.needs_switch("CHANNEL_LIST")
def test_zones_and_channels_lists(home):
    """Hub 4 lists the VFO and the zones, hub 5 every channel by number; OK on a channel opens its settings page."""
    r = home
    if "CHANNEL_LIST" not in r.features():
        skip("not_built", "built without CONFIG_CHANNEL_LIST: no Zones or Channels list")
    r.press("ok")
    wait_screen(r, "hub")
    r.press("4")
    s = wait_screen(r, "zones", "Zones on 4")
    assert as_int(s.get("ui.count")) >= 2, s			# the VFO and at least one zone
    r.press("back")
    wait_screen(r, "hub")
    r.press("5")
    s = wait_screen(r, "channels", "Channels on 5")
    if as_int(s.get("ui.count")) == 0:
        skip("state", "no channels in the codeplug")
    r.press("ok")
    wait_screen(r, "channel", "a channel's settings on OK")
    r.press("back", LONG)
    wait_screen(r, "home")


@pytest.mark.feature("diag")
def test_diagnostics_page(home):
    """Diagnostics live in Tools (Hub 6, then 7); long BACK on Home no longer opens them."""
    r = home
    r.press("ok")
    wait_screen(r, "hub")
    r.press("6")
    wait_screen(r, "tools", "Tools on 6")
    r.press("7")
    s = r.wait_for(lambda v: v.get("ui.screen") in ("diag", "tools"), sections=("link",), what="diagnostics")
    if s["ui.screen"] != "diag":
        skip("not_built", "built without CONFIG_DIAG")
    r.press("back")
    wait_screen(r, "tools", "BACK leaves the diagnostics")
    r.press("back", LONG)
    wait_screen(r, "home")


@pytest.mark.feature("debuglink")
def test_screenshot_sanity(home):
    info, data = home.shot_until(lambda d: True, what="a picture")
    # a 16-bit screen drawn in two colors (text on a plain background) holds exactly two pixel values
    if info["bpp"] == 16:
        assert len({data[i:i + 2] for i in range(0, len(data), 2)}) > 1, "the screen is blank"
    else:
        assert len(set(data)) > 2, "the screen is blank"


@pytest.mark.feature("debuglink")
def test_injected_keys_count_as_activity(home):
    r = home
    r.press("quick")
    s = ui(r)
    assert int(s["input.idle_ms"]) < 2000 and s["input.source"] == "host"
    r.press("back")


# ---------------------------------------------------------------------------------------------------------------------
# The controls that were "not in this build" stubs before the glue package (ui.md section 4): each one now reaches the
# radio core, the data service or the store. The Quick digits are the keypad positions of the tiles: on a DMR channel
# 2 slot, 3 color code, 4 mode, 5 hear all; on an FM channel 5 monitor, 6 VOX (ui_quick_kind). The same sequences run
# on the host in uiFlowTest.c.


def on_mode(r, mode):
    """Home on the HIL zone's channel in mode ('fm' / 'dmr'), never one of the user's (a test that uses it carries
    @pytest.mark.hil_channels("fm") or ("dmr"); restore() puts the zone and channel back)"""
    r.hil_channel(mode)
    wait_screen(r, "home")
    return r


def dmr_home(r):
    """The home screen on a DMR channel. A test that uses it carries @pytest.mark.needs_switch("DMR")."""
    if "DMR" not in r.features():
        skip("not_built", "built without DMR")
    return on_mode(r, "dmr")


def fm_home(r):
    return on_mode(r, "fm")


def temp_bits(v):
    return as_int(v.get("temp"), 0)


SFR_USER_ROLES = (SFR_ROLES["user"], SFR_ROLES["user-erdm"])   # dmr.sfr_role


def leave_quick(r):
    if r.screen() == "quick":
        r.press("back")
    wait_screen(r, "home")


@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("dmr_voice", optional=True)
@pytest.mark.needs_switch("DMR")
def test_quick_timeslot_for_now(home):
    """Quick 2 flips the timeslot for now (temp bit 0x20); BACK on Home undoes it. On an SFR user channel the role's
    inbound slot is the timeslot (sfr.md 4): Quick 2 says so and changes nothing."""
    r = dmr_home(home)
    d = r.view(["dmr"])
    ts = as_int(d.get("dmr.ts"), 1)
    r.press("quick")
    wait_screen(r, "quick")
    r.press("2")
    if as_int(d.get("dmr.sfr_role"), 0) in SFR_USER_ROLES:
        time.sleep(1.0)              # the change, had it been taken, shows within a few polls
        v = r.view(["core", "dmr"])
        assert as_int(v.get("dmr.ts")) == ts and not temp_bits(v) & 0x20, v
        leave_quick(r)
        return
    v = r.wait_for(lambda x: as_int(x.get("dmr.ts")) == (1 if ts == 2 else 2) and temp_bits(x) & 0x20,
                   sections=("core", "dmr"), what="the other timeslot, marked temporary")
    assert v["temporary"] == "1", v
    leave_quick(r)
    r.press("back")
    r.wait_for(lambda x: as_int(x.get("dmr.ts")) == ts and not temp_bits(x) & 0x20, sections=("core", "dmr"),
               what="the channel's timeslot back on BACK")


@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("dmr_voice", optional=True)
@pytest.mark.needs_switch("DMR")
def test_quick_color_code_for_now(home):
    """Quick 3, a digit, OK: the color code for now (temp bit 0x40)."""
    r = dmr_home(home)
    cc = as_int(r.view(["dmr"]).get("dmr.cc"), 1)
    new = 7 if cc != 7 else 5
    r.press("quick")
    wait_screen(r, "quick")
    r.press("3")
    r.press(str(new))
    r.press("ok")
    r.wait_for(lambda x: as_int(x.get("dmr.cc")) == new and temp_bits(x) & 0x40, sections=("core", "dmr"),
               what=f"color code {new}, marked temporary")
    leave_quick(r)
    r.press("back")
    r.wait_for(lambda x: as_int(x.get("dmr.cc")) == cc and not temp_bits(x) & 0x40, sections=("core", "dmr"),
               what="the channel's color code back")


VFO_KEYS = ("mode", "rx_hz", "ch.bw", "ch.rx_tone", "ch.tx_tone", "dmr.cc", "dmr.ts", "dmr.target_id",
            "dmr.target_private")


def vfo_state(r):
    v = r.view(["core", "channel", "dmr"])
    return {k: v.get(k) for k in VFO_KEYS}


@pytest.mark.feature("vfo")
def test_vfo_toggle_key(home):
    """VFO/Channel (a side key function, or a VFO/MR key): a press opens the VFO, the next one goes back to the channel
    it left. Only a press: on a radio with a VFO/MR key an injected long press holds that key, whose long press is Copy
    to VFO (the host flows check the long press). Nothing is transmitted or written."""
    r = home
    feats = r.features()
    if "VFO" not in feats:
        skip("not_built", "built without a VFO")
    chan = r.leave_vfo()    # a session that found the radio in the VFO puts it back there before each test
    try:
        r.press("vfo_toggle")
        r.wait_for(lambda x: x.get("vfo") == "1", what="the VFO")
        r.press("vfo_toggle")
        v = r.wait_for(lambda x: x.get("vfo") == "0", what="the channel again")
        assert v["zone_pos"] == chan["zone_pos"], v
    finally:
        if r.core().get("vfo") == "1":
            r.link.vfo(False)
            r.wait_for(lambda x: x.get("vfo") == "0", what="VFO off")


@pytest.mark.feature("vfo")
def test_quick_copy_to_vfo(home):
    """Quick 4 on a channel copies it to the VFO and opens it (a channel's tile 4; the VFO's is Mode). The VFO's own
    frequency, mode, bandwidth, tones, color code, slot and target are put back."""
    r = home
    feats = r.features()
    mode = r.core().get("mode")
    if not {"VFO", "FM"} <= feats or (mode == "dmr" and not {"VFO", "DMR"} <= feats):
        skip("not_built", f"built without a {mode} VFO")
    L = r.link
    chan = r.core()
    L.vfo(True)
    r.wait_for(lambda x: x.get("vfo") == "1", what="the VFO")
    before = vfo_state(r)
    L.vfo(False)
    r.wait_for(lambda x: x.get("vfo") == "0" and x.get("zone_pos") == chan["zone_pos"], what="the channel again")
    try:
        r.press("quick")
        wait_screen(r, "quick")
        r.press("4")
        v = r.wait_for(lambda x: x.get("vfo") == "1", what="the VFO opened")
        assert v["rx_hz"] == chan["rx_hz"] and v["mode"] == chan["mode"] and v["temporary"] == "0", v
        leave_quick(r)
    finally:
        if r.core().get("vfo") != "1":
            L.vfo(True)
            r.wait_for(lambda x: x.get("vfo") == "1", what="the VFO")
        if before["mode"] == "dmr":
            L.dmr_fields(mode="dmr", cc=int(before["dmr.cc"]), ts=int(before["dmr.ts"]))
            L.dmr_target(int(before["dmr.target_id"]), private=before["dmr.target_private"] == "1")
        if "DMR" in feats:      # an FM-only build's VFO is FM, and it has no DMR command
            L.dmr_fields(mode=before["mode"])
        L.vfo_set(int(before["rx_hz"]))
        L.bandwidth(before["ch.bw"] == "25k")
        for which, key in ((2, "ch.rx_tone"), (1, "ch.tx_tone")):
            kind, _, value = before[key].partition(":")
            L.tone(which, kind, int(value or 0))
        r.wait_for(lambda x: vfo_state(r) == before, sections=("core",), what="the VFO's own settings back")


@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("dmr_voice", optional=True)
@pytest.mark.needs_switch("DMR")
def test_quick_hear_all_latch(home):
    """Quick 5 latches hear all (every talkgroup on the slot); Quick 5 again or BACK on Home drops it."""
    r = dmr_home(home)
    r.press("quick")
    wait_screen(r, "quick")
    r.press("5")
    r.wait_for(lambda x: x.get("dmr.hear_all_latch") == "1" and x.get("dmr.hear_all") == "1", sections=("dmr",),
               what="hear all latched")
    leave_quick(r)
    r.press("back")
    r.wait_for(lambda x: x.get("dmr.hear_all_latch") == "0", sections=("dmr",), what="hear all off on BACK")


@pytest.mark.hil_channels("fm")
@pytest.mark.feature("fm")
def test_quick_monitor_latch(home):
    """Quick 5 on an FM channel latches the monitor (squelch open) until Quick 5 again."""
    r = fm_home(home)
    r.press("quick")
    wait_screen(r, "quick")
    r.press("5")
    r.wait_for(lambda x: x.get("monitor") == "1", what="monitor latched")
    r.press("5")
    r.wait_for(lambda x: x.get("monitor") == "0", what="monitor off again")
    leave_quick(r)


@pytest.mark.hil_channels("fm")
@pytest.mark.feature("vox")
def test_quick_vox_toggle(home):
    """Quick 6 on an FM channel turns VOX on (setting vox = all) and off again."""
    r = fm_home(home)
    was = r.view(["features"]).get("vox_on")
    if was is None:
        skip("not_built", "firmware without the vox_on key")
    r.press("quick")
    wait_screen(r, "quick")
    r.press("6")
    v = r.view(["features", "link"])
    toast = v.get("ui.toast", "")
    if v.get("vox_on") == was and "build" in toast:
        leave_quick(r)
        skip("not_built", "built without CONFIG_VOX")
    if v.get("vox_on") == was and "not on this radio" in toast:
        leave_quick(r)  # the switch is on, but the board's VOX glue (its microphone level) isn't written
        skip("not_built", f"this radio's VOX glue isn't written: {toast!r}")
    want = "0" if was == "1" else "1"
    r.wait_for(lambda x: x.get("vox_on") == want, sections=("features",), what=f"vox_on={want}")
    r.press("6")
    r.wait_for(lambda x: x.get("vox_on") == was, sections=("features",), what="VOX as it was")
    leave_quick(r)


@pytest.mark.feature("ui_navigation")
@pytest.mark.needs_switch("DMR", "VFO")
def test_picker_focus_target(home):
    """The talk target picker tells the radio core which row has the focus (the one-shot PTT target); long BACK
    clears it. Nothing transmits: the one-shot only arms on PTT (radio_tx tests key it)."""
    r = home
    if "VFO" not in r.features():
        skip("not_built", "built without the VFO")
    # In the DMR VFO the picker's first row is the VFO's own target ("Current"): a target on any codeplug
    _, tg, _ = r.dmr_vfo()
    wait_screen(r, "home")
    r.press("tt")
    s = wait_screen(r, "picker", "the talk target picker")

    def focused(want, what):
        return r.wait_for(lambda x: x.get("dmr.focus_id") == str(want), sections=("dmr",), what=what)

    # The focus starts on the reply row when a call has been heard
    for _ in range(as_int(s.get("ui.count"), 0)):
        if ui(r).get("ui.focus") == "0":
            break
        r.press("up")
    v = focused(tg, "the VFO's target focused on the first row")
    assert v["dmr.one_shot"] == "0", v
    # Up wraps to the last row, which is no target
    r.press("up")
    focused(0, "the focus cleared on the last row")
    r.press("down")
    focused(tg, "the first row's target focused again")
    r.press("back", LONG)
    wait_screen(r, "home")
    focused(0, "the focus cleared")


def settings_keys(r, keys):
    """Run a key sequence from Home (Settings is Hub 7; groups 1-9 then 0), then go Home. A test that uses it for a
    feature other than ui_settings carries @pytest.mark.needs_switch("UI_SETTINGS")."""
    if "UI_SETTINGS" not in r.features():
        skip("not_built", "built without CONFIG_UI_SETTINGS: no Settings menu")
    for k in keys.split():
        r.press(*((k[5:], LONG) if k.startswith("long:") else (k,)))
    r.press("back", LONG)
    wait_screen(r, "home")


@pytest.mark.feature("ui_settings")
def test_long_press_time_reaches_input(home):
    """Settings > Keys > Long press time: the gesture engine uses the new time at once (input.long_ms)."""
    r = home
    before = as_int(r.view(["link"]).get("input.long_ms"))
    if before is None:
        skip("not_built", "firmware without input.long_ms")
    if before >= 1200:
        skip("state", "the long press time is already at its maximum")
    settings_keys(r, "ok 7 8 ok up ok")
    try:
        r.wait_for(lambda x: as_int(x.get("input.long_ms")) == before + 100, sections=("link",),
                   what="long press time +100 ms")
        s = r.view(["storage"])
        assert as_int(s.get("settings.long_press_ms")) == before + 100, s
    finally:
        settings_keys(r, "ok 7 8 ok down ok")
    r.wait_for(lambda x: as_int(x.get("input.long_ms")) == before, sections=("link",), what="long press time back")


@pytest.mark.feature("vfo")
@pytest.mark.needs_switch("UI_SETTINGS")
def test_vfo_step_setting(home):
    """Settings > Talk & listen > VFO step: the radio core takes the new step (core.vfo_step_hz). OK steps through the
    list, so going the rest of the way round puts back the step the radio had."""
    r = home
    if "VFO" not in r.features():
        skip("not_built", "built without the VFO")
    core = r.view(["core"])
    if core.get("bcast") == "1":
        skip("state", "in the broadcast band the step is the FM broadcast step's")
    before = core["vfo_step_hz"]
    row = "ok 7 3 down down down down"
    values = 11 if "AM_RX" in r.features() else 10     # 8.33 kHz is listed with air band receive
    settings_keys(r, row + " ok")
    try:
        r.wait_for(lambda x: x.get("vfo_step_hz") != before, sections=("core",), what="another VFO step")
    finally:
        settings_keys(r, row + " ok" * (values - 1))
    r.wait_for(lambda x: x.get("vfo_step_hz") == before, sections=("core",), what="the VFO step back")


@pytest.mark.feature("key_lock")
def test_auto_lock(home):
    """Settings > Key lock > Auto lock 30 s locks the keys after 30 s without a key; set back to Off after."""
    r = home
    if r.unlock_key() == "none":
        skip("no_hw", "no key on the radio unlocks: auto lock never locks it")
    if as_int(r.view(["storage"]).get("settings.auto_lock_s"), 0) != 0:
        skip("state", "auto lock is already on")
    settings_keys(r, "ok 7 9 ok")
    try:
        r.wait_for(lambda x: x.get("settings.auto_lock_s") == "30", sections=("storage",), what="auto lock 30 s")
        assert ui(r)["ui.locked"] == "0"
        r.wait_for(lambda x: x.get("ui.locked") == "1", timeout=40.0, interval=1.0, sections=("link",),
                   what="locked after 30 s idle")
    finally:
        r.auto_lock_off()	# go_home() unlocks the keys first; the session start also does this after a cut-short run
    r.wait_for(lambda x: x.get("settings.auto_lock_s") == "0", sections=("storage",), what="auto lock off again")


def storage(r):
    return r.view(["storage"])


def ui_flags(r):
    return as_int(storage(r).get("settings.ui_flags"))


@pytest.mark.feature("display_flip", gate=True)
def test_display_flip_capability(radio):
    if "settings.display_flipped" not in storage(radio):
        skip("no_hw", "the firmware reports no display rotation hook")


@pytest.mark.feature("display_flip")
@pytest.mark.needs_switch("UI_SETTINGS")
@pytest.mark.reboot
def test_display_flip_survives_restart(home):
    r = home
    before = storage(r).get("settings.display_flipped")
    if before is None:
        skip("no_hw", "the firmware reports no display rotation hook")
    after = "1" if before == "0" else "0"

    def toggle():
        for key in ("ok", "7", "2"):
            r.press(key)
        group = wait_screen(r, "group", "Display settings")
        # After Flip display come Hint row, Talkgroup name first (DMR only), and Language.
        following = 2 + ("DMR" in r.features())
        for _ in range(as_int(group["ui.count"]) - following - 1):
            r.press("down")
        r.press("ok")
        r.go_home()

    def wait_saved(value):
        r.wait_for(lambda s: s.get("settings.display_flipped") == value and s.get("settings.dirty") == "0",
                   timeout=8.0, sections=("storage",), what="display orientation saved")

    try:
        toggle()
        wait_saved(after)
        r.link.reboot(0, r.link.chip()["token"])
        r.link.close()
        time.sleep(2.0)
        r.reconnect(30.0)
        r.go_home()
        wait_saved(after)
    finally:
        r.go_home()
        if storage(r).get("settings.display_flipped") == after:
            toggle()
            wait_saved(before)


@pytest.mark.feature("ui_color")
def test_theme_is_kept(home):
    """Settings > Display > Theme: Light is stored (settings.theme) and the screen changes; back to Dark after."""
    r = home
    s = storage(r)
    if "settings.theme" not in s:
        skip("not_built", "firmware without settings.theme")
    if s["settings.theme"] != "0":
        skip("state", "the theme isn't Dark")
    if r.version().get("display", "").endswith("x1"):
        skip("no_hw", "a monochrome screen has no themes (the radio says so)")
    _, before = r.shot_until(lambda d: True, what="Home")
    settings_keys(r, "ok 7 2 down down ok")
    try:
        r.wait_for(lambda x: x.get("settings.theme") == "1", sections=("storage",), what="theme Light stored")
        r.shot_until(lambda d: diff_fraction(before, d) > 0.2, what="Home in the light theme")
    finally:
        # Each ok moves the row to the next theme and wraps (Dark, Light, ...): press until Dark comes round, without
        # counting the themes, so a new one doesn't leave the radio in another theme
        for k in "ok 7 2 down down".split():
            r.press(k)
        cur = storage(r).get("settings.theme")
        for _ in range(8):
            if cur == "0":
                break
            r.press("ok")
            cur = r.wait_for(lambda x, c=cur: x.get("settings.theme") not in (None, c), sections=("storage",),
                             what="the next theme stored").get("settings.theme")
        r.press("back", LONG)
        wait_screen(r, "home")
    r.wait_for(lambda x: x.get("settings.theme") == "0", sections=("storage",), what="theme Dark again")


@pytest.mark.feature("ui_settings")
def test_updown_changes_the_zone(home):
    """Settings > Keys > Up/Down on Home = Zone: Up on Home moves to the next zone, not the next channel."""
    r = home
    s = storage(r)
    if "settings.updown_home" not in s:
        skip("not_built", "firmware without settings.updown_home, or it isn't Channel")
    if s["settings.updown_home"] != "0":
        skip("state", "firmware without settings.updown_home, or it isn't Channel")
    if as_int(r.core().get("zone_count"), 2) < 2:
        skip("state", "only one zone")
    zone = as_int(r.core().get("zone_index"))
    settings_keys(r, "ok 7 8 down down ok")
    try:
        r.wait_for(lambda x: x.get("settings.updown_home") == "1", sections=("storage",), what="Up/Down = Zone")
        r.press("up")
        r.wait_for(lambda x: as_int(x.get("zone_index")) != zone, what="zone change on UP")
        r.press("down")
        r.wait_for(lambda x: as_int(x.get("zone_index")) == zone, what="the zone back on DOWN")
    finally:
        settings_keys(r, "ok 7 8 down down ok ok")
    r.wait_for(lambda x: x.get("settings.updown_home") == "0", sections=("storage",), what="Up/Down = Channel again")


@pytest.mark.feature("dmr_privacy")
@pytest.mark.needs_switch("UI_SETTINGS")
def test_privacy_key_entry(home):
    """Settings > Privacy: key type 8-bit, key typed 123 (slot 1); type Off again removes it."""
    r = home
    if "DMR_PRIVACY" not in r.features():
        skip("not_built", "built without CONFIG_DMR_PRIVACY")
    s = storage(r)
    if "settings.privacy_type" not in s:
        skip("not_built", "firmware without settings.privacy_type")
    if "UI_SETTINGS" not in r.features():
        skip("not_built", "built without CONFIG_UI_SETTINGS: no Settings menu")
    if s["settings.privacy_type"] != "0":
        skip("state", "a privacy key is set already: not overwriting it")
    settings_keys(r, "ok 7 4 ok down ok 1 2 3 ok")
    try:
        r.wait_for(lambda x: x.get("settings.privacy_type") == "1", sections=("storage",), what="key type 8-bit")
        if r.core().get("mode") == "dmr":
            r.press("quick")
            wait_screen(r, "quick")
            r.press("6")
            r.wait_for(lambda x: "Privacy on" in x.get("ui.toast", ""), sections=("link",), what="privacy on")
            leave_quick(r)
            r.press("back")
    finally:
        settings_keys(r, "ok 7 4 ok ok")	# 8-bit -> 16-bit -> Off
    r.wait_for(lambda x: x.get("settings.privacy_type") == "0", sections=("storage",), what="the key removed")


@pytest.mark.feature("key_lock")
@pytest.mark.radio_tx
def test_ptt_when_locked_off(home, pytestconfig):
    """Settings > Key lock > PTT when locked Off: with the keys locked an injected PTT doesn't transmit and the UI
    says how to unlock. Marked radio_tx: if the block failed the radio would key up (lowest power), so it does that
    on the DMR test channel (--dmr-freq), not on whatever channel the radio was left on (a receive-only one is refused
    by the TX guard before the radio sees the PTT). The DMR VFO: any codeplug will do."""
    r = home
    r.dmr_vfo()
    r.go_home()
    flags = ui_flags(r)
    if flags is None:
        skip("not_built", "firmware without settings.ui_flags")
    if not flags & 0x10:
        skip("state", "PTT when locked is already off")
    if r.unlock_key() != "quick":
        skip("no_hw", "the radio has no QUICK key to lock and unlock it with")
    r.lowest_power()
    settings_keys(r, "ok 7 9 down ok")
    try:
        r.wait_for(lambda x: not as_int(x.get("settings.ui_flags"), 0x10) & 0x10, sections=("storage",),
                   what="PTT when locked off")
        r.press("quick", LONG)
        r.wait_for(lambda x: x.get("ui.locked") == "1", sections=("link",), what="keys locked")
        r.link.key("ptt", DOWN)
        try:
            time.sleep(0.8)
            v = r.view(["core", "link"])
            assert v.get("state") != "tx", v
            assert "PTT is off" in v.get("ui.toast", ""), v
        finally:
            r.link.key("ptt", UP)
        r.press("quick", LONG)
        r.wait_for(lambda x: x.get("ui.locked") == "0", sections=("link",), what="keys unlocked")
    finally:
        if ui(r).get("ui.locked") == "1":
            r.press("quick", LONG)
        settings_keys(r, "ok 7 9 down ok")
    r.wait_for(lambda x: as_int(x.get("settings.ui_flags"), 0) & 0x10, sections=("storage",),
               what="PTT when locked on again")


@pytest.mark.feature("usb_network")
def test_usb_network_switch_row(home):
    """Tools > USB network: the info page has the one "Switch USB to network" row. The test backs out without
    switching (switching drops the serial link; see the HIL steps in docs/user/14-usb-network.md)."""
    r = home
    r.press("ok")
    wait_screen(r, "hub")
    r.press("6")
    wait_screen(r, "tools")
    r.press("4")
    v = r.wait_for(lambda x: x.get("ui.screen") == "info", sections=("link",), what="the USB network page")
    if v.get("ui.count") != "1":
        skip("not_built", "built without CONFIG_USB_NETWORK")
    assert v.get("ui.focus") == "0", v
    r.press("back", LONG)
    wait_screen(r, "home")


@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("channel_edit")
@pytest.mark.codeplug_write
@pytest.mark.needs_switch("DMR")
def test_save_timeslot_to_channel(home):
    """Quick 2 then hold OK saves the timeslot into the channel off the UI task (storage.job_busy), the temporary mark
    goes, and the channel keeps the new slot; the test saves the old slot back the same way."""
    r = dmr_home(home)
    ts = as_int(r.view(["dmr"]).get("dmr.ts"), 1)
    other = 1 if ts == 2 else 2

    def save_slot(want):
        r.press("quick")
        wait_screen(r, "quick")
        r.press("2")
        r.wait_for(lambda x: as_int(x.get("dmr.ts")) == want, sections=("dmr",), what=f"timeslot {want}")
        r.press("ok", LONG)
        r.wait_for(lambda x: x.get("storage.job_busy") == "0" and x.get("temporary") == "0" and
                   as_int(x.get("dmr.ts")) == want, timeout=5.0, sections=("core", "dmr", "storage"),
                   what=f"timeslot {want} saved, nothing temporary")
        assert "Couldn't" not in ui(r).get("ui.toast", "")
        leave_quick(r)

    save_slot(other)
    save_slot(ts)


@pytest.mark.feature("zone_edit")
@pytest.mark.codeplug_write
def test_zone_editor_moves_a_channel(home):
    """Hub 4, # on the zone in use, # on the channel in use: Channel actions (ui.md 2.2). Move down (Move up on the
    last channel) writes the zone off the UI task (storage.job_busy, zone.edits one more, zone.edit_last 0), the menu
    stays open and the radio stays on its channel at the new position; the opposite move puts the zone back."""
    r = home
    c = r.core()
    num, pos, size = as_int(c.get("channel_number")), as_int(c.get("zone_pos")), as_int(c.get("zone_size"))
    if num == 0 or size < 2:
        skip("state", "the zone in use has fewer than two channels")
    r.press("ok")
    wait_screen(r, "hub")
    r.press("4")
    wait_screen(r, "zones", "Zones on 4")
    r.press("context")
    wait_screen(r, "zone", "the zone's list on #")
    r.press("context")
    time.sleep(0.5)
    if ui(r).get("ui.screen") == "zone":
        skip("not_built", "built without CONFIG_ZONE_EDIT")
    wait_screen(r, "zchannel", "Channel actions on #")
    edits = as_int(r.view(["storage"]).get("zone.edits"))
    first, back, to = ("2", "1", pos + 1) if pos + 1 < size else ("1", "2", pos - 1)

    def move(key, want_pos, want_edits):
        r.press(key)
        r.wait_for(lambda x: x.get("storage.job_busy") == "0" and as_int(x.get("zone.edits")) == want_edits and
                   as_int(x.get("zone_pos")) == want_pos and as_int(x.get("channel_number")) == num, timeout=5.0,
                   sections=("core", "storage"), what=f"channel {num} at position {want_pos + 1}, written")
        assert r.view(["storage"]).get("zone.edit_last") == "0"
        assert ui(r).get("ui.screen") == "zchannel"		# the menu stays for the next move

    move(first, to, edits + 1)
    move(back, pos, edits + 2)
    r.press("back", LONG)
    wait_screen(r, "home")


@pytest.mark.feature("dmr_sms")
@pytest.mark.rf_fallback
@pytest.mark.delete_message
# The firmware deletes by row number. An arrival after the final read can take row zero.
@skip_if(os.environ.get("RFOUNDRY_HIL_DELETE_MESSAGE") not in ("hil", "1"), "opt_in",
         "isolate the receiver from other message sources and set RFOUNDRY_HIL_DELETE_MESSAGE=hil, "
         "or authorize deletion from a disposable inbox with RFOUNDRY_HIL_DELETE_MESSAGE=1")
@pytest.mark.bench_service
@pytest.mark.bench_modem
def test_delete_message(home, request, pytestconfig):
    """Hub 2 (Messages), OK on the newest, Delete (the last action): the inbox has one message less. Only a message
    from an isolated bench (RFOUNDRY_HIL_DELETE_MESSAGE=hil) or a disposable inbox
    (RFOUNDRY_HIL_DELETE_MESSAGE=1) can be deleted. On the isolated bench the selected text must start with
    HIL_SMS_PREFIX. With --allow-rf the bench can supply that message."""
    r = home
    if r.data_view().get("data.built") != 1:
        skip("not_built", "built without the DMR data features")

    def require_dmr_rows():
        # The Messages screen merges DMR and APRS by age. inbox(0) identifies only the newest DMR message.
        aprs = r.view(["aprs"])
        if aprs.get("aprs.built") != "0" and aprs.get("aprs.messages") != "0":
            skip("state", "cannot identify the first Messages row as DMR with this APRS inbox")

    require_dmr_rows()
    n = as_int(r.view(["dmr_data"]).get("data.inbox_count"))
    newest = (r.link.inbox(0) or {}) if n else {}
    if not newest.get("text", "").startswith(HIL_SMS_PREFIX) and os.environ.get("RFOUNDRY_HIL_DELETE_MESSAGE") != "1":
        if not pytestconfig.getoption("--allow-rf"):
            skip("opt_in", "the newest inbox message isn't a HIL test's: give --allow-rf (the bench sends one) or set "
                           "RFOUNDRY_HIL_DELETE_MESSAGE=1 to delete it")
        n = bench_sms(r, request.getfixturevalue("sdr_bench"), rig(pytestconfig, "dmr-freq"),
                      rig(pytestconfig, "dmr-cc"))
        newest = r.link.inbox(0) or {}
        if not newest.get("text", "").startswith(HIL_SMS_PREFIX):
            skip("state", "the bench message is no longer first in the DMR inbox")
    if not n or not newest:
        skip("state", "the inbox is empty")
    r.press("ok")
    wait_screen(r, "hub")
    r.press("2")
    if as_int(wait_screen(r, "messages").get("ui.focus")) != 0:
        skip("state", "the first Messages row is not selected")
    r.press("ok")
    s = wait_screen(r, "message")
    last = as_int(s.get("ui.count")) - 1     # Delete is the last row: a long message has Full message first
    for _ in range(last):
        r.press("down")
    r.wait_for(lambda v: as_int(v.get("ui.focus")) == last, sections=("link",), what="Delete (the last row)")
    require_dmr_rows()
    current = r.link.inbox(0)
    # Opening the message marks it read. Its addresses, format and text must still match before Delete.
    if not current or any(current.get(k) != newest.get(k) for k in ("src", "dst", "group", "format", "text")):
        skip("state", "the selected DMR message changed before Delete")
    r.press("ok")
    r.wait_for(lambda x: as_int(x.get("data.inbox_count")) == n - 1, sections=("dmr_data",), what="one message less")
    # The toast shows a UI tick after the inbox changes
    r.wait_for(lambda v: "deleted" in v.get("ui.toast", ""), sections=("link",), what="the Message deleted toast")


@pytest.mark.feature("ui_settings")
@pytest.mark.reboot
@pytest.mark.factory_reset
@skip_if(os.environ.get("RFOUNDRY_HIL_FACTORY_RESET") != "1", "opt_in",
         "erases the settings and the native area: set RFOUNDRY_HIL_FACTORY_RESET=1 (and --allow-reboot)")
def test_factory_reset(home):
    """Settings > Advanced (0) > Factory reset > Yes: the settings go back to their defaults, the native area is erased
    (never the codeplug or calibration), and the radio restarts. The channel position survives only as the default."""
    r = home
    r.version()     # known before the restart: reconnect() checks a radio on another port against it
    zones = r.core().get("zone_count")
    # Hub digits are the entry numbers in every build (Settings 7), Advanced is group 0, Factory reset its fourth row
    for k, screen in (("ok", "hub"), ("7", "settings"), ("0", "group")):
        r.press(k)
        wait_screen(r, screen)
    for k in ("down", "down", "down", "ok"):
        r.press(k)
    wait_screen(r, "confirm", "the confirmation (defaults to No)")
    assert ui(r)["ui.focus"] == "0"
    r.press("down")
    up0 = as_int(r.link.view(["link"]).get("uptime_ms"), 0)
    r.link.key("ok")    # not press(): it waits for the keys to go idle, and the radio is restarting then
    time.sleep(2.0)
    r.reconnect(20.0)
    s = r.view(["storage", "link"])
    assert as_int(s.get("uptime_ms"), up0) < up0, f"the radio did not restart: {s.get('uptime_ms')} ms up"
    assert as_int(s.get("settings.long_press_ms")) in (0, 600) and s.get("settings.auto_lock_s") == "0", s
    assert as_int(s.get("settings.failures"), 0) == 0, s
    # The channel position goes back to the default (another zone), so the zone count says the codeplug stayed
    assert r.core().get("zone_count") == zones, "the codeplug changed"


@pytest.mark.feature("debuglink")
def test_brightness_override(radio):
    """SETTING 38 holds the backlight at a brightness without storing it (debuglink.md 3.8): the light follows it while
    awake, 0 gives the stored setting back, and the stored set.brightness never changes."""
    radio.ensure_awake()
    stored = radio.view(["audio"]).get("set.brightness")
    try:
        for pct in (50, 10):
            radio.link.setting("brightness", pct)
            radio.link.wake()
            radio.wait_for(lambda v, p=pct: as_int(v.get("ui.backlight")) == p, sections=("link",),
                           what=f"backlight {pct} %")
            assert radio.view(["audio"]).get("set.brightness") == stored
    finally:
        radio.link.setting("brightness", 0)
    radio.link.wake()
    if stored is not None:
        radio.wait_for(lambda v: as_int(v.get("ui.backlight")) == as_int(stored), sections=("link",),
                       what="the stored brightness back")
