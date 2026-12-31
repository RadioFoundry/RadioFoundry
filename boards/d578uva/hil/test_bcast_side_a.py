# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""AT-D578UV (AT32F435) bring-up check, radio only, never transmits: the broadcast receiver plays through the speaker
gate side A uses (boards/d578uv/radio_d578uv.c, audio_route), so side A's receiver chips must be off while it plays.
Left tuned to the last channel they sounded under the station: the open squelch's noise, or that channel's calls. They
start again when the VFO leaves the band. The check reads chip 0's run state (register 0x56 of the WX4818N, low byte:
0 off, 1 receive; docs/spec/rf-wx4818n.md 2). A board's own test: skipped other_board on any other radio
(tests/hil/hil_plugin.py)."""
import time

import pytest

from rfoundry_hil import diag_lines, find, skip

BCAST_HZ = 100100000  # an odd tenth, on every broadcast receiver's grid
VHF_HZ = 146520000    # a VHF simplex frequency for the channel receiver; the test only listens


def tune(radio, hz):
    radio.link.vfo_set(hz)
    return radio.wait_for(lambda v: v.get("rx_hz") == str(hz), 3.0, what=f"VFO at {hz}")


def side_a_run_state(radio):
    return radio.link.chip_reg(0, 0x56) & 0xFF


def wait_run_state(radio, want, what):
    for _ in range(30):
        if side_a_run_state(radio) == want:
            return
        time.sleep(0.1)
    assert side_a_run_state(radio) == want, what


@pytest.mark.feature("bcast_fm", optional=True)
def test_broadcast_stops_channel_receiver(radio):
    features = radio.features()
    if "BCAST_FM" not in features or not {"VFO", "FM"} <= features:
        skip("not_built", "built without the broadcast receiver or the FM VFO")
    radio.go_home()
    if radio.screen() == "hotspot":
        skip("state", "the radio is in hotspot mode")
    rf = find(diag_lines(radio), "rf ")      # "rf wx wx wx wx": what each slot probed as
    if rf is None or rf.split()[1:2] != ["wx"]:
        skip("no_hw", "chip 0 isn't a WX4818N here (diag: %s): this reads its run state" % rf)
    with radio.vfo_session():
        tune(radio, VHF_HZ)
        wait_run_state(radio, 1, "the channel receiver isn't receiving on a VHF channel")
        v = tune(radio, BCAST_HZ)
        assert v.get("bcast") == "1" and v.get("bcast_fault") == "0", v
        wait_run_state(radio, 0, "the channel receiver stayed on while the broadcast receiver played")
        tune(radio, VHF_HZ)
        wait_run_state(radio, 1, "the channel receiver didn't start again after the broadcast band")
