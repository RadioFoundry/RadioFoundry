# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""M17 voice receive over the air (docs/spec/m17.md 8.1, 11).

test_m17_voice_rx (opt-in: --allow-rf --m17-mhz MHz; only the bench transmits): on
the VFO at --m17-mhz in M17 with codec memory available (`m17.voice_mem=1`), the bench plays packed 4FSK dibits (4800 baud,
RRC roll-off 0.5, 2400 Hz outer deviation) from a voice stream file. The file must carry a plain-voice link setup
frame matching the VFO CAN filter, Codec 2 payload frames for known speech, and an end marker. `m17tool.py gen --stream` emits only zeroed TYPE and dummy
payload, so it is not a compatible source yet.

Set `RFOUNDRY_HIL_M17_VOICE_DIBITS` to such a file (the same packed dibit format as `m17tool.py gen` and
`test_m17_message.py`). Until the repository ships one, the test skips with kind `opt_in` and the owner can tune the selected image to a compatible M17 source, confirm speech, and compare the same counters manually.

Pass (automated): `m17v.rx_frames` increases by at least `MIN_RX_FRAMES` with `m17v.rx_lost=0`; `m17.voice_mem` stays
1 before and after; lost and underrun counters are printed. On firmware with the `m17_rx` view, the call's receive FEC
(`m17v.last_fec_*`, docs/spec/m17.md 9.2) is printed, and the bench's clean signal must have no frame over the limit
and no failed LICH. Pass (owner): intelligible speech from the speaker (counters
alone prove receive-path activity, not audio quality).

Transmit: RFOUNDRY_HIL_M17_SPEAK=1 python3 -m pytest tests/hil/test_m17_voice.py::test_m17_voice_tx_off_air -v -s --allow-rf --allow-service-stop --m17-mhz MHz
The operator must be ready to speak a known phrase at the microphone during the timed PTT.
Confirm intelligibility separately on a compatible receiver; the capture checks only encoded structure and variation.
"""
import os
import subprocess
import sys
import tempfile
import time

import pytest

from hil_config import rig
from rfoundry_debug import DebugLinkError, ST_BAD_ARG
from rfoundry_hil import as_int, skip
from test_m17 import m17_view

AIR_FIT_RX = 0x1
BAUD = 4800
DEV_HZ = 2400
FSK4_HEX_MAX = 8192
MIN_RX_FRAMES = 16
VOICE_DIBITS_ENV = "RFOUNDRY_HIL_M17_VOICE_DIBITS"


def voice_dibits():
    path = os.environ.get(VOICE_DIBITS_ENV)
    if not path:
        skip("opt_in", "no compatible M17 voice stream dibits: set "
                      f"{VOICE_DIBITS_ENV} to packed voice dibits (plain-voice LSF and Codec 2 payload); "
                      "m17tool.py gen --stream is not voice-capable yet")
    path = os.path.expanduser(path)
    if not os.path.isfile(path):
        skip("opt_in", f"M17 voice dibits file missing or not a file: {path}")
    return path


def m17v_counts(view):
    counts = {k: as_int(view.get(k)) for k in ("m17v.rx_frames", "m17v.rx_lost", "m17v.rx_underruns")}
    assert all(value is not None for value in counts.values()), view
    return counts


@pytest.mark.feature("m17_voice", owner="confirm intelligible speech from the speaker after the counters pass")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.needs_switch("M17")
@pytest.mark.needs_switch("M17_VOICE")
@pytest.mark.needs_switch("VFO")
def test_m17_voice_rx(radio, sdr_bench, pytestconfig):
    path = voice_dibits()
    mhz = rig(pytestconfig, "m17-mhz",
              "the M17 voice test frequency (the radio's VFO; test_m17_voice_rx)")
    hz = round(mhz * 1e6)
    m17_view(radio)
    with open(path, "rb") as f:
        data = f.read()
    if not data:
        skip("state", f"the voice dibits file is empty: {path}")
    n = len(data) * 4
    if n > FSK4_HEX_MAX:
        skip("state", f"the voice stream holds {n} symbols, past {FSK4_HEX_MAX}")

    with radio.vfo_session():
        radio.link.vfo_set(hz)
        radio.wait_for(lambda x: x.get("rx_hz") == str(hz), what="VFO tuned")
        radio.link.dmr_fields(mode="m17")
        v0 = radio.wait_for(lambda x: x.get("mode") == "m17" and x.get("m17.on") == "1", 3.0,
                            sections=("core", "m17", "m17_voice"), what="M17 on the VFO")
        if (as_int(v0.get("m17.fit")) or 0) & AIR_FIT_RX == 0:
            skip("no_hw", "the radio's air interface can't receive M17")
        if v0.get("m17.voice_mem") != "1":
            skip("state", "the tuned M17 channel has no codec memory")
        c0 = m17v_counts(v0)
        with sdr_bench.lease():
            tx = sdr_bench.tx_start("fsk4", mhz, None, max_s=n / BAUD + 2, symbols=n, hex=data.hex(),
                                    shape="rrc", baud=BAUD, dev_hz=DEV_HZ, clip_hz=4064)
            done = tx.wait(n / BAUD + 30)
            assert not done.get("cut"), done
        v1 = radio.wait_for(lambda x: (as_int(x.get("m17v.rx_frames")) or 0) >= c0["m17v.rx_frames"] + MIN_RX_FRAMES
                            and x.get("state") == "idle", 5.0, sections=("core", "m17", "m17_voice"),
                            what="M17 voice received and the radio back to idle")
        c1 = m17v_counts(v1)
        print(f"\nm17 voice rx from {path}: symbols {n}, m17v {c0} -> {c1}")
        assert v1.get("m17.voice_mem") == "1", v1
        assert c1["m17v.rx_lost"] == c0["m17v.rx_lost"], f"M17 lost frames changed: {c0} -> {c1}"
        fec = m17_rx_fec(radio)
        if fec is not None:
            print("m17 voice rx fec: " + " ".join(f"{k.removeprefix('m17v.last_')}={x}" for k, x in fec.items()))
            assert (as_int(fec.get("m17v.last_fec_frames")) or 0) >= MIN_RX_FRAMES // 2, fec
            assert fec.get("m17v.last_fec_over") == "0" and fec.get("m17v.last_lich_bad") == "0", fec


def m17_rx_fec(radio):
    """The latest call's receive FEC keys from the m17_rx view, None on firmware without it"""
    try:
        v = radio.link.view(["m17_rx"])
    except DebugLinkError as e:
        if e.status == ST_BAD_ARG:
            return None
        raise
    return {k: x for k, x in v.items() if k.startswith("m17v.last_")}


@pytest.mark.feature("m17_voice", owner="speak a known phrase and confirm intelligibility on a compatible receiver")
@pytest.mark.rf
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_rx
@pytest.mark.needs_switch("M17_STATIC_CODEC")
@pytest.mark.needs_switch("M17")
@pytest.mark.needs_switch("M17_VOICE")
@pytest.mark.needs_switch("VFO")
def test_m17_voice_tx_off_air(radio, sdr_bench, pytestconfig):
    if not pytestconfig.getoption("--allow-rf"):
        skip("opt_in", "pass --allow-rf to authorize radio transmission")
    if os.environ.get("RFOUNDRY_HIL_M17_SPEAK") != "1":
        skip("opt_in", "set RFOUNDRY_HIL_M17_SPEAK=1 when ready to speak a known phrase")
    mhz = rig(pytestconfig, "m17-mhz", "the M17 voice transmit test frequency")
    if not sdr_bench.can_fsk4_rx():
        skip("bench", f"the bench board {sdr_bench.api_rx} has no 4FSK receive")
    m17_view(radio)
    with radio.vfo_session():
        radio.link.vfo_set(round(mhz * 1e6))
        radio.wait_for(lambda x: x.get("rx_hz") == str(round(mhz * 1e6)), what="VFO tuned")
        radio.link.dmr_fields(mode="m17")
        view = radio.wait_for(lambda x: x.get("mode") == "m17" and x.get("m17.on") == "1", 3.0,
                              sections=("core", "m17"), what="M17 on the VFO")
        if view.get("c2.enc") != "1":
            skip("not_built", "the selected firmware has no Codec 2 encoder")
        if (as_int(view.get("m17.fit")) or 0) & 2 == 0:
            skip("no_hw", "the active M17 air interface can't transmit")
        if view.get("m17.voice_mem") != "1":
            skip("state", "the tuned M17 channel has no codec memory")
        radio.lowest_power()
        before = radio.view(["m17_cal"])
        keys = ("m17v.tx_encoded", "m17v.tx_dropped", "m17v.tx_underruns")
        counts0 = {key: as_int(before.get(key)) for key in keys}
        assert all(value is not None for value in counts0.values()), before
        with sdr_bench.lease():
            job = sdr_bench.fsk4_rx_start(mhz, 12, baud=BAUD, shape="rrc", sync="7777777755f7",
                                          sync_len=24, nominal_dev_hz=DEV_HZ)
            time.sleep(0.4)
            print("Speak the known phrase now for 5 seconds.", flush=True)
            radio.ptt_for(5.0)
            radio.wait_for(lambda x: x.get("state") == "idle", 8.0, sections=("core",),
                           what="M17 PTT released and idle")
            done = job.wait(35)
        after = radio.view(["m17_cal"])
        counts1 = {key: as_int(after.get(key)) for key in keys}
        assert all(value is not None for value in counts1.values()), after
        print(f"M17 voice TX counters: {counts0} -> {counts1}; receiver: {done.get('summary')}")
        assert counts1["m17v.tx_encoded"] > counts0["m17v.tx_encoded"], "no microphone blocks encoded"
        raw = b"".join(bytes.fromhex(record["dibits"]) for record in job.records if record.get("dibits"))
        assert raw, "receiver captured no dibits after PTT"
        root = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "capture.dibits")
            with open(path, "wb") as f:
                f.write(raw)
            result = subprocess.run([sys.executable, os.path.join(root, "tools/bench/m17tool.py"),
                                     "decode", path, "--voice-summary"], capture_output=True, text=True, cwd=root)
        assert result.returncode == 0, f"voice decode failed: {result.stderr}"
        line = next((line for line in result.stdout.splitlines() if line.startswith("m17-voice/1 ")), "")
        fields = dict(part.split("=", 1) for part in line.split()[1:])
        assert fields.get("lsf") == "1" and fields.get("plain") == "1", fields
        assert fields.get("eot") == "1" and fields.get("continuity") == "1", fields
        assert int(fields.get("eligible", "0")) >= 10 and int(fields.get("varied", "0")) >= 3, fields
        print(f"M17 off-air voice: {fields}")
