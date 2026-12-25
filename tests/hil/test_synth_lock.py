# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The synthesizer lock watch (docs/spec/radio-features.md 6.2.1): the receiver's synthesizer pushed to a frequency it
can't lock by register writes, then the VFO tuned back. Radio only, receive only: nothing keys. The host tests cover the
transmit refusal (radioCoreTest) and the recalibration (bk48xxTest)."""
import pytest

from rfoundry_hil import skip

HOME_HZ = 145500000  # in every BK48xx radio's VHF band, receive only here
GAP_HZ = 700000000  # in the gap between the synthesizer's two halves on every BK48xx RF section measured
BK48XX_CHIP = 0  # the RF chip's index for CHIP_REG on these radios
BK48XX_STATE, BK48XX_FREQ_LO, BK48XX_FREQ_HI = 0x30, 0x38, 0x39
BK48XX_IDLE, BK48XX_RX = 0x0200, 0xBFF1  # 0x30: a bit 15 edge from idle to RX calibrates the VCO


def tune(radio, hz):
    radio.link.vfo_set(hz)
    return radio.wait_for(lambda v: v.get("rx_hz") == str(hz), 3.0, what=f"VFO at {hz}")


@pytest.mark.feature("synth_lock")
@pytest.mark.needs_switch("SYNTH_LOCK")
def test_lock_lost_and_back(radio):
    if radio.core().get("rx_unlocked") is None:
        skip("not_built", "built without the lock watch (CONFIG_SYNTH_LOCK: no rx_unlocked view key)")
    if not {"VFO", "FM"} <= radio.features():
        skip("not_built", "built without the FM VFO")
    rf = radio.link.support().get("hw.rf", "")
    if not rf.startswith(("BK4819 ", "BK4829 ")):
        skip("no_hw", f"this test forces a lost lock by BK48xx register writes; the RF chip is {rf or 'not named'}")
    radio.go_home()
    with radio.vfo_session():
        tune(radio, HOME_HZ)
        radio.wait_for(lambda v: v.get("rx_unlocked") == "0", 2.0, what="locked at the start")
        f = GAP_HZ // 10
        L = radio.link
        L.chip_reg(BK48XX_CHIP, BK48XX_STATE, BK48XX_IDLE)
        L.chip_reg(BK48XX_CHIP, BK48XX_FREQ_LO, f & 0xFFFF)
        L.chip_reg(BK48XX_CHIP, BK48XX_FREQ_HI, f >> 16)
        L.chip_reg(BK48XX_CHIP, BK48XX_STATE, BK48XX_RX)
        try:
            # 8 polls of 25 ms, a recalibration that doesn't help, then lost: well inside 2 s
            radio.wait_for(lambda v: v.get("rx_unlocked") == "1", 2.0, what="lock lost reported")
        finally:
            tune(radio, HOME_HZ + 25000)  # a retune writes the frequency and calibrates again
            tune(radio, HOME_HZ)
        radio.wait_for(lambda v: v.get("rx_unlocked") == "0", 2.0, what="locked again after the retune")
