# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The frequency search (radio-features.md 2.3) driven by keys over the debug link, receive only: Tools > Frequency
search opens its screen, the radio goes to the VFO and the counter runs (fs.counts goes up, fs.state count); Back stops
it and puts the radio back on the channel it was on. Nothing transmits.

Skipped on a build without the search (fs.built=0) and on a unit whose chip has no counter (fs.have=0). Finding a
carrier and its tone needs a second transmitter: listed in features.toml as a planned test."""
import pytest

from rfoundry_hil import LONG, skip
from test_ui import home, wait_screen  # noqa: F401  (home: the fixture)


def fs_view(r):
    return r.view(["channel"])


@pytest.mark.feature("freq_search")
def test_freq_search_counts_and_back(home):
    r = home
    v = fs_view(r)
    if v.get("fs.built") in (None, "0"):
        skip("not_built", "the firmware has no frequency search (fs.built)")
    if v.get("fs.have") != "1":
        skip("no_hw", "this unit's RF chip has no frequency counter (fs.have=0)")
    hz_before = v.get("ch.rx_hz")
    assert r.core().get("vfo") == "0"
    r.press("ok")
    r.press("6")
    wait_screen(r, "tools", "Tools")
    r.press("0")                # tool 0: Frequency search
    wait_screen(r, "fsearch", "Frequency search")
    first = r.wait_for(lambda x: x.get("fs.state") == "count" and int(x.get("fs.counts", "0")) >= 1,
                       sections=("channel",), what="the counter running")
    assert r.core().get("vfo") == "1", "the search runs in the VFO"
    r.wait_for(lambda x: int(x.get("fs.counts", "0")) >= int(first["fs.counts"]) + 3, sections=("channel",),
               what="three more counts")
    r.press("back")
    wait_screen(r, "tools", "Tools after Back")
    after = r.wait_for(lambda x: x.get("fs.state") == "off", sections=("channel",), what="the search stopped")
    assert r.core().get("vfo") == "0", "Back puts the radio back on its channel"
    assert after.get("ch.rx_hz") == hz_before
    r.press("back", LONG)
