# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Fox hunt (docs/spec/radio-features.md, "Fox hunt") on the radio, through the debug link's hunt section and RADIO
op 45. The radio's FM VFO is tuned to --fm-mhz, no sub-audio tone.

test_fox_hunt_controls (nothing transmits): the hunt starts on the FM VFO (hunt.on=1, hunt.why=0). Attenuator step 2:
hunt.offset_khz above 0 and hunt.rx_hz the VFO's plus that. When the radio can receive a harmonic (hunt.harms past bit 1), the next one tunes
hunt.rx_hz to that multiple of the VFO's frequency. The sound and Listen take each value. Off: hunt.on=0,
hunt.why=1 (stopped) and the receiver back on the VFO's own frequency.

test_fox_hunt_attenuator_level (rf, bench_service: the bench board's FM transmitter sends a carrier into the radio):
with the bench's carrier on --fm-mhz, the reading at attenuator step 2 against step 0: it falls by at least 6 dB. The
margin is a first guess: the detune is uncalibrated, and the bench's measurement of each step sets it.
"""
import time

import pytest

from hil_config import rig
from rfoundry_hil import skip
from test_fm_tx import fm_vfo, set_fm  # noqa: F401  (fm_vfo: the fixture)

CARRIER = [{"kind": "tone", "hz": 1000, "s": 8.0, "level": 0.6}]


def hunt(radio):
    return radio.view(["hunt"])


def start(radio):
    if "FOX_HUNT" not in radio.features():
        skip("not_built", "built without CONFIG_FOX_HUNT")
    set_fm(radio, False, "none", 0)
    radio.link.hunt("on")
    v = radio.wait_for(lambda v: v.get("hunt.on") == "1" or v.get("hunt.why") not in (None, "0"), 2.0,
                       sections=("hunt",), what="the hunt started or refused")
    assert v.get("hunt.on") == "1", f"the hunt didn't start on the FM VFO: {v}"
    return v


def step(radio, n):
    radio.link.hunt("step", n)
    return radio.wait_for(lambda v: v.get("hunt.step") == str(n), 2.0, sections=("hunt",), what=f"attenuator step {n}")


def settle(radio, seconds=1.0):
    """The meter's average after the reading has settled (100 ms smoothing; a retune starts it over)"""
    time.sleep(seconds)
    return hunt(radio)


@pytest.mark.feature("fox_hunt")
@pytest.mark.needs_switch("VFO_FM")
def test_fox_hunt_controls(fm_vfo):
    radio = fm_vfo
    try:
        v = start(radio)
        vfo_hz = int(radio.core()["rx_hz"])
        assert int(v["hunt.rx_hz"]) == vfo_hz and v.get("hunt.harm") == "1", v
        v = step(radio, 2)
        off = int(v["hunt.offset_khz"])
        assert off > 0 and int(v["hunt.rx_hz"]) == vfo_hz + off * 1000, v
        v = step(radio, 0)
        assert int(v["hunt.rx_hz"]) == vfo_hz and v.get("hunt.offset_khz") == "0", v
        harms = int(v["hunt.harms"], 16)
        if harms & ~0b11:
            radio.link.hunt("harm", "next")
            v = radio.wait_for(lambda v: v.get("hunt.harm") != "1", 2.0, sections=("hunt",), what="the next harmonic")
            n = int(v["hunt.harm"])
            assert harms >> n & 1 and int(v["hunt.rx_hz"]) == vfo_hz * n, v
            radio.link.hunt("harm", 1)
            radio.wait_for(lambda v: v.get("hunt.harm") == "1" and int(v["hunt.rx_hz"]) == vfo_hz, 2.0,
                           sections=("hunt",), what="back on the fox's frequency")
        else:
            print(f"no harmonic of {vfo_hz} Hz in the radio's bands now: harmonics not checked")
        for a in ("off", "ticks"):
            radio.link.hunt("audio", a)
            radio.wait_for(lambda v, a=a: v.get("hunt.audio") == a, 2.0, sections=("hunt",), what=f"sound {a}")
        for on in (1, 0):
            radio.link.hunt("listen", on)
            radio.wait_for(lambda v, on=on: v.get("hunt.listen") == str(on), 2.0, sections=("hunt",),
                           what=f"Listen {on}")
    finally:
        radio.link.hunt("off")
    v = radio.wait_for(lambda v: v.get("hunt.on") == "0", 2.0, sections=("hunt",), what="the hunt stopped")
    assert v.get("hunt.why") == "1", v
    assert radio.core()["rx_hz"] == str(vfo_hz)


@pytest.mark.feature("fox_hunt")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.needs_switch("VFO_FM")
def test_fox_hunt_attenuator_level(fm_vfo, sdr_bench, pytestconfig):
    radio = fm_vfo
    mhz = rig(pytestconfig, "fm-mhz")
    try:
        start(radio)
        with sdr_bench.lease():
            tx = sdr_bench.fm_tx_start(mhz, CARRIER)
            time.sleep(1.0)
            a = settle(radio)
            step(radio, 2)
            b = settle(radio)
            tx.wait(10)
    finally:
        radio.link.hunt("off")
    raw0, raw2 = int(a["hunt.raw"]), int(b["hunt.raw"])
    print(f"step 0: {raw0} dBm; step 2: {raw2} dBm, offset {b.get('hunt.offset_khz')} kHz")
    if raw0 < -110:
        skip("bench", f"the bench's carrier reads {raw0} dBm at the radio: too weak to see a step")
    assert raw0 - raw2 >= 6, f"detuning took {raw0 - raw2} dB off the reading"
