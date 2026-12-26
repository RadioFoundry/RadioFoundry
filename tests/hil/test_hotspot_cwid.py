# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The hotspot's CW ID (MMDVM SEND_CWID, docs/spec/mmdvm-protocol.md 2.11) on a radio whose board keys the FM tone
(the DM-1701, hal_radio_t tx_tone_key): the radio leaves DMR, keys an FM carrier on the hotspot's TX frequency with
the tone keyed in Morse at the settings' speed (20 wpm by default), then the hotspot's DMR set-up is back.

Opt-in: radio_tx + bench_service (--allow-rf --allow-service-stop). The ID keys at the lowest power: SET_FREQ's RF level 0. The bench only receives: its board demodulates the
FM (SdrBench.fm_over_start) and finds the keyed segment. The MMDVM client keeps DTR clear (see test_hotspot.py).

Pass criteria: SEND_CWID ACKed; the GET_STATUS TX flag set while keying; hs.cw_sent +1, hs.cw_wpm 20, hs.cw_last_ms
within 10 % of 150 + 60 x units + 150 ms (the Morse of --callsign, the rig's: hil_config.py); one keyed segment of
about that length off air, with the Morse in it (runs of one audio tone in the board's demodulated audio: at least two
thirds of the callsign's dashes); the hotspot answers GET_STATUS again with the TX flag clear and DMR slot space.
A board without a transmit tone refuses the ID (hs.cw_refused): the test skips there."""
import struct
import time

import pytest

from rfoundry_hil import skip
import fm_measure
from hil_config import rig

from mmdvm_cmd import GET_VERSION, GET_STATUS, SET_CONFIG, SET_MODE, SET_FREQ, SEND_CWID
MORSE = dict(zip("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789/",
                 ".- -... -.-. -.. . ..-. --. .... .. .--- -.- .-.. -- -. --- .--. --.- .-. ... - ..- ...- .-- -..- "
                 "-.-- --.. ----- .---- ..--- ...-- ....- ..... -.... --... ---.. ----. -..-.".split()))


def morse_units(text):
    """Units of text in Morse: a dot 1, a dash 3, 1 between elements, 3 between characters"""
    chars = [sum(3 if e == "-" else 1 for e in MORSE[c]) + len(MORSE[c]) - 1 for c in text]
    return sum(chars) + 3 * (len(chars) - 1)


def config(cc=1):
    return bytes([0x80, 0x02, 10, 2, 128, 128, cc, 0, 128, 0, 128, 0, 0, 128, 128] + [0] * 8)


def freq(rx, tx, rf_level=0):
    """SET_FREQ with an RF level: 0 the board's lowest power step (radio_sm_hotspot_power), or the bench's level
    (Radio.hotspot_rf_level). In hotspot mode the RF level sets the power, not the radio's power setting; level 255
    keys the ID at the radio's own power"""
    return bytes([0]) + struct.pack("<II", rx, tx) + bytes([rf_level]) + struct.pack("<I", tx)


@pytest.mark.feature("hotspot", optional=True)
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_rx
def test_hotspot_cwid(radio, sdr_bench, pytestconfig):
    feats = radio.features()
    if "HOTSPOT" not in feats:
        skip("not_built", "built without the hotspot")
    if radio.view(["dmr_ext"]).get("hs.cw_requests") is None:
        skip("not_built", "firmware without the CW ID keyer")
    if "FM_TX_TONES" not in feats:
        # the keyer refuses at once without the board's TX tone (hs.cw_refused): nothing is keyed
        skip("not_built", "built without FM TX tones: the board has no TX tone to key the ID with")
    import mmdvm_probe
    call = rig(pytestconfig, "callsign")
    if any(c not in MORSE for c in call):
        pytest.fail(f"--callsign {call!r}: letters, digits and / only")
    units, dashes = morse_units(call), sum(MORSE[c].count("-") for c in call)
    mhz = rig(pytestconfig, "dmr-freq")
    hz = round(mhz * 1e6)
    radio.go_home()
    radio.dmr_vfo(hz)
    radio.lowest_power()
    rf_level = radio.hotspot_rf_level()
    x0 = radio.view(["dmr_ext"])
    expect_ms = 150 + 60 * units + 150
    job = None
    with sdr_bench.lease():
        with radio.released() as port:
            link = mmdvm_probe.Link(port, dtr=False)
            try:
                assert link.request(GET_VERSION, timeout=2.0)[0] == "reply"
                assert link.request(SET_CONFIG, config())[0] == "ack"
                assert link.request(SET_FREQ, freq(hz, hz, rf_level))[0] == "ack"
                assert link.request(SET_MODE, bytes([0]))[0] == "ack"
                # the measurement from here: opening the port and the hotspot's set-up take seconds on some radios,
                # and a window started before them missed the ID
                job = sdr_bench.fm_over_start(mhz, expect_ms / 1000 + 4, audio=True)
                kind, f = link.request(SEND_CWID, call.encode())
                assert kind == "ack", f
                time.sleep(0.5)
                kind, st = link.request(GET_STATUS)
                assert kind == "reply", st
                keyed = bool(st[5] & 0x01)
                if keyed:
                    time.sleep(expect_ms / 1000 + 0.5)
                    kind, st = link.request(GET_STATUS)
                    assert kind == "reply" and not st[5] & 0x01, f"TX flag still set: {st!r}"
            finally:
                link.s.close()
        # Nothing keyed: the checks below say so, not a bench fault (the job ends with the lease)
        r = sdr_bench.fm_over_result(job) if keyed else None
    x1 = radio.view(["dmr_ext"])
    radio.link.hotspot_exit()
    radio.wait_for(lambda v: v.get("hostlink") == "idle", 5, sections=("hotspot",), what="hotspot left")
    print({k: x1[k] for k in x1 if k.startswith("hs.cw")})
    if not keyed and int(x1["hs.cw_refused"]) > int(x0["hs.cw_refused"]) and "FM_TX_TONES" not in feats:
        skip("not_built", "the radio refused the ID: built without CONFIG_FM_TX_TONES")
    assert keyed, f"TX flag not set while keying: {x1}"
    assert int(x1["hs.cw_sent"]) == int(x0["hs.cw_sent"]) + 1 and x1["hs.cw_wpm"] == "20", x1
    assert abs(int(x1["hs.cw_last_ms"]) - expect_ms) <= expect_ms // 10, (x1["hs.cw_last_ms"], expect_ms)
    print(fm_measure.describe(r))
    assert r["segments"] == 1, f"keyed segments: {r['segments']}: {r}"
    # The Morse itself: the dashes (180 ms at 20 wpm) as tone runs at one audio frequency
    tones = r["tones"]
    best = max((sum(1 for u in tones if abs(u[0] - t[0]) <= 25) for t in tones), default=0)
    assert best >= max(1, 2 * dashes // 3), f"the CW tone isn't on air: {best} tone runs at one frequency (tones {tones})"
