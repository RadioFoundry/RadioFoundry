# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The die temperature and the over-temperature monitor (docs/spec/radio-features.md 5.8): the sensors view's reading
(the MCU sensor), the board section's calibration source, and the warning through the debug link's test hook
(OP_THERMAL_TEST; nothing transmits).
The halt switches the radio off, so it is a manual step (tests/hil/features.toml)."""
import time

import pytest

from rfoundry_hil import as_int, skip


def _mcu_c10(v):
    """The MCU sensor's temperature in 0.1 C from the sensors view, None where there is none or no reading yet."""
    for i in range(as_int(v.get("sensor.count", "0"))):
        if v.get(f"sensor.{i}.kind") == "mcu":
            dc = v.get(f"sensor.{i}.dc", "-")
            return None if dc == "-" else as_int(dc)
    return None


def _board(radio):
    v = radio.view(["sensors"])
    if "thermal" not in v:
        skip("not_built", "built without CONFIG_THERMAL")
    return v


def _wait(radio, key, want, timeout_s):
    v = {}
    t_end = time.monotonic() + timeout_s
    while time.monotonic() < t_end:
        v = radio.view(["sensors"])
        if v.get(key) == want:
            return v
        time.sleep(0.25)
    raise AssertionError(f"{key} not {want} in {timeout_s} s: {v}")


@pytest.mark.feature("thermal")
def test_mcu_temperature(radio):
    """A reading in the range a running radio can have, and which calibration it uses."""
    v = radio.view(["sensors", "board"])
    c10 = _mcu_c10(v)
    if c10 is None:
        skip("no_hw", "the board lists no MCU sensor (board_t.temp), or it has no reading yet")
    assert -200 <= c10 <= 600, v           # -20 to 60 C: settled, and not already hot
    if "board.mcu_temp_cal" in v:
        assert v["board.mcu_temp_cal"] in ("factory", "one_point", "typical"), v


@pytest.mark.feature("thermal")
def test_thermal_warning_by_test_hook(radio):
    """65 C held 3 s gives the warning (level, count, banner count); the sensor back clears it under 60 C."""
    v = _board(radio)
    if _mcu_c10(v) is None:
        skip("no_hw", "no sensor to read the level back down once the test value is cleared")
    assert v["thermal"] == "ok" and v["thermal.test"] == "0", v
    warnings, popups = as_int(v["thermal.warnings"]), as_int(v["thermal.popups"])
    radio.link.thermal_test(670)
    try:
        v = _wait(radio, "thermal", "warn", 8.0)
        assert v["thermal.test"] == "1" and as_int(v["thermal.c10"]) == 670, v
        assert as_int(v["thermal.warnings"]) == warnings + 1 and as_int(v["thermal.popups"]) == popups + 1, v
        assert v["thermal.off"] == "0", v
    finally:
        radio.link.thermal_test(None)
    v = _wait(radio, "thermal", "ok", 5.0)
    assert v["thermal.test"] == "0", v
