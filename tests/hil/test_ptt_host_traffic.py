# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Host traffic on the debug link never makes a PTT press, radio only, never transmits.

On radios whose PTT pin is also the programming cable's host-to-radio serial line, every 0 bit the host sends pulls
the pin low. The firmware ignores the pin while bytes arrive and for 50 ms after, and then needs it low for 20 ms
(drivers/input/sharedptt, docs/spec/gotchas.md 16.2). The test polls the radio in bursts whose gaps fall on both sides
of the 50 ms gate, the pattern that keyed a radio during PPP (2026-10-22, hardware-dm32.md 6.2), with some requests back to back. The
engine's PTT press count (`input.ptt_downs`) must not move and the radio must never show `tx`. TX inhibit is on for
the run (RAM, put back after), so a press, if one came, transmits nothing. On a radio with no shared pin the test
passes trivially, so it runs on every board.

test_line_noise_no_ptt sends noise instead (issue #877): 0x55 at 6000 baud, a 3 kHz square the radio's UART at 115200
receives only as flagged characters, never a good byte. The key scan, 30 cycles of it, can read the low half every
time. Opt-in with --mic-inject (it drives the serial line at a low baud rate, as test_mic_uart_inject does), a local
serial port, nothing else on it; TX inhibit on, so it never transmits.
"""
import random
import time

import pytest
import serial

from rfoundry_hil import skip
from test_mic_uart_inject import resync

POLL_S = 30.0               # the owner's first gate check was 30 s of polling (hardware-db25d.md); the PPP
                            # failure made about one press a minute
GAP_MIN_S, GAP_MAX_S = 0.040, 0.120     # around the 50 ms gate
BACK_TO_BACK = 0.15         # share of requests sent with no gap
NOISE_BAUD = 6000           # 0x55: a 3 kHz square, exactly 30 cycles per 10 ms key scan
NOISE_S = 2.0               # per run: 10 s of it hung a radio (issue #878), 2.5 s never did
NOISE_RUNS = 8              # whether the scans land on the low half is chance (2 runs of 4 pressed before the fix)


def ptt_downs(radio):
    v = radio.view(["link"])
    if "input.ptt_downs" not in v:
        skip("not_built", "this build has no input.ptt_downs")
    return int(v["input.ptt_downs"])


def test_host_traffic_no_ptt(radio):
    before_inhibit = radio.view().get("set.tx_inhibit")
    if before_inhibit is None:
        skip("not_built", "this build has no set.tx_inhibit")
    radio.link.setting("tx_inhibit", 1)
    try:
        radio.log()                     # empty the ring
        downs = ptt_downs(radio)
        rnd = random.Random(126)
        polls, states = 0, set()
        end = time.monotonic() + POLL_S
        while time.monotonic() < end:
            states.add(radio.core().get("state"))
            polls += 1
            if rnd.random() >= BACK_TO_BACK:
                time.sleep(rnd.uniform(GAP_MIN_S, GAP_MAX_S))
        after = ptt_downs(radio)
        _, log = radio.log()
    finally:
        time.sleep(0.06)                # the radio request rate limit
        radio.link.setting("tx_inhibit", int(before_inhibit))
    print(f"\n{polls} polls in {POLL_S:g} s, input.ptt_downs {downs} -> {after}, states {sorted(map(str, states))}")
    presses = [line for line in log.splitlines() if "input: PTT down" in line]
    assert after == downs, f"{after - downs} PTT press(es) during host traffic alone: {presses}"
    assert "tx" not in states, states


@pytest.mark.feature("debuglink", optional=True)
def test_line_noise_no_ptt(radio, pytestconfig):
    if not pytestconfig.getoption("--mic-inject"):
        skip("opt_in", "sends a 3 kHz square on the radio's serial line: run with --mic-inject")
    port = str(radio.link.port)
    if "://" in port or not isinstance(radio.link.s, serial.Serial):
        skip("bench", f"the radio is on {port}: the noise needs a local serial port (run on the host the cable is "
                      "plugged into, by its device path)")
    before_inhibit = radio.view().get("set.tx_inhibit")
    if before_inhibit is None:
        skip("not_built", "this build has no set.tx_inhibit")
    radio.link.setting("tx_inhibit", 1)
    s = radio.link.s
    try:
        downs = ptt_downs(radio)
        for _ in range(NOISE_RUNS):
            time.sleep(0.1)                 # past the guard after the radio's reply, so the gate meets the noise open
            s.baudrate = NOISE_BAUD
            try:
                s.write(b"\x55" * int(NOISE_BAUD / 10 * NOISE_S))
                s.flush()                       # drained: the noise has been on the line
            finally:
                s.baudrate = 115200
            time.sleep(0.3)
            resync(radio)
        after = ptt_downs(radio)
        state = radio.core().get("state")
    finally:
        time.sleep(0.06)                # the radio request rate limit
        radio.link.setting("tx_inhibit", int(before_inhibit))
    print(f"\n{NOISE_RUNS} x {NOISE_S:g} s of 0x55 at {NOISE_BAUD} baud, input.ptt_downs {downs} -> {after}")
    assert after == downs, f"{after - downs} PTT press(es) from noise on the serial line alone"
    assert state != "tx", state
