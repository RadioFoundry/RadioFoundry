# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""PTT held while a data burst list wakes a repeater that never answers (opt-in RF: --allow-rf and a bench receiver).
The list fails, and the held PTT's over follows with wake-ups of its own. Those must go out on the air: the radio
task once released the board's keying in the poll between the two, and the over showed TX while its bursts went out
with the transmitter off.

The radio's DMR test channel is made duplex for the run (its TX frequency kept, RX moved to a quiet frequency, so no
repeater is ever heard; --allow-codeplug-write, restored after). The bench receiver counts the CSBKs on the TX
frequency twice: a call alert alone, then a call alert with PTT pressed while it wakes. The second count must be
larger: the over's wake-ups are on the air too."""
import time

import pytest

from rfoundry_hil import skip

WATCH_S = 25.0          # the list's wake-ups and retries, and the over's
PTT_AFTER_S = 0.3       # PTT pressed this long into the list's wake-up
PTT_S = 8.0             # held at most this long (the over ends once denied)
ALERT_TO = 9990001      # the call alert's target: nobody answers, no repeater is up


def _csbks(rows):
    return sum(r.get("kind") == "CSBK" for r in rows)


@pytest.mark.feature("dmr_voice", optional=True)
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_rx
@pytest.mark.codeplug_write
@pytest.mark.hil_channels("dmr")
def test_dmr_data_ptt_held(radio, sdr_bench):
    import cps_client
    if "DMR" not in radio.features():
        skip("not_built", "built without DMR")
    radio.go_home()
    radio.hil_channel("dmr")
    radio.lowest_power()
    d = radio.view(["dmr", "core"])
    if int(d["dmr.own_id"]) == 0:
        skip("state", "the radio has no DMR ID (dmr.own_id=0)")
    if radio.view().get("set.tx_inhibit") == "1":
        skip("state", "the radio's TX inhibit is on (set.tx_inhibit=1)")
    number = int(d["channel_number"])
    tx_hz = int(d["tx_hz"])
    rx_hz = tx_hz + (5000000 if tx_hz > 300000000 else 600000)  # a repeater's input offset: nothing answers there
    tx_mhz = tx_hz / 1e6

    def edit(img):
        cps_client.set_channel_rx(img, number, rx_hz)

    def run(ptt):
        """CSBKs on the TX frequency over WATCH_S from a call alert, PTT pressed into its wake-up or not. With PTT:
        also the over's last phase and error"""
        lis = sdr_bench.bursts_start(tx_mhz, seconds=WATCH_S)
        radio.link.call_alert(ALERT_TO)
        phases = []
        if ptt:
            time.sleep(PTT_AFTER_S)
            t0 = time.monotonic()
            radio.link.ptt(True, int(PTT_S * 1000) + 500)
            while time.monotonic() < t0 + PTT_S:
                x = radio.view(["dmr"])
                if not phases or phases[-1] != x.get("dmr.phase"):
                    phases.append(x.get("dmr.phase"))
                if x.get("dmr.phase") == "tx_denied":
                    break
                time.sleep(0.1)
            radio.link.ptt(False)
        rows, _ = sdr_bench.bursts_result(lis)
        radio.wait_for(lambda v: v.get("state") != "tx", timeout=10, what="TX ended")
        time.sleep(3)   # the data service's retries over
        return _csbks(rows), phases, radio.view(["dmr"]).get("dmr.tx_error")

    with radio.hil_edit(edit):
        radio.wait_for(lambda x: x.get("tx_hz") == str(tx_hz) and x.get("rx_hz") == str(rx_hz), timeout=5,
                       what="the channel's frequencies")
        if radio.view(["dmr"]).get("dmr.rmo") != "1":
            skip("state", "the edited channel isn't taken as a repeater channel (dmr.rmo)")
        radio.tx_gate(True)
        with sdr_bench.lease():
            alone, _, _ = run(False)
            held, phases, err = run(True)
    print(f"CSBKs: call alert alone {alone}, with PTT held {held}; the over's phases {phases}, tx_error {err}")
    assert alone >= 1, f"the call alert's wake-ups weren't heard ({alone} CSBKs): check the bench receiver"
    assert "tx_wakeup" in phases, f"the held PTT never started an over: phases {phases}"
    assert held > alone, (f"the held PTT's over sent nothing on the air: {held} CSBKs with it, {alone} without "
                          f"(phases {phases})")
