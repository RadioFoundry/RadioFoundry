#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""V5.2 host-protocol helpers for the RT-4D / HF6853 data features.

Formats are from the vendor protocol manual V5.2 (structure only; no vendor
code). Builds and parses the frames used for RSSI, SMS/ATAK data, in-call GPS,
monitor reports, AES key upload, and the 0x61 RF register write.

Frame layout is the one implemented by ``hf6853_frame``:

    68 | cmd | a1 | a2 | ck_hi | ck_lo | arg4_hi | arg4_lo | payload | 10

``a1 = 1`` is a request, ``a1 = 0`` a response; ``a2`` carries S/R on responses.
The manual's ``DATALEN`` is the ``arg4`` field (big-endian), and the payload
follows it. A checksum of ``00 00`` is the manual's test bypass: the module
skips validation.
"""
from __future__ import annotations

import argparse
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from hf6853_frame import Frame, build_long, checksum, parse  # noqa: E402

# Command numbers
RSSI = 0x05
SMS = 0x07
KEYS = 0x19
RECORDING = 0x52
PLAYBACK = 0x53
VOICE = 0x54
GPS_ALIAS = 0x60
RF_REG = 0x61
MONITOR = 0x62
SET_KEY = 0x81
SMS_MODE = 0x55

# 0x61 whitelist (manual 3.76)
RF_REGISTERS = (0x07, 0x28, 0x29, 0x34, 0x35, 0x47, 0x48, 0x4E,
                0x4F, 0x51, 0x54, 0x55, 0x75, 0x78, 0x4D, 0x67, 0x65, 0x63)

# 0x81 key types
KEY_NONE, KEY_ARC, KEY_AES128, KEY_AES256 = 0, 1, 4, 5


def build(cmd: int, arg4: int, payload: bytes, a1: int = 1, a2: int = 1) -> bytes:
    return build_long(cmd, a1, a2, arg4, payload)


def parse_any(frame: bytes) -> Frame:
    """Parse a frame, allowing the manual's 00 00 checksum bypass."""
    if len(frame) >= 6 and frame[4] == 0 and frame[5] == 0:
        if frame[0] != 0x68 or frame[-1] != 0x10:
            raise ValueError("bad magic/terminator")
        return Frame(
            cmd=frame[1], a1=frame[2], a2=frame[3],
            arg4=(frame[6] << 8) | frame[7], tail=bytes(frame[8:-1]),
        )
    return parse(frame)


# --- 0x05 RSSI -------------------------------------------------------------

def rssi_query(kind: int = 3) -> bytes:
    """kind 1 = level, 2 = value, 3 = RSSI + noise."""
    return build(RSSI, 1, bytes([kind]))


def parse_rssi(frame: bytes) -> dict:
    f = parse_any(frame)
    if f.cmd != RSSI:
        raise ValueError(f"not an RSSI frame: 0x{f.cmd:02x}")
    return {
        "status": f.a2,
        "rssi": f.tail[0] if f.tail else None,
        "noise": f.tail[1] if len(f.tail) > 1 else None,
    }


# --- 0x07 SMS / ATAK data --------------------------------------------------

def sms_send(msg_type: int, call_num: int, payload: bytes) -> bytes:
    """msg_type 0x01 individual, 0x02 all-call, 0x09 group."""
    body = bytes([msg_type]) + call_num.to_bytes(4, "big") + payload
    return build(SMS, 5 + len(payload), body)


def sms_text(msg_type: int, call_num: int, text: str) -> bytes:
    """The manual's examples encode characters as UTF-16LE."""
    return sms_send(msg_type, call_num, text.encode("utf-16-le"))


def parse_sms(frame: bytes) -> dict:
    f = parse_any(frame)
    if f.cmd != SMS or f.a1 != 2:
        raise ValueError("not an SMS upload frame")
    t = f.tail
    if len(t) < 6:
        raise ValueError("short SMS upload")
    msg_type = t[0]
    dest = int.from_bytes(t[1:5], "big")
    # Format 1: type | dest(4) | smslen | data            -> total 6 + smslen
    # Format 2: type | dest(4) | src(4) | smslen | data   -> total 10 + smslen
    # Decide by exact length, not by a guessed length field.
    if len(t) == 6 + t[5]:
        return {"msg_type": msg_type, "dest": dest, "src": None,
                "len": t[5], "data": bytes(t[6:6 + t[5]])}
    if len(t) >= 10 and len(t) == 10 + t[9]:
        return {"msg_type": msg_type, "dest": dest,
                "src": int.from_bytes(t[5:9], "big"),
                "len": t[9], "data": bytes(t[10:10 + t[9]])}
    raise ValueError(
        f"SMS length mismatch: tail={len(t)} neither 6+{t[5]} nor 10+"
        f"{t[9] if len(t) > 9 else '?'}")


# --- 0x52 / 0x53 / 0x54 vocoder voice tap ---------------------------------

def recording(on: bool) -> bytes:
    """0x52: enable/disable the module's vocoder upload during calls."""
    return build(RECORDING, 1, bytes([1 if on else 0]))


def playback(on: bool) -> bytes:
    """0x53: let the module decode and play 0x54 frames received over UART."""
    return build(PLAYBACK, 1, bytes([1 if on else 0]))


def voice_download(data: bytes) -> bytes:
    """0x54 host->module: 9 bytes of compressed vocoder data (needs 0x53)."""
    if len(data) != 9:
        raise ValueError("vocoder frame must be 9 bytes")
    return build(VOICE, 9, data)


def parse_voice_upload(frame: bytes) -> bytes:
    """0x54 module->host: 9 bytes of compressed vocoder data (needs 0x52)."""
    f = parse_any(frame)
    if f.cmd != VOICE or f.a1 != 2:
        raise ValueError("not a 0x54 voice upload")
    if f.arg4 != 9 or len(f.tail) != 9:
        raise ValueError(f"voice upload length {len(f.tail)}/arg4 {f.arg4}, want 9")
    return bytes(f.tail)


# --- 0x55 SMS mode ---------------------------------------------------------

def set_sms_mode(mode: int) -> bytes:
    """1 = Hayi, 2 = Moto, 0xF1 = source-ID reporting on, 0xF0 = off."""
    return build(SMS_MODE, 1, bytes([mode & 0xFF]))


# --- 0x60 in-call GPS / alias ---------------------------------------------

def gps_payload(lon: int, lat: int, position_error: int = 7) -> bytes:
    """datatype 1; lon/lat are the manual's 4-byte big-endian fields."""
    return (bytes([1, position_error & 0xFF]) +
            lon.to_bytes(4, "big") + lat.to_bytes(4, "big"))


def alias_payload(alias_format: int, data: bytes) -> bytes:
    """datatype 2; alias data up to 31 bytes."""
    if len(data) > 31:
        raise ValueError("alias data exceeds 31 bytes")
    return bytes([2, alias_format, len(data)]) + data + bytes(31 - len(data))


def in_call(payload: bytes) -> bytes:
    return build(GPS_ALIAS, len(payload), payload)


def parse_in_call(frame: bytes) -> dict:
    f = parse_any(frame)
    if f.cmd != GPS_ALIAS:
        raise ValueError("not a 0x60 frame")
    if not f.tail:
        raise ValueError("empty 0x60 payload")
    dtype = f.tail[0]
    if dtype == 1 and len(f.tail) >= 10:
        return {"kind": "gps", "position_error": f.tail[1],
                "lon": int.from_bytes(f.tail[2:6], "big"),
                "lat": int.from_bytes(f.tail[6:10], "big")}
    if dtype == 2 and len(f.tail) >= 3:
        n = min(f.tail[2], len(f.tail) - 3)
        return {"kind": "alias", "format": f.tail[1],
                "data": bytes(f.tail[3:3 + n])}
    raise ValueError("unknown 0x60 datatype")


# --- 0x62 monitor ----------------------------------------------------------

def monitor_set(enabled: bool, rx_call: bool) -> bytes:
    return build(MONITOR, 2, bytes([1 if enabled else 0, 1 if rx_call else 0]))


def parse_monitor(frame: bytes) -> dict:
    f = parse_any(frame)
    if f.cmd != MONITOR or f.a1 != 2:
        raise ValueError("not a monitor report")
    if len(f.tail) < 10:
        raise ValueError("short monitor report")
    return {"call_type": f.tail[0],
            "dest": int.from_bytes(f.tail[1:5], "big"),
            "src": int.from_bytes(f.tail[5:9], "big"),
            "rxcc": f.tail[9]}


# --- 0x81 / 0x19 keys ------------------------------------------------------

def set_key(num: int, key_type: int, key: bytes) -> bytes:
    if key_type == KEY_ARC and len(key) != 5:
        raise ValueError("ARC key must be 5 bytes")
    if key_type == KEY_AES128 and len(key) != 16:
        raise ValueError("AES-128 key must be 16 bytes")
    if key_type == KEY_AES256 and len(key) != 32:
        raise ValueError("AES-256 key must be 32 bytes")
    return build(SET_KEY, 2 + len(key), bytes([num, key_type]) + key)


def key_list(entries: list[tuple[int, bytes]]) -> bytes:
    if len(entries) > 8:
        raise ValueError("at most 8 keys")
    body = bytes([len(entries)])
    for key_type, key in entries:
        body += bytes([key_type]) + key
    return build(KEYS, len(body), body)


# --- 0x61 RF register write ------------------------------------------------

def set_rf_register(reg: int, value: int) -> bytes:
    if reg not in RF_REGISTERS:
        raise ValueError(f"register 0x{reg:02x} is not in the 0x61 whitelist")
    return build(RF_REG, 3, bytes([reg, (value >> 8) & 0xFF, value & 0xFF]))


# --- checksum bypass -------------------------------------------------------

def bypass_checksum(frame: bytes) -> bytes:
    if frame[0] != 0x68 or frame[-1] != 0x10:
        raise ValueError("not a frame")
    out = bytearray(frame)
    out[4] = out[5] = 0
    return bytes(out)


# --- self-test -------------------------------------------------------------

def selftest() -> int:
    checks = []

    def check(name, cond):
        checks.append((name, bool(cond)))

    f = parse_any(rssi_query(3))
    check("rssi query cmd", f.cmd == RSSI and f.tail == b"\x03")
    check("rssi query verifies", checksum(rssi_query(3)) == 0)

    s = sms_text(0x09, 1, "123")
    check("sms len", parse_any(s).arg4 == 5 + 6)
    check("sms verifies", checksum(s) == 0)

    # Manual example: group SMS "123456789" in UTF-16LE, format 1 (no src_id).
    man_sms = bytes.fromhex(
        "68 07 02 00 9e cc 00 18 09 00 00 00 01 12 "
        "31 00 32 00 33 00 34 00 35 00 36 00 37 00 38 00 39 00 10")
    p = parse_sms(man_sms)
    check("sms manual format1",
          p["msg_type"] == 9 and p["dest"] == 1 and p["src"] is None
          and p["len"] == 18 and p["data"].decode("utf-16-le") == "123456789")

    # Format 2 with src_id (0x55 smsmode F1): build and parse the same fields.
    data = "123456789".encode("utf-16-le")
    t2 = bytes([9]) + (1).to_bytes(4, "big") + (2).to_bytes(4, "big") + bytes([18]) + data
    f2 = build_long(SMS, 2, 0, len(t2), t2)
    p2 = parse_sms(f2)
    check("sms format2 src_id",
          p2["src"] == 2 and p2["dest"] == 1 and p2["len"] == 18 and p2["data"] == data)

    g = in_call(gps_payload(0x123456, 0x654321, 2))
    p = parse_in_call(g)
    check("gps roundtrip", p["lon"] == 0x123456 and p["lat"] == 0x654321)

    a = in_call(alias_payload(0, b"RT4D"))
    check("alias roundtrip", parse_in_call(a)["data"] == b"RT4D")

    m = monitor_set(True, False)
    check("monitor set", parse_any(m).tail == b"\x01\x00")

    sm = set_sms_mode(0xF1)
    check("sms mode F1", parse_any(sm).tail == b"\xf1" and checksum(sm) == 0)

    check("recording on", bypass_checksum(recording(True)).hex(" ") ==
          "68 52 01 01 00 00 00 01 01 10")
    check("playback on", bypass_checksum(playback(True)).hex(" ") ==
          "68 53 01 01 00 00 00 01 01 10")
    vd = voice_download(bytes(range(9)))
    check("voice download", parse_any(vd).arg4 == 9 and parse_any(vd).tail == bytes(range(9)))
    ex = bytes.fromhex("68 54 02 00 B4 D6 00 09 F2 57 E7 32 16 60 FC CF F4 10")
    check("voice upload example",
          parse_voice_upload(ex) == bytes.fromhex("F257E7321660FCCFF4"))

    k = set_key(1, KEY_AES256, bytes(range(32)))
    check("aes256 key len", parse_any(k).arg4 == 34)
    check("aes256 verifies", checksum(k) == 0)

    r = set_rf_register(0x4E, 0x6F15)
    check("rf register", parse_any(r).tail == b"\x4e\x6f\x15")

    b = bypass_checksum(r)
    check("bypass parses", parse_any(b).tail == b"\x4e\x6f\x15")

    failed = [n for n, ok in checks if not ok]
    for n, ok in checks:
        print(("ok   " if ok else "FAIL ") + n)
    print(f"self-test: {len(checks) - len(failed)}/{len(checks)} passed")
    return 1 if failed else 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("self-test")
    p = sub.add_parser("rssi")
    p.add_argument("kind", type=int, nargs="?", default=3)
    p = sub.add_parser("sms")
    p.add_argument("msg_type", type=lambda s: int(s, 0))
    p.add_argument("call_num", type=lambda s: int(s, 0))
    p.add_argument("text")
    p = sub.add_parser("parse")
    p.add_argument("hex")
    args = ap.parse_args(argv)

    if args.cmd == "self-test":
        return selftest()
    if args.cmd == "rssi":
        print(rssi_query(args.kind).hex(" "))
    elif args.cmd == "sms":
        print(sms_text(args.msg_type, args.call_num, args.text).hex(" "))
    elif args.cmd == "parse":
        frame = bytes.fromhex(args.hex.replace(" ", ""))
        print(parse_any(frame))
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
