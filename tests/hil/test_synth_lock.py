# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The synthesizer lock watch (docs/spec/radio-features.md 6.2.1): the receiver's synthesizer pushed to a frequency it
can't lock by register writes, then tuned back. Radio only, receive only: nothing keys. The host tests cover the
transmit refusal (radioCoreTest) and the recalibration (bk48xxTest)."""
import pytest

from rfoundry_hil import skip

HOME_HZ = 145500000  # in every one of these radios' VHF band, receive only here
GAP_HZ = 700000000  # in the gap between the synthesizer's two halves on every RF section measured
RF_CHIP = 0  # the RF chip's index for CHIP_REG on these radios
FREQ_LO, FREQ_HI = 0x38, 0x39
# (state register, idle, RX) in each of the chip's register maps: an edge from idle to RX calibrates the VCO
BK48XX_MAP = (0x30, 0x0200, 0xBFF1)  # drivers/rf/bk48xx/bk48xx.h
FD6818_MAP = (0x03, 0x0000, 0xBFF1)  # drivers/rf/fd6818/fd6818_io.h


def tune(radio, hz):
    radio.link.vfo_set(hz)
    return radio.wait_for(lambda v: v.get("rx_hz") == str(hz), 3.0, what=f"VFO at {hz}")


def register_map(radio):
    """Which register map the radio's driver uses: the one whose state register holds the RX word (some buses read bit 2
    of it as 1). Called while the radio receives"""
    held = {m[0]: radio.link.chip_reg(RF_CHIP, m[0]) & 0xFFFF for m in (BK48XX_MAP, FD6818_MAP)}
    found = [m for m in (BK48XX_MAP, FD6818_MAP) if held[m[0]] & ~4 == m[2]]
    assert len(found) == 1, f"the RX word in one state register expected: {({hex(r): hex(v) for r, v in held.items()})}"
    return found[0]


def force(radio, regs, hz):
    """The chip on hz by register writes, past the firmware's band check"""
    state, idle, rx = regs
    L, f = radio.link, hz // 10
    L.chip_reg(RF_CHIP, state, idle)
    L.chip_reg(RF_CHIP, FREQ_LO, f & 0xFFFF)
    L.chip_reg(RF_CHIP, FREQ_HI, f >> 16)
    L.chip_reg(RF_CHIP, state, rx)


@pytest.mark.feature("synth_lock")
@pytest.mark.needs_switch("SYNTH_LOCK")
def test_lock_lost_and_back(radio):
    if radio.core().get("rx_unlocked") is None:
        skip("not_built", "built without the lock watch (CONFIG_SYNTH_LOCK: no rx_unlocked view key)")
    rf = radio.link.support().get("hw.rf", "")
    if not rf.startswith(("BK4819 ", "BK4829 ", "FD6818 ")):
        skip("no_hw", "this test forces a lost lock by register writes on a BK4819, BK4829 or FD6818; the RF chip is "
             f"{rf or 'not named'}")
    if "VFO" in radio.features() and "FM" not in radio.features():
        skip("not_built", "built with the VFO but without FM")
    radio.go_home()
    if "VFO" not in radio.features():
        # The channel the radio is on, and its own frequency written back: nothing here retunes it from the host
        home = int(radio.core()["rx_hz"])
        radio.wait_for(lambda v: v.get("rx_unlocked") == "0", 2.0, what="locked at the start")
        regs = register_map(radio)
        force(radio, regs, GAP_HZ)
        try:
            radio.wait_for(lambda v: v.get("rx_unlocked") == "1", 2.0, what="lock lost reported")
        finally:
            force(radio, regs, home)
        radio.wait_for(lambda v: v.get("rx_unlocked") == "0", 2.0, what="locked again")
        return
    with radio.vfo_session():
        tune(radio, HOME_HZ)
        radio.wait_for(lambda v: v.get("rx_unlocked") == "0", 2.0, what="locked at the start")
        force(radio, register_map(radio), GAP_HZ)
        try:
            # 8 polls of 25 ms, a recalibration that doesn't help, then lost: well inside 2 s
            radio.wait_for(lambda v: v.get("rx_unlocked") == "1", 2.0, what="lock lost reported")
        finally:
            tune(radio, HOME_HZ + 25000)  # a retune writes the frequency and calibrates again
            tune(radio, HOME_HZ)
        radio.wait_for(lambda v: v.get("rx_unlocked") == "0", 2.0, what="locked again after the retune")
