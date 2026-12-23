# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The talk permit in the air-framed modes (docs/spec/radio-features.md 4.0; opt-in: --allow-rf; radio_tx, the radio
only, at its lowest power). DMR's is test_dmr_tx.py's.

test_talk_permit_air[p25|nxdn|ysf]: the VFO in the mode on --p25-mhz, --nxdn-mhz or --ysf-mhz, keyed for PTT_S. The
radio counts a beep (beep.played) by the time it is on air: once keyed, or before that on a board whose beeps can't
sound then. Nothing else beeps in between, so that one is the talk permit. The volume is held above 0 for the over, since
a silent radio plays no beep."""
import time

import pytest

from hil_config import rig
from rfoundry_hil import as_int, skip

AIR_FIT_TX = 0x2
PTT_S = 1.5


def can_tx(radio, mode):
    """Skips where the mode isn't built or this radio can't send it"""
    if mode.upper() not in radio.features():
        skip("not_built", f"built without {mode.upper()}")
    v = radio.view([mode])
    fits = [as_int(x) for k, x in v.items() if k.startswith(f"{mode}.fit")]
    if fits and not any((f or 0) & AIR_FIT_TX for f in fits):
        skip("no_hw", f"the radio's air interface can't transmit {mode.upper()}")
    if v.get("p25v.built") == "0":
        skip("not_built", "built without CONFIG_IMBE (p25v.built=0): PTT is refused")
    vw = mode == "ysf" and v.get("ysf.run.tx_vw", v.get("ysf.tx_vw")) == "1"     # full rate: the P25 codec's
    if mode != "p25" and not vw and radio.view(["dmr"]).get("dmr.codec") != "1":
        skip("not_built", "no vocoder merged in this firmware (dmr.codec=0): PTT is refused")
    if mode == "ysf" and not v.get("ysf.callsign"):
        skip("state", "the radio has no YSF callsign: PTT is refused (ysf.md 5.2)")


@pytest.mark.feature("beep")
@pytest.mark.radio_tx
@pytest.mark.needs_switch("VFO")
@pytest.mark.parametrize("mode", [
    pytest.param("p25", marks=[pytest.mark.needs_switch("P25"), pytest.mark.needs_switch("IMBE")]),
    pytest.param("nxdn", marks=pytest.mark.needs_switch("NXDN")),
    pytest.param("ysf", marks=pytest.mark.needs_switch("YSF"))])
def test_talk_permit_air(radio, pytestconfig, mode):
    hz = round(rig(pytestconfig, f"{mode}-mhz") * 1e6)
    radio.go_home()
    if radio.core().get("hotspot") == "1":
        skip("state", "the radio is in hotspot mode")
    can_tx(radio, mode)
    f = radio.view(["features"])
    silent = f.get("volume.sent") == "0" and f.get("volume.src") not in (None, "none")
    back = {"soft": f.get("volume.step"), "override": f.get("volume.override")}.get(f.get("volume.src"), "knob")
    L = radio.link
    with radio.vfo_session():
        L.vfo_set(hz)
        radio.wait_for(lambda v: v.get("rx_hz") == str(hz), what="VFO tuned")
        if radio.core().get("mode") != mode:
            L.dmr_fields(mode=mode)
        v = radio.wait_for(lambda x: x.get("mode") == mode and x.get(f"{mode}.on") == "1" and
                           x.get(f"{mode}.ready", "1") == "1", 6.0, sections=("core", mode), what=f"{mode} on the VFO")
        assert v.get("tx_hz") == str(hz), f"the VFO transmits on {v.get('tx_hz')}, not {hz}"
        radio.lowest_power()
        try:
            if silent:
                L.volume(3)
                radio.wait_for(lambda x: x.get("volume.sent") != "0", 2.0, sections=("features",), what="the volume up")
            time.sleep(0.5)     # a beep of the setup is over
            played = as_int(radio.view().get("beep.played")) or 0
            L.ptt(True, round(PTT_S * 1000) + 500)
            on_air = radio.wait_for(lambda x: x.get("state") == "tx", 1.4, what="the radio on air")
            time.sleep(0.3)     # a radio that plays it on air has started by now
            now = as_int(radio.view().get("beep.played")) or 0
            time.sleep(max(0.0, PTT_S - 0.3))
        finally:
            try:
                L.ptt(False)
                radio.wait_for(lambda x: x.get("state") != "tx", timeout=3, what="TX ended")
            finally:
                if silent:
                    L.volume(back)
    print(f"{mode}: state {on_air.get('state')}, beep.played +{now - played}")
    assert now - played == 1, f"{now - played} beeps by the time the radio was on air, not the talk permit's one " \
                              "(is Settings > Talk permit off, or a start tone set?)"
