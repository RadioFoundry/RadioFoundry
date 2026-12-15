#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Host contract test for the HF6853 0x68 mock."""
from __future__ import annotations

import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import hf6853_demod_tap as tap  # noqa: E402
import hf6853_frame as fr  # noqa: E402
import rt4d_v52 as v52  # noqa: E402
from hf6853_mock import MockByteStream, MockHF6853  # noqa: E402


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def main():
    # Frame codec baseline vectors already used by the RT-4D tools.
    check(fr.checksum(fr.BOOT_FRAME) == 0, "boot frame checksum")
    check(fr.parse(fr.BOOT_FRAME).cmd == 0x1A, "boot frame cmd")

    m = MockHF6853(rssi=0xA6, noise=0x2B)
    stream = MockByteStream(m)

    # Byte-stream framing across fragmentation and leading garbage.
    rssi_req = v52.rssi_query(3)
    out = []
    for chunk in (b"\x00\x99" + rssi_req[:3], rssi_req[3:7], rssi_req[7:]):
        out.extend(stream.feed(chunk))
    check(len(out) == 1, f"rssi response count {len(out)}")
    r = v52.parse_rssi(out[0])
    check(r["rssi"] == 0xA6 and r["noise"] == 0x2B, f"rssi payload {r}")

    # 0x25 enter and 0x1A boot/query answers.
    out = m.handle(fr.build_short(0x25, 0, 0, 0))
    check(len(out) == 1 and fr.parse(out[0]).cmd == 0x25 and fr.parse(out[0]).a2 == 0,
          "0x25 ack")
    check(m.dmr_entered, "DMR enter state")
    out = m.handle(fr.build_long(0x1A, 0, 0, 0, b""))
    check(len(out) == 1 and fr.parse(out[0]).cmd == 0x1A, "0x1A response")

    # 0x62 monitor set -> canned monitor report.
    out = m.handle(v52.monitor_set(True, True))
    check(len(out) == 1 and fr.parse(out[0]).a2 == 0, "monitor set ack")
    check(m.monitor and m.rx_call, "monitor state")
    rep = v52.parse_monitor(m.monitor_report(1, 0x1234, 0x5678, 7))
    check(rep == {"call_type": 1, "dest": 0x1234, "src": 0x5678, "rxcc": 7},
          f"monitor report {rep}")

    # 0x52 enables synthetic 0x54 AMBE uploads; disabling stops them.
    out = m.handle(v52.recording(True))
    check(len(out) == 1 and fr.parse(out[0]).cmd == 0x52, "recording ack")
    polled = m.poll()
    check(len(polled) == 1, "one voice frame when recording on")
    check(v52.parse_voice_upload(polled[0]) == bytes(range(9)), "0x54 voice payload")
    check(len(m.poll()) == 1, "second synthetic voice frame")
    out = m.handle(v52.recording(False))
    check(fr.parse(out[0]).cmd == 0x52 and m.poll() == [], "recording off stops voice")

    # 0x53 enables 0x54 downloads; rejected when playback is off.
    m.playback = False
    out = m.handle(v52.voice_download(bytes(range(9, 18))))
    check(fr.parse(out[0]).a2 == 1 and not m.downloaded, "voice download refused")
    out = m.handle(v52.playback(True))
    check(fr.parse(out[0]).cmd == 0x53 and m.playback, "playback ack")
    out = m.handle(v52.voice_download(bytes(range(9, 18))))
    check(fr.parse(out[0]).a2 == 0, "voice download ack")
    check(m.downloaded == [bytes(range(9, 18))], "voice download stored")

    # 0x81 AES-256 key upload/clear and invalid-length rejection.
    key = bytes(range(32))
    out = m.handle(v52.set_key(3, v52.KEY_AES256, key))
    check(fr.parse(out[0]).a2 == 0 and m.keys[3] == (v52.KEY_AES256, key), "AES-256 upload")
    bad = fr.build_long(0x81, 1, 1, 4, bytes([4, v52.KEY_AES256, 1, 2]))
    out = m.handle(bad)
    check(fr.parse(out[0]).a2 == 1, "short AES-256 rejected")
    out = m.handle(v52.set_key(0, v52.KEY_NONE, b""))
    check(fr.parse(out[0]).a2 == 0 and m.keys == {}, "key clear")

    # 0x07 SMS, 0x55 SMS mode, 0x60 in-call, 0x61 whitelisted RF register.
    sms = v52.sms_text(0x09, 1, "hello")
    out = m.handle(sms)
    check(fr.parse(out[0]).cmd == 0x07 and m.sms == [fr.parse(sms).tail], "SMS stored")
    out = m.handle(v52.set_sms_mode(0xF1))
    check(fr.parse(out[0]).cmd == 0x55 and m.sms_mode == 0xF1, "SMS mode")
    gps = v52.in_call(v52.gps_payload(0x123456, 0x654321, 2))
    out = m.handle(gps)
    check(fr.parse(out[0]).cmd == 0x60 and m.in_call == [fr.parse(gps).tail]
          and v52.parse_in_call(gps)["lon"] == 0x123456, "in-call GPS stored")
    rf = v52.set_rf_register(0x4E, 0x6F15)
    out = m.handle(rf)
    check(fr.parse(out[0]).a2 == 0 and m.rf_regs[0x4E] == 0x6F15, "RF register stored")
    out = m.handle(fr.build_long(0x61, 1, 1, 3, bytes([0x12, 0, 1])))
    check(fr.parse(out[0]).a2 == 1, "non-whitelisted RF register rejected")

    # 0xBE diagnostic enable and canned probe/87-byte diagnostic frames.
    out = m.handle(fr.build_long(0xBE, 1, 1, 1, b"\x01"))
    check(fr.parse(out[0]).cmd == 0xBE and m.diagnostic_enabled, "BE enable ack")
    diag = m.diagnostic_frame()
    decoded = tap.decode(diag)
    check(decoded["thresholds"] == list(m.thresholds), "diagnostic thresholds")
    probe = m.probe_frame(( -1000, -500, 0))
    pd = tap.decode_probe(probe)
    check(pd["thresholds"] == [-1000, -500, 0], "probe thresholds")
    m.probe_enabled = True
    check(any(f[:2] == b"\x5F\x5F" for f in m.poll()), "poll emits probe frame")

    print("hf6853MockTest: ok")


if __name__ == "__main__":
    main()
