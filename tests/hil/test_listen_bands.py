# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The receive-only bands (docs/spec/airband-and-broadcast.md): the FM VFO tuned into the air band is received in AM,
tuned into the broadcast band it plays on the broadcast receiver. Radio only: nothing keys, since a fault in the TX
refusal would put the radio on the air in a band it must never transmit in. The host tests cover the refusal."""
import contextlib

import pytest

from rfoundry_debug import DebugLinkError
from rfoundry_hil import skip

AIR_HZ = 118000000  # an air band frequency on the 25 kHz grid
BCAST_HZ = 100100000  # an odd tenth, on every broadcast receiver's grid
BCAST2_HZ = 96500000  # a second one, for a retune while the first plays


def tune(radio, hz):
    radio.link.vfo_set(hz)
    return radio.wait_for(lambda v: v.get("rx_hz") == str(hz), 3.0, what=f"VFO at {hz}")


def need_vfo(radio, switch):
    # the feature marker only files the test under its checklist feature (bringup_plugin.py); the switch decides
    if switch not in radio.features():
        skip("not_built", f"built without CONFIG_{switch} (no such receiver on this radio, or switched off)")
    if not {"VFO", "FM"} <= radio.features():
        skip("not_built", "built without the FM VFO")
    radio.go_home()
    if radio.screen() == "hotspot":
        skip("state", "the radio is in hotspot mode")


@pytest.mark.feature("am_rx")
def test_air_band_am(radio):
    need_vfo(radio, "AM_RX")
    with radio.vfo_session():
        v = tune(radio, AIR_HZ)
        if v.get("am_fault") == "1":
            skip("no_hw", "the board refused AM at 118 MHz: no AM receiver on this unit (or not calibrated)")
        assert v.get("am") == "1" and v.get("bcast") == "0", v
        assert v.get("mode") == "fm", v


@pytest.mark.feature("bcast_fm")
def test_broadcast_receiver(radio):
    need_vfo(radio, "BCAST_FM")
    # Audible, so the speaker path is on: a board whose amplifier upsets the tuner fails the retune or the readback
    with contextlib.suppress(DebugLinkError):  # a radio whose MCU can't set the volume plays at its knob's level
        radio.link.volume(3)
    try:
        with radio.vfo_session():
            for hz in (BCAST_HZ, BCAST2_HZ):
                v = tune(radio, hz)
                assert v.get("bcast") == "1" and v.get("am") == "0", v
                assert v.get("bcast_fault") == "0", f"the broadcast receiver didn't answer at {hz}"
                radio.wait_for(lambda x, k=str(hz // 1000): x.get("bcast_khz") == k, 3.0,
                               what=f"the broadcast receiver reporting {hz // 1000} kHz")
    finally:
        with contextlib.suppress(DebugLinkError):
            radio.link.volume("knob")
    v = radio.core()
    assert v.get("bcast") == "0", "the broadcast receiver stayed on after the VFO left the band"
