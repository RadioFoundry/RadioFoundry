# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""DM-32UV receive gain table (docs/spec/hardware-dm32.md 8.4): the FD6818's 0x13 word in force (`board.rx_gain`, read
from the chip) after a tune inside and outside the hot band. The in-band word tells the set-up: A's normal 0x037E takes
0x03FF from 761 MHz, B's 0x03DF stays everywhere. Receives only, never keys. A board's own test: skipped other_board
on any other radio (tests/hil/hil_plugin.py), no_hw where a frequency is outside the radio's bands."""
import rfoundry_hil
import pytest

IN_BAND_HZ = 430_287_500
HOT_HZ = 851_012_500
HOT_WORD = {0x037E: 0x03FF, 0x03DF: 0x03DF}     # the in-band word (the set-up) -> the word at HOT_HZ


def gain_word(radio, hz):
    radio.link.vfo_set(hz)
    radio.wait_for(lambda v: v.get("rx_hz") == str(hz), what=f"tuned to {hz} Hz")
    v = radio.view(["board"])
    if "board.rx_gain" not in v:
        rfoundry_hil.skip("no_hw", "no board.rx_gain key (not an FD6818 receive gain table)")
    return int(v["board.rx_gain"], 16)


@pytest.mark.feature("rx_ext")
def test_rx_gain_table(radio):
    radio.skip_out_of_band(IN_BAND_HZ)
    radio.skip_out_of_band(HOT_HZ)
    with radio.vfo_session():
        normal = gain_word(radio, IN_BAND_HZ)
        assert normal in HOT_WORD, f"in-band 0x13 = 0x{normal:04x}, not a known set-up's word"
        assert gain_word(radio, HOT_HZ) == HOT_WORD[normal]
        assert gain_word(radio, IN_BAND_HZ) == normal
