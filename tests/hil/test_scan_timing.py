# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The board's scan timing against the SDR bench (radio-features.md 2, docs/dev/scan-timing.md): a zone of every mode
the radio has, a call keyed on each channel in turn while it scans. Every call is caught on its own channel, three in
four on the scan's first visit, and the silent bench stops nothing. Runs on a default build (the board's values, timed
on the host's clock) and on a bench build (CONFIG_SCAN_BENCH: the radio's clock, and each channel checked parked first).
The sweep that finds the values is tools/bench/scan_tune.py; this checks them.

Writes the codeplug (a bench zone, put back and checked after) and transmits on the bench: --allow-rf. With fewer
clear transmit frequencies than modes the modes take turns, a zone at a time (two frequencies at least)."""

import contextlib
import tempfile

import pytest

import cps_client
import scan_bench as sb
from rfoundry_hil import skip
from rfoundry_debug import as_int

REPS = 3            # calls per channel
SQUELCH = 5         # the default squelch level


def scan_modes(radio, callsign):
    """The modes the radio scans: FM and CTCSS always, DMR, P25, NXDN and YSF where built (NXDN and YSF where their
    receive fits, YSF with a --callsign for its calls)"""
    feats = radio.features()
    modes = ["fm", "ctcss"]
    if "DMR" in feats:
        modes += ["dmr", "dmr_rpt"]
    if "P25" in feats:
        modes.append("p25")
    if "NXDN" in feats:
        from test_nxdn import AIR_FIT_RX
        if (as_int(radio.link.view(["nxdn"]).get("nxdn.fit4800")) or 0) & AIR_FIT_RX:
            modes.append("nxdn")
    if "YSF" in feats and callsign:
        from test_ysf import AIR_FIT_RX
        if (as_int(radio.link.view(["ysf"]).get("ysf.fit")) or 0) & AIR_FIT_RX:
            modes.append("ysf")
    return modes


@contextlib.contextmanager
def setup_skips():
    """A radio or codeplug that can't take the test (scan_bench.SetupError) skips it, once the zone is taken back"""
    try:
        yield
    except sb.SetupError as e:
        skip("state", str(e))


@pytest.mark.feature("scan_timing")
@pytest.mark.rf
@pytest.mark.codeplug_write
@pytest.mark.bench_service
@pytest.mark.bench_modem
def test_scan_timing(radio, sdr_bench, pytestconfig):
    if as_int(radio.link.view(["features"]).get("scan.built"), 0) != 1:
        skip("not_built", "built without CONFIG_SCAN")
    span = sb.bench_span(radio, sdr_bench)
    if span is None:
        skip("bench", "the bench transmits on none of the radio's bands")
    callsign = pytestconfig.getoption("callsign")
    rows, bad = [], {}
    with setup_skips(), sb.port_lock(radio.link.port):     # one scan bench run at a time (the sweep, this test)
        modes = sb.sendable(sdr_bench, scan_modes(radio, callsign))
        probe = radio.codeplug_read()
        lo, hi = cps_client.SETTINGS_AREA
        if cps_client.area_state(bytes(probe[lo:hi])) != "valid":
            # A tag in an area the radio didn't have can't be taken back (codeplug-settings.md 6)
            modes = [m for m in modes if m not in sb.STORED]
        # The zone's channels are the rig's transmit frequencies (tx_mhz) in the bench's span, the clear ones
        tx = [round(f * 1e6) for f in pytestconfig.getoption("tx_mhz") or [] if span[0] <= f <= span[1]]
        hzs = []
        if len(tx) >= 2:
            hzs, _ = sb.clear_frequencies(radio, sb.alternate(h / 1e6 for h in tx), allowed=tx, say=lambda *a: None)
        if len(hzs) < 2:
            skip("opt_in", f"{len(hzs)} clear transmit frequencies (--tx-mhz) in the bench's span "
                           f"{span[0]:g}-{span[1]:g} MHz; a zone to scan needs two or more")
        for k in range(0, len(modes), len(hzs)):
            part = modes[k:k + len(hzs)]
            plan = sb.bench_plan(probe, hzs, part)
            with radio.hil_edit(lambda img, plan=plan: sb.make_bench_zone(img, plan)), \
                    tempfile.TemporaryDirectory() as tmp:
                assert sb.go_to_zone(radio, sb.ZONE_NAME) == len(plan)
                signals = sb.Signals(sdr_bench, 4.0, tmp)
                signals.callsign = callsign
                run = sb.Bench(radio, sdr_bench, signals, plan)
                with sb.scan_settings(radio), sb.squelch_at(radio, SQUELCH):
                    run.onsets(part, SQUELCH)
                    if sb.has_bench_view(radio):    # parked first: a channel the radio can't hear isn't a timing fault
                        bad.update(run.gate(part, SQUELCH))
                        if bad:
                            break
                    rows += run.timing("board", part, REPS)
    print("\n" + sb.table(rows))
    assert sb.clean(rows), "the board's scan timing missed calls, stopped wrongly or caught too few on the first " \
                           "visit:\n" + sb.table(rows)
    if bad:         # after the check: a zone timed before this one keeps its result
        skip("bench", "channels failed parked (bench or RF): " +
             ", ".join(f"{h / 1e6:.4f} {why}" for h, why in bad.items()))
