# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Satellite tracking observability through the debug-link core view."""
import time

import pytest

import struct

from rfoundry_hil import LONG, as_int, skip
from rfoundry_debug import DebugLinkError
from satellite_tle import OP_INFO, SATELLITE_COMMAND
from test_radio_features import scan_off, settings
from test_task_stacks import check_heap, tasks_section


def installed_tle_count(radio):
    """TLEs in the radio's store, from the satellite INFO command; None if the store can't be read."""
    try:
        _, reply = radio.link.request(SATELLITE_COMMAND, bytes([OP_INFO]))
    except DebugLinkError:
        return None
    if len(reply) != 5:
        return None
    return struct.unpack("<BHH", reply)[2]


def need_tles(radio):
    """An empty store never yields a pass, so open_first_pass would only run out its 120 s. Loading TLEs is the owner's
    step (tools/satellite_tle.py sync): a TLE file in the tree would expire and could not be written to the radio's
    flash from a test."""
    if installed_tle_count(radio) == 0:
        skip("state", "no TLEs in the radio's store: load them with tools/satellite_tle.py sync")


def open_first_pass(radio):
    """From Home, OK on the first predicted pass: its detail screen, which asks to start tracking."""
    for key in ("ok", "6", "9"):
        radio.press(key)
    radio.wait_for(lambda v: v.get("ui.screen") == "satellite-passes", sections=("link",), what="satellite pass list")
    end = time.monotonic() + 120
    while time.monotonic() < end:
        if as_int(radio.view(["link"]).get("ui.focus"), 0) > 0:
            break
        time.sleep(0.5)
    else:
        skip("state", "no predicted satellite pass is available")
    radio.press("ok")
    radio.wait_for(lambda v: v.get("ui.screen") == "satellite", sections=("link",), what="satellite detail")


@pytest.mark.feature(
    "satellite_tle",
    optional=True,
    owner="load a current TLE, provide position and UTC, then start tracking on Tools > Satellite",
)
def test_satellite_tracking_view(radio):
    view = radio.view(["core"])
    if "satellite.tracking" not in view:
        skip("not_built", "firmware without CONFIG_SATELLITE_TLE")
    if as_int(view["satellite.tracking"]) != 1:
        skip("state", "start satellite tracking with a valid TLE, position and UTC")
    assert 0 <= as_int(view["satellite.index"]) < 10, view
    assert as_int(view["satellite.status"]) in (1, 2, 3), view


@pytest.mark.feature(
    "satellite_tle",
    optional=True,
    owner="load a current TLE, provide position and UTC, then start tracking on Tools > Satellite",
)
def test_satellite_tracking_heap(radio):
    view = radio.view(["core"])
    if "satellite.tracking" not in view:
        skip("not_built", "firmware without CONFIG_SATELLITE_TLE")
    if as_int(view["satellite.tracking"]) != 1:
        skip("state", "start satellite tracking with a valid TLE, position and UTC")
    tasks = tasks_section(radio)
    if tasks is None or tasks.get("tasks.built") == "0" or "tasks.heap_min_free" not in tasks:
        skip("not_built", "firmware without task heap reporting")
    check_heap(radio, tasks)


@pytest.mark.feature(
    "satellite_tle",
    optional=True,
    owner="load current TLEs and profiles, provide position and UTC, and leave the radio idle on Home",
)
def test_satellite_exit_restores_channel(radio):
    radio.ensure_awake()
    radio.unlock()
    if "SATELLITE_TLE" not in radio.features():
        skip("not_built", "firmware without CONFIG_SATELLITE_TLE")
    if radio.screen() != "home":
        skip("state", "leave the radio on Home before the test")
    before = radio.view(["core", "channel"])
    if before.get("state") != "idle" or before.get("satellite.tracking") != "0" or \
            radio.view(["features"]).get("scan") != "off":
        skip("state", "the radio must be idle and not tracking, with no scan or dual watch")
    keys = ("vfo", "vfo_index", "zone_index", "zone_pos", "channel_number", "channel_name",
            "mode", "rx_hz", "tx_hz", "ch.bw", "ch.rx_tone", "ch.tx_tone")
    need_tles(radio)
    try:
        open_first_pass(radio)
        radio.wait_for(lambda v: v.get("satellite.tracking") == "1", what="satellite tracking")
        radio.press("back", LONG)
        after = radio.wait_for(lambda v: v.get("satellite.tracking") == "0" and
                               all(v.get(k) == before.get(k) for k in keys),
                               sections=("core", "channel"), what="restored channel or VFO")
        assert all(after.get(k) == before.get(k) for k in keys), after
    finally:
        radio.go_home()     # not a held Back: on Home that locks the keys on a board with lock_on_back


@pytest.mark.feature(
    "satellite_tle",
    optional=True,
    owner="load current TLEs and profiles, provide position and UTC, and leave the radio idle on Home",
)
@pytest.mark.parametrize("mode, status", [("dual", 7), ("zone", 5)])
def test_satellite_refused_while_scanning(radio, mode, status):
    """Dual watch and a scan each keep tracking off, with their own reason (satellite_tracking_status_t, #2218)."""
    radio.ensure_awake()
    radio.unlock()
    if not {"SATELLITE_TLE", "SCAN"} <= radio.features():
        skip("not_built", "firmware without CONFIG_SATELLITE_TLE or CONFIG_SCAN")
    if radio.screen() != "home" or radio.core().get("state") != "idle" or \
            radio.view(["features"]).get("scan") != "off":
        skip("state", "leave the radio idle on Home, with no scan or dual watch")
    before = radio.leave_vfo()
    size, pos = as_int(before.get("zone_size"), 0), as_int(before.get("zone_pos"), 0)
    if size < 2:
        skip("state", "the zone needs two channels")
    need_tles(radio)
    # scan_resume "stop" would end the zone scan on the first signal, and tracking would then start
    with settings(radio, scan_resume=1):
        try:
            radio.link.scan(mode, (pos + 1) % size if mode == "dual" else None)
            try:
                radio.wait_for(lambda v: v.get("scan") == mode, sections=("features",), what=f"scan={mode}")
            except AssertionError:
                skip("state", "the zone needs a second channel that is not skipped and that the radio can listen to")
            open_first_pass(radio)
            view = radio.wait_for(lambda v: as_int(v.get("satellite.status"), 0) != 0, what="the refusal")
            if as_int(view["satellite.status"]) == 4:
                skip("state", "the first pass has no frequency profile: load one with its TLE")
            assert (view["satellite.tracking"], as_int(view["satellite.status"])) == ("0", status), view
        finally:
            try:
                scan_off(radio)     # back on the first channel, before the keys: they may fail
            finally:
                radio.go_home()
    radio.wait_for(lambda v: v.get("zone_pos") == str(pos), what="back on the first channel")
