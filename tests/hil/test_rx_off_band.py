# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""A stored channel outside the radio's bands (docs/spec/radio-features.md 6.2.2): silent, no signal, no DMR stack, and the
next channel works as before. Radio only, receive only: nothing keys. The host tests cover the transmit refusal, scan,
dual watch and trunking (radioCoreTest)."""
import pytest

from rfoundry_hil import skip


@pytest.mark.feature("fm")
@pytest.mark.hil_channels("dmr", "off_band", "off_band_fm")
def test_off_band_channel_is_silent(radio):
    if radio.core().get("rx_off_band") is None:
        skip("not_built", "a build from before the rx_off_band view key")
    if "DMR" not in radio.features():
        skip("not_built", "built without DMR")
    radio.hil_channel("dmr")
    radio.wait_for(lambda v: v.get("rx_off_band") == "0" and v.get("dmr.active") == "1", 3.0,
                   sections=("core", "dmr"), what="DMR running on the DMR channel")
    radio.hil_channel("off_band")
    v = radio.wait_for(lambda v: v.get("rx_off_band") == "1" and v.get("noise") == "255", 3.0,
                       sections=("core", "dmr"), what="the DMR channel outside the bands reported")
    assert v.get("dmr.active") == "0", "the DMR stack still runs, on the last channel's frequency"
    assert v.get("state") == "idle"
    radio.hil_channel("off_band_fm")
    radio.wait_for(lambda v: v.get("rx_off_band") == "1" and v.get("noise") == "255", 3.0,
                   what="the FM channel outside the bands reported")
    try:
        radio.link.monitor(True)
        v = radio.wait_for(lambda v: v.get("monitor") == "1", 2.0, what="Monitor on")
        assert v.get("state") == "idle", "Monitor opened a channel the radio can't hear"
    finally:
        radio.link.monitor(False)
    radio.hil_channel("dmr")
    radio.wait_for(lambda v: v.get("rx_off_band") == "0" and v.get("dmr.active") == "1", 3.0,
                   sections=("core", "dmr"), what="DMR running again")
