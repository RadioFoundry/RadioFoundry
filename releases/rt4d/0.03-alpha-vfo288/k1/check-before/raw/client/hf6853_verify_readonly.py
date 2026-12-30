#!/usr/bin/env python3
"""Strictly read-only HF6853/BK7252 bootloader verify-only query client.

Proposed for a future separately authorized bench worker; this file was only
exercised offline with a fake in-memory transport. It has no erase, program,
write, config, set-baud, reboot or reset command path.

Allowed TX frames are exactly:
  CONNECT: 01 E0 FC 01 00
  VERIFY : 01 E0 FC 09 10 <start LE32> <end LE32> for fixed start=0x00011000,
           inclusive end=0x00185FFF (length 0x175000 = 1,527,808 bytes).

Every byte read or written is recorded in the raw log with a timestamp. The
client never sends anything after the verify request; it closes the host port
after receiving (or timing out on) the 11-byte verify reply.
"""
from __future__ import annotations

import argparse
import json
import struct
import sys
import time
from dataclasses import dataclass
from typing import Callable, Iterable, Optional

APP_START = 0x00011000
APP_END_INCLUSIVE = 0x00185FFF
APP_LENGTH = APP_END_INCLUSIVE - APP_START + 1
assert APP_LENGTH == 0x175000 == 1_527_808
EXPECTED_CRC = 0x3428827B

CONNECT = bytes.fromhex("01e0fc0100")
CONNECT_ACK = bytes.fromhex("040e0501e0fc0100")
VERIFY_REPLY_PREFIX = bytes.fromhex("040e0801e0fc10")
BRIDGE_MARKERS = (b"#PT\r\n", b"#PD\r\n")


class AllowlistError(RuntimeError):
    """A frame outside the read-only allowlist was requested."""


def build_verify_frame(start: int = APP_START, end_inclusive: int = APP_END_INCLUSIVE) -> bytes:
    """Build the only permitted verify frame; reject every other range."""
    if start != APP_START or end_inclusive != APP_END_INCLUSIVE:
        raise AllowlistError(
            f"verify range not allowed: start=0x{start:08x} end=0x{end_inclusive:08x}; "
            f"only 0x{APP_START:08x}..0x{APP_END_INCLUSIVE:08x}"
        )
    payload = b"\x10" + struct.pack("<I", start) + struct.pack("<I", end_inclusive)
    frame = bytes.fromhex("01e0fc09") + payload
    assert len(frame) == 13
    return frame


VERIFY = build_verify_frame()
ALLOWED_TX_FRAMES = frozenset({CONNECT, VERIFY})


@dataclass
class Result:
    exit_code: int
    status: str
    observed_crc: Optional[int]
    expected_crc: int
    connect_acks: int
    verify_replies: int
    log_path: str
    reason: str = ""

    def as_dict(self) -> dict:
        return {
            "exit_code": self.exit_code,
            "status": self.status,
            "observed_crc": None if self.observed_crc is None else f"0x{self.observed_crc:08X}",
            "expected_crc": f"0x{self.expected_crc:08X}",
            "connect_acks": self.connect_acks,
            "verify_replies": self.verify_replies,
            "log_path": self.log_path,
            "reason": self.reason,
            "read_only_client": True,
            "sent_frames_allowlisted": True,
        }


class RawLogger:
    def __init__(self, path: str, clock: Callable[[], float] = time.monotonic):
        self.path = path
        self._t0 = clock()
        self._clock = clock
        self._fh = open(path, "w", encoding="utf-8")

    def _t_ms(self) -> float:
        return round((self._clock() - self._t0) * 1000.0, 3)

    def tx(self, data: bytes) -> None:
        self._fh.write(json.dumps({"t_ms": self._t_ms(), "dir": "tx", "hex": data.hex()}) + "\n")
        self._fh.flush()

    def rx(self, data: bytes) -> None:
        self._fh.write(json.dumps({"t_ms": self._t_ms(), "dir": "rx", "hex": data.hex()}) + "\n")
        self._fh.flush()

    def note(self, event: str, **fields) -> None:
        rec = {"t_ms": self._t_ms(), "dir": "note", "event": event}
        rec.update(fields)
        self._fh.write(json.dumps(rec) + "\n")
        self._fh.flush()

    def close(self) -> None:
        self._fh.close()


class Transport:
    """Minimal transport API; only write/read/close are used by the client."""
    def write(self, data: bytes) -> None:  # pragma: no cover - interface
        raise NotImplementedError

    def read(self, timeout_s: float) -> bytes:  # pragma: no cover - interface
        raise NotImplementedError

    def close(self) -> None:  # pragma: no cover - interface
        raise NotImplementedError


class SerialTransport(Transport):
    """pyserial host transport; imported lazily, never used by offline selftests."""
    def __init__(self, port: str, baud: int = 115200):
        if baud != 115200:
            raise ValueError("only 115200 baud is permitted")
        import serial  # type: ignore
        self._ser = serial.Serial(port=port, baudrate=115200, bytesize=8, parity="N",
                                  stopbits=1, timeout=0.05, write_timeout=2.0, xonxoff=False,
                                  rtscts=False, dsrdtr=False)

    def write(self, data: bytes) -> None:
        self._ser.write(data)
        self._ser.flush()

    def read(self, timeout_s: float) -> bytes:
        self._ser.timeout = timeout_s
        return bytes(self._ser.read(1)) if timeout_s <= 0.05 else bytes(self._ser.read(256))

    def close(self) -> None:
        self._ser.close()


class ReadOnlyClient:
    def __init__(self, transport: Transport, logger: RawLogger,
                 expected_crc: int = EXPECTED_CRC,
                 clock: Callable[[], float] = time.monotonic):
        self.transport = transport
        self.logger = logger
        self.expected_crc = expected_crc
        self._clock = clock

    def _send_allowlisted(self, frame: bytes) -> None:
        # Single choke point: nothing outside the two exact read-only frames can
        # reach the transport.
        if frame not in ALLOWED_TX_FRAMES:
            raise AllowlistError(f"TX frame not allowlisted: {frame.hex()}")
        self.transport.write(frame)
        self.logger.tx(frame)

    def _read_chunk(self, timeout_s: float) -> bytes:
        data = self.transport.read(max(0.001, timeout_s))
        if data:
            self.logger.rx(data)
        return data

    @staticmethod
    def _consume_known_marker(buf: bytearray) -> Optional[str]:
        for marker in BRIDGE_MARKERS:
            if buf.startswith(marker):
                del buf[:len(marker)]
                return marker.decode("ascii").strip()
        return None

    def _drain_until_quiet(self, quiet_s: float, max_wait_s: float) -> tuple[int, str]:
        """After connect ACK, drain duplicate connect ACKs/markers until quiet.

        Returns (connect_ack_count, error_reason).  Only exact CONNECT_ACK and
        exact #PT/#PD bridge markers are accepted during this drain.
        """
        buf = bytearray()
        acks = 0
        deadline = self._clock() + max_wait_s
        quiet_deadline = self._clock() + quiet_s
        while self._clock() < deadline:
            remaining = max(0.001, min(0.05, deadline - self._clock()))
            chunk = self._read_chunk(remaining)
            if chunk:
                buf.extend(chunk)
                quiet_deadline = self._clock() + quiet_s
            progressed = True
            while progressed:
                progressed = False
                if self._consume_known_marker(buf) is not None:
                    progressed = True
                    continue
                if buf.startswith(CONNECT_ACK):
                    del buf[:len(CONNECT_ACK)]
                    acks += 1
                    progressed = True
                    continue
            if not chunk and self._clock() >= quiet_deadline:
                if not buf:
                    return acks, ""
                # Incomplete prefix at quiet deadline is an unexpected byte stream.
                return acks, f"unexpected bytes during connect settle: {bytes(buf).hex()}"
        return acks, f"connect burst did not settle within {max_wait_s}s"

    def _wait_for_connect(self, timeout_s: float) -> tuple[int, str]:
        buf = bytearray()
        acks = 0
        deadline = self._clock() + timeout_s
        while self._clock() < deadline:
            chunk = self._read_chunk(min(0.05, max(0.001, deadline - self._clock())))
            if chunk:
                buf.extend(chunk)
            progressed = True
            while progressed:
                progressed = False
                if self._consume_known_marker(buf) is not None:
                    progressed = True
                    continue
                if buf.startswith(CONNECT_ACK):
                    del buf[:len(CONNECT_ACK)]
                    acks += 1
                    progressed = True
                    if acks >= 1:
                        # Drain already-buffered duplicate ACKs, then settle below.
                        break
            if acks >= 1:
                break
            # Fail closed on a non-prefix byte that cannot become CONNECT_ACK.
            if buf and not CONNECT_ACK.startswith(bytes(buf)) and not any(m.startswith(bytes(buf)) for m in BRIDGE_MARKERS):
                return acks, f"unexpected bytes before connect ACK: {bytes(buf).hex()}"
        if acks < 1:
            return 0, f"no connect ACK within {timeout_s}s"
        return acks, ""

    def _wait_for_verify_reply(self, timeout_s: float) -> tuple[Optional[bytes], int, str]:
        buf = bytearray()
        deadline = self._clock() + timeout_s
        while self._clock() < deadline:
            chunk = self._read_chunk(min(0.05, max(0.001, deadline - self._clock())))
            if chunk:
                buf.extend(chunk)
            progressed = True
            while progressed:
                progressed = False
                if self._consume_known_marker(buf) is not None:
                    progressed = True
                    continue
                if buf.startswith(CONNECT_ACK):
                    del buf[:len(CONNECT_ACK)]
                    progressed = True
                    continue
                if buf.startswith(VERIFY_REPLY_PREFIX):
                    if len(buf) >= len(VERIFY_REPLY_PREFIX) + 4:
                        reply = bytes(buf[:len(VERIFY_REPLY_PREFIX) + 4])
                        # No bytes may follow the verify reply in this strict read-only query.
                        if len(buf) > len(reply):
                            return None, 0, f"unexpected bytes after verify reply: {bytes(buf[len(reply):]).hex()}"
                        return reply, 1, ""
                    # Wait for remaining CRC bytes.
                    break
                # If buf is a strict prefix of a known frame, wait for more bytes;
                # otherwise fail closed.
                if CONNECT_ACK.startswith(bytes(buf)) or VERIFY_REPLY_PREFIX.startswith(bytes(buf)) or any(m.startswith(bytes(buf)) for m in BRIDGE_MARKERS):
                    break
                return None, 0, f"unexpected bytes while waiting for verify reply: {bytes(buf).hex()}"
        return None, 0, f"no complete verify reply within {timeout_s}s"

    def run(self, connect_timeout_s: float = 5.0, quiet_s: float = 0.30,
            settle_max_s: float = 5.0, reply_timeout_s: float = 15.0) -> Result:
        # 1. Connect (read-only/idempotent).
        self.logger.note("phase", value="send_connect")
        self._send_allowlisted(CONNECT)
        acks, err = self._wait_for_connect(connect_timeout_s)
        if err:
            self.logger.note("error", phase="connect", reason=err)
            return Result(3 if "no connect ACK" in err else 4, "failed", None,
                          self.expected_crc, acks, 0, self.logger.path, err)
        self.logger.note("phase", value="connect_settle")
        extra_acks, err = self._drain_until_quiet(quiet_s, settle_max_s)
        acks += extra_acks
        if err:
            self.logger.note("error", phase="settle", reason=err)
            return Result(4, "failed", None, self.expected_crc, acks, 0, self.logger.path, err)

        # 2. Single verify-only query. No other TX frame is ever sent.
        self.logger.note("phase", value="send_verify")
        self._send_allowlisted(VERIFY)
        reply, nrep, err = self._wait_for_verify_reply(reply_timeout_s)
        if err or reply is None:
            self.logger.note("error", phase="verify", reason=err)
            return Result(3 if "no complete verify reply" in err else 4, "failed", None,
                          self.expected_crc, acks, nrep, self.logger.path, err)
        if not reply.startswith(VERIFY_REPLY_PREFIX) or len(reply) != 11:
            return Result(4, "failed", None, self.expected_crc, acks, nrep,
                          self.logger.path, f"malformed verify reply: {reply.hex()}")
        observed = struct.unpack("<I", reply[7:11])[0]
        self.logger.note("verify_reply", observed_crc=f"0x{observed:08X}",
                         expected_crc=f"0x{self.expected_crc:08X}",
                         reply_hex=reply.hex())
        if observed != self.expected_crc:
            reason = f"CRC mismatch observed=0x{observed:08X} expected=0x{self.expected_crc:08X}"
            self.logger.note("error", phase="compare", reason=reason)
            return Result(2, "crc_mismatch", observed, self.expected_crc, acks, nrep,
                          self.logger.path, reason)
        self.logger.note("phase", value="done_read_only_no_exit_frame")
        return Result(0, "crc_match", observed, self.expected_crc, acks, nrep,
                      self.logger.path, "")


def parse_int_hex(s: str) -> int:
    try:
        return int(s, 0)
    except ValueError as exc:
        raise argparse.ArgumentTypeError(f"not an integer: {s!r}") from exc


def build_arg_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", required=True, help="host serial port for the AT32 K1 link (not used in selftests)")
    ap.add_argument("--baud", type=int, default=115200, choices=[115200],
                    help="fixed 115200 only; no set-baud frame is ever sent")
    ap.add_argument("--log", required=True, help="path for raw TX/RX JSONL log")
    ap.add_argument("--expected-crc", type=parse_int_hex, default=EXPECTED_CRC,
                    help="expected JAMCRC; default 0x3428827B")
    ap.add_argument("--connect-timeout", type=float, default=5.0)
    ap.add_argument("--quiet-ms", type=float, default=300.0)
    ap.add_argument("--settle-timeout", type=float, default=5.0)
    ap.add_argument("--reply-timeout", type=float, default=15.0)
    return ap


def main(argv: Optional[list[str]] = None) -> int:
    args = build_arg_parser().parse_args(argv)
    logger = RawLogger(args.log)
    transport = None
    try:
        transport = SerialTransport(args.port, args.baud)
        client = ReadOnlyClient(transport, logger, expected_crc=args.expected_crc)
        res = client.run(connect_timeout_s=args.connect_timeout,
                         quiet_s=max(0.0, args.quiet_ms / 1000.0),
                         settle_max_s=args.settle_timeout,
                         reply_timeout_s=args.reply_timeout)
        print(json.dumps(res.as_dict(), indent=2))
        return res.exit_code
    except Exception as exc:  # fail closed; raw log preserved
        logger.note("error", phase="exception", reason=f"{type(exc).__name__}: {exc}")
        print(json.dumps({"exit_code": 4, "status": "failed",
                          "reason": f"{type(exc).__name__}: {exc}",
                          "read_only_client": True}, indent=2))
        return 4
    finally:
        if transport is not None:
            try:
                transport.close()
            except Exception:
                pass
        logger.close()


if __name__ == "__main__":
    raise SystemExit(main())
