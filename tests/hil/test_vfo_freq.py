# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The VFO's frequency over the debug link (docs/spec/debuglink.md, RADIO op 5), radio only, nothing transmitted: with
a TX frequency it sets a split, without one the VFO is simplex, whatever split it had. vfo_session puts the VFO back."""
from rfoundry_hil import skip

import pytest


@pytest.mark.feature("vfo_fm")
def test_vfo_frequency_is_simplex_unless_a_tx_is_given(radio):
    if not {"VFO", "FM"} <= radio.features():
        skip("not_built", "built without the FM VFO")
    radio.go_home()
    if radio.screen() == "hotspot":
        skip("state", "the radio is in hotspot mode")
    rx, tx, simplex = 438000000, 430400000, 431400000
    for hz in (rx, tx, simplex):
        radio.skip_out_of_band(hz)
    L = radio.link
    with radio.vfo_session():
        L.vfo_set(rx, tx)
        radio.wait_for(lambda v: v.get("rx_hz") == str(rx) and v.get("tx_hz") == str(tx), what="a split VFO")
        L.vfo_set(simplex)
        radio.wait_for(lambda v: v.get("rx_hz") == str(simplex) and v.get("tx_hz") == str(simplex), what="simplex")
