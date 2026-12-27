# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The hardware watchdog (docs/spec/watchdog.md): the view section, the longest idle gap, and the bench tests that stop
the feeds on purpose and must end in a reset. Those restart the radio: opt-in with --allow-reboot (marker reboot)."""
import time

import pytest

from rfoundry_hil import DebugLinkError, as_int, skip
from rfoundry_debug import WATCHDOG, WDT_OP_TEST, WDT_TESTS


def _view(radio):
    v = radio.view(["watchdog"])
    if v.get("watchdog.built") != "1":
        skip("not_built", "built without CONFIG_WATCHDOG")
    return v


def _cause(radio):
    """The reset section (the restart cause), None on a build without it."""
    try:
        c = radio.view(["reset"])
    except (DebugLinkError, ValueError, KeyError):
        return None             # a firmware older than the section
    return c if c.get("reset.built") == "1" else None




@pytest.mark.feature("watchdog")
def test_watchdog_running(radio):
    """Started and fed: a timeout, the feed count going up, and the idle task's longest gap well inside the timeout.
    The gap is measured from a clear: since the start it also holds work that feeds the watchdog itself (a SPI NAND
    board's codeplug write, docs/spec/watchdog.md 4), seconds on some radios."""
    v = _view(radio)
    timeout = as_int(v["watchdog.timeout_ms"])
    assert 1000 <= timeout <= 32000, v
    assert v.get("watchdog.starving") == "0", v
    feeds = as_int(v["watchdog.feeds"])
    radio.link.watchdog_clear_gap()
    time.sleep(2.0)
    v2 = _view(radio)
    assert as_int(v2["watchdog.feeds"]) > feeds, (v, v2)
    assert as_int(v2["watchdog.max_gap_ms"]) < timeout // 2, v2


@pytest.mark.feature("watchdog")
def test_watchdog_test_refused_without_token(radio):
    _view(radio)
    with pytest.raises(DebugLinkError) as e:
        radio.link.request(WATCHDOG, bytes([WDT_OP_TEST, WDT_TESTS["starve"], 0, 0, 0, 0]))
    assert e.value.status == 7     # refused: no starving the watchdog without the token


@pytest.mark.feature("watchdog")
@pytest.mark.reboot
@pytest.mark.parametrize("kind", ["starve", "spin", "irq-off"])
def test_watchdog_resets(radio, kind):
    """Stop the feeds three ways: the radio must reset within the timeout (plus the restart) and come back fed."""
    timeout_s = as_int(_view(radio)["watchdog.timeout_ms"]) / 1000.0
    up_before = as_int(radio.view(["link"])["uptime_ms"])
    t0 = time.monotonic()
    radio.link.watchdog_test(kind)
    radio.link.close()
    # The feeds stop 100 ms after the reply (WDT_TEST_DELAY_MS), and the reset comes up to a feed period past the
    # timeout. A radio that answers at once on a direct UART otherwise still answers from before the reset
    time.sleep(timeout_s + 1.5)
    # The timeout is nominal: an RC-clocked watchdog may run up to a third longer (a GD32's IRC40K allows 30 kHz). A
    # starved radio still answers until the reset, so it is asked again until its uptime shows the restart
    deadline = t0 + timeout_s * 1.4 + 2.0
    while True:
        radio.reconnect(timeout_s + 30.0, "the watchdog reset")
        back_s = time.monotonic() - t0
        up_after = as_int(radio.view(["link"])["uptime_ms"])
        if up_after < back_s * 1000.0 or time.monotonic() > deadline:
            break
        radio.link.close()
        time.sleep(0.5)
    # Up for less than the time since the test started: it restarted. (Against up_before alone, a test run right after
    # the previous one's restart reads a radio that restarted as one that didn't.)
    assert up_after < back_s * 1000.0, ("the radio didn't restart", up_before, up_after, back_s)
    # the reset came within the timeout: what the radio has been up for plus the timeout covers the time since the test
    assert back_s <= timeout_s + up_after / 1000.0 + 3.0, (back_s, timeout_s, up_after)
    v = _view(radio)
    assert v.get("watchdog.starving") == "0", v
    # The next start says it was the watchdog (crash-log.md 1.3): by the chip's flag, or on a chip without one by the
    # kept memory and no software mark ("warm"), with the run's uptime the tick kept
    c = _cause(radio)
    if c is not None:
        assert c["reset.cause"] in ("watchdog", "warm"), c
        assert c.get("reset.why", "none") == "none", c    # nobody asked for it
        assert as_int(c["reset.uptime_ms"]) > up_before, (c, up_before)


@pytest.mark.feature("watchdog")
@pytest.mark.reboot
def test_reset_cause_reboot(radio):
    """A reboot the radio was asked for reads back as software, not the watchdog (crash-log.md 1.3)."""
    if _cause(radio) is None:
        skip("not_built", "built without CONFIG_CRASH_LOG")
    up_before = as_int(radio.view(["link"])["uptime_ms"])
    radio.link.reboot(0, radio.link.chip()["token"])
    radio.link.close()
    time.sleep(2.0)
    radio.reconnect(60.0, "the watchdog reset")
    c = _cause(radio)
    assert c["reset.cause"] == "software", c
    assert c.get("reset.why", "debuglink") == "debuglink", c    # firmware before reset.why has no key
    assert as_int(c["reset.uptime_ms"]) >= up_before, (c, up_before)
