# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""DM-36, RF set-up B, receive only. Register 0x43 changes from 0x3048 on a DMR channel
to 0x3028 for P25 Phase 1 and back on return (hardware-dm36.md 8.5)."""

import pytest

from rfoundry_hil import diag_lines, skip
from test_p25 import p25_ready


@pytest.mark.feature("p25", optional=True)
def test_dm36_p25_filter(radio):
    p25_ready(radio)
    if not any(line.endswith(" rf B") for line in diag_lines(radio)):
        skip("no_hw", "needs RF set-up B")
    if radio.core().get("mode") != "dmr":
        skip("state", "start on a DMR channel")
    snap = radio.snapshot()
    assert radio.link.chip_reg(0, 0x43) == 0x3048, "DMR receive filter"
    try:
        radio.link.dmr_fields(mode="p25")
        radio.wait_for(lambda v: v.get("p25.on") == "1", 3.0, sections=("p25",), what="P25 running")
        assert radio.link.chip_reg(0, 0x43) == 0x3028, "P25 Phase 1 receive filter"
    finally:
        if snap["vfo"] == "1":
            radio.link.dmr_fields(mode="dmr")
        radio.restore(snap)
    radio.wait_for(lambda v: v.get("dmr.active") == "1", 3.0, sections=("dmr",), what="DMR running")
    assert radio.link.chip_reg(0, 0x43) == 0x3048, "DMR receive filter after P25"
