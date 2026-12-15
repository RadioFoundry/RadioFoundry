#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""HF6853 0x68 contract mock for the RT-4D host/AT32 side.

This is a model-derived seam, not silicon: it speaks the 0x68 frame protocol
over stdin/stdout, a pty, or an in-process byte stream, with canned RSSI/noise,
monitor reports, key storage and synthetic 0x54 AMBE voice frames. It lets the
AT32 host logic and CI exercise the contract while the real module is absent.

Frames are built/parsed with hf6853_frame.py and rt4d_v52.py; the diagnostic
0xBE and 5F5F probe encoders use hf6853_demod_tap.py. Every response is a
model contract vector (see docs/spec/rt4d-hf6853-mock.md), not a silicon fact.
"""
from __future__ import annotations

import argparse
import os
import pty
import select
import sys
import tty
from dataclasses import dataclass, field
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import hf6853_demod_tap as tap  # noqa: E402
import hf6853_frame as fr  # noqa: E402
import rt4d_v52 as v52  # noqa: E402

ACK_CMD_VOICE_UPLOAD = 0x54
ACK_CMD_BE = 0xBE
CMD_BOOT_UPLOAD = 0x1A
CMD_ENTER = 0x25
CMD_MONITOR = 0x62


def ack(cmd: int, status: int = 0) -> bytes:
    """Generic model ACK: a response (a1=0), status in a2, empty payload."""
    return fr.build_long(cmd, 0, status, 0, b"")


@dataclass
class MockHF6853:
    rssi: int = 0xA0
    noise: int = 0x30
    voice_frames: list[bytes] = field(default_factory=list)
    thresholds: tuple[int, int, int] = (-1174, -698, -222)
    auto_probe_after_be: bool = False

    def __post_init__(self) -> None:
        if not self.voice_frames:
            self.voice_frames = [bytes(range(9))]
        self.recording = False
        self.playback = False
        self.monitor = False
        self.rx_call = False
        self.sms_mode = 0
        self.keys: dict[int, tuple[int, bytes]] = {}
        self.rf_regs: dict[int, int] = {}
        self.sms: list[bytes] = []
        self.in_call: list[bytes] = []
        self.downloaded: list[bytes] = []
        self.voice_index = 0
        self.dmr_entered = False
        self.last_key: tuple[int, int, bytes] | None = None
        self.probe_enabled = False
        self.diagnostic_enabled = False

    # ----- contract queries used by tests / callers -----
    def boot_frame(self) -> bytes:
        return fr.build_long(CMD_BOOT_UPLOAD, 0, 0, 0, b"")

    def probe_frame(self, thresholds=None) -> bytes:
        t = tuple(self.thresholds if thresholds is None else thresholds)
        raw = (b"\x5F\x5F\x00\x08\xD1\x05" +
               b"".join(int(x).to_bytes(2, "little", signed=True) for x in t) +
               b"\x55\xAA")
        return raw

    def diagnostic_frame(self, thresholds=None, soft=None, sliced=None) -> bytes:
        t = tuple(self.thresholds if thresholds is None else thresholds)
        soft = list(range(-8, 8)) if soft is None else list(soft)
        sliced = bytes([0, 1, 2, 3] * 9) if sliced is None else bytes(sliced)
        return tap.build_diagnostic(t, soft, sliced)

    def monitor_report(self, call_type: int = 1, dest: int = 1, src: int = 2,
                       rxcc: int = 0) -> bytes:
        body = (bytes([call_type & 0xFF]) + dest.to_bytes(4, "big") +
                src.to_bytes(4, "big") + bytes([rxcc & 0xFF]))
        return fr.build_long(CMD_MONITOR, 2, 0, len(body), body)

    def poll(self) -> list[bytes]:
        """Asynchronous module->host frames for the current mock state."""
        out: list[bytes] = []
        if self.recording and self.voice_frames:
            frame = self.voice_frames[self.voice_index % len(self.voice_frames)]
            self.voice_index += 1
            out.append(fr.build_long(ACK_CMD_VOICE_UPLOAD, 2, 0, 9, frame))
        if self.probe_enabled:
            out.append(self.probe_frame())
        if self.diagnostic_enabled:
            out.append(self.diagnostic_frame())
        return out

    # ----- frame handling -----
    def handle(self, raw: bytes) -> list[bytes]:
        f = fr.parse(raw)
        cmd = f.cmd
        p = f.tail
        out: list[bytes] = []

        if cmd == CMD_BOOT_UPLOAD:
            out.append(ack(cmd))
        elif cmd == CMD_ENTER:
            self.dmr_entered = True
            out.append(ack(cmd))
        elif cmd == 0x05:  # RSSI/noise query
            # kind in payload[0] (1 level, 2 value, 3 RSSI+noise); we always
            # answer with the canned pair, matching parse_rssi in rt4d_v52.
            out.append(fr.build_long(0x05, 0, 0, 2, bytes([self.rssi, self.noise])))
        elif cmd == CMD_MONITOR:
            if f.a1 == 1 and len(p) >= 2:
                self.monitor = bool(p[0])
                self.rx_call = bool(p[1])
                out.append(ack(cmd))
            else:
                # A monitor upload request/report: emit the canned report shape.
                out.append(self.monitor_report())
        elif cmd == 0x52:  # recording / 0x54 voice upload enable
            self.recording = bool(p and p[0])
            out.append(ack(cmd))
        elif cmd == 0x53:  # playback / 0x54 host downloads enable
            self.playback = bool(p and p[0])
            out.append(ack(cmd))
        elif cmd == 0x54:  # host->module compressed voice download
            if self.playback and len(p) == 9:
                self.downloaded.append(bytes(p))
                out.append(ack(cmd))
            else:
                out.append(ack(cmd, status=1))
        elif cmd == 0x81:  # key upload/clear
            if len(p) >= 2:
                num, kt = p[0], p[1]
                key = bytes(p[2:])
                need = {0: 0, v52.KEY_ARC: 5, v52.KEY_AES128: 16,
                        v52.KEY_AES256: 32}.get(kt)
                if need is not None and len(key) == need:
                    if kt == v52.KEY_NONE and num == 0 and not key:
                        self.keys.clear()
                    else:
                        self.keys[num] = (kt, key)
                    self.last_key = (num, kt, key)
                    out.append(ack(cmd))
                else:
                    out.append(ack(cmd, status=1))
            else:
                out.append(ack(cmd, status=1))
        elif cmd == 0x19:  # key list request
            body = bytearray([len(self.keys)])
            for _num, (kt, key) in sorted(self.keys.items()):
                body += bytes([kt]) + key
            out.append(fr.build_long(cmd, 0, 0, len(body), bytes(body)))
        elif cmd == 0x07:  # SMS/data
            self.sms.append(bytes(p))
            out.append(ack(cmd))
        elif cmd == 0x55:  # SMS mode
            if p:
                self.sms_mode = p[0]
            out.append(ack(cmd))
        elif cmd == 0x60:  # in-call GPS/alias
            self.in_call.append(bytes(p))
            out.append(ack(cmd))
        elif cmd == 0x61:  # RF register write (whitelist from v52)
            if len(p) == 3 and p[0] in v52.RF_REGISTERS:
                self.rf_regs[p[0]] = (p[1] << 8) | p[2]
                out.append(ack(cmd))
            else:
                out.append(ack(cmd, status=1))
        elif cmd == ACK_CMD_BE:  # diagnostic/probe start-stop request
            self.diagnostic_enabled = bool(p and p[0])
            out.append(ack(cmd))
        else:
            # DMR call/channel/key-select/tune and other stock commands:
            # accept and ACK so the host state machine can proceed.
            out.append(ack(cmd))
        return out


class MockByteStream:
    """Framing layer: reassemble 0x68 frames from an arbitrary byte stream."""

    def __init__(self, mock: MockHF6853):
        self.mock = mock
        self.buf = bytearray()

    def feed(self, data: bytes) -> list[bytes]:
        self.buf.extend(data)
        out: list[bytes] = []
        while len(self.buf) >= 9:
            if self.buf[0] != 0x68:
                del self.buf[0]
                continue
            arg4 = (self.buf[6] << 8) | self.buf[7]
            if arg4 > 0x1FF:
                del self.buf[0]
                continue
            total = 9 + arg4
            if len(self.buf) < total:
                break
            raw = bytes(self.buf[:total])
            del self.buf[:total]
            try:
                out.extend(self.mock.handle(raw))
            except ValueError:
                # Ignore malformed/checksum-bad frames on the seam; a real host
                # times out, which is part of the contract being tested.
                continue
        return out


def serve_pty(mock: MockHF6853) -> int:
    master, slave = pty.openpty()
    tty.setraw(slave)
    print(f"HF6853 mock pty: {os.ttyname(slave)}", flush=True)
    stream = MockByteStream(mock)
    try:
        while True:
            r, _, _ = select.select([master], [], [], 0.05)
            if r:
                data = os.read(master, 4096)
                if not data:
                    break
                for frame in stream.feed(data):
                    os.write(master, frame)
            for frame in mock.poll():
                os.write(master, frame)
    except KeyboardInterrupt:
        pass
    finally:
        os.close(master)
        os.close(slave)
    return 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--pty", action="store_true", help="serve a pty instead of stdio bytes")
    ap.add_argument("--recording", action="store_true", help="start with 0x52 voice upload enabled")
    ap.add_argument("--playback", action="store_true", help="start with 0x53 playback enabled")
    ap.add_argument("--rssi", type=lambda s: int(s, 0), default=0xA0)
    ap.add_argument("--noise", type=lambda s: int(s, 0), default=0x30)
    a = ap.parse_args(argv)
    mock = MockHF6853(rssi=a.rssi, noise=a.noise)
    mock.recording = a.recording
    mock.playback = a.playback
    if a.pty:
        return serve_pty(mock)
    stream = MockByteStream(mock)
    while True:
        data = sys.stdin.buffer.read(4096)
        if not data:
            break
        for frame in stream.feed(data):
            sys.stdout.buffer.write(frame)
        for frame in mock.poll():
            sys.stdout.buffer.write(frame)
        sys.stdout.buffer.flush()
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
