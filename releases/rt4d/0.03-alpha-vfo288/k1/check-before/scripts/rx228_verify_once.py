#!/usr/bin/env python3
"""RX109 fresh wake + no-settle strictly read-only HF6853 verify query.

Fresh RX109 wrapper (RX96/RX100/RX106 evidence and scripts untouched).
Keeps RX106's proven prelude:
  128 x 0x55 K1 wake burst -> flush -> 0.45 s -> reset input buffer ->
  K1 c0 0f 01 c0 clean bridge entry -> first allowlisted HF6853 CONNECT at
  +20 ms every ~4.3 ms up to 8 s using non-blocking RX polling.
REMOVES the 300 ms quiet settle: immediately on the first exact CONNECT_ACK,
send the fixed VERIFY frame with no settle wait. If a partial known token
tail (duplicate ACK/marker prefix) happens to remain in the parser buffer at
that instant, only align that partial token (max 50 ms) and then send VERIFY;
never wait for line quiet.

Uses the exact pinned RX75 client module (sha256 e70729cc...) unchanged for:
  - allowlist constants and `_send_allowlisted()` choke point,
  - fixed-range VERIFY frame `01 E0 FC 09 10 00 10 01 00 FF 5F 18 00`,
  - fail-closed `_wait_for_verify_reply()` parser and expected CRC.
No erase/program/write/config/calibration/metadata/codeplug/RF/TX path exists.
No retry of VERIFY and no repair; any timeout/unexpected bytes stop fail-closed.
The quarantined K1 loader is never imported or executed.
"""
from __future__ import annotations

import hashlib
import importlib.util
import json
import struct
import sys
import time
from datetime import datetime, timezone
from pathlib import Path

EV = Path(__file__).resolve().parents[1]
CLIENT_PATH = EV / "raw/client/hf6853_verify_readonly.py"
CLIENT_SHA = "53159442451edfbdc5ed141eee78ab4a624e38d0a037b6745e4d928f15f2a61d"
LOG_PATH = EV / "raw/rx109-wire.jsonl"
RESULT_JSON = EV / "raw/rx109-result.json"
PORT = sys.argv[1] if len(sys.argv) == 2 else None
BAUD = 115200

WAKE_BYTES = b"\x55" * 128  # proven K1 host-link wake burst at 115200
WAKE_DELAY_S = 0.45
KISS_BRIDGE_ENTER = bytes.fromhex("c00f01c0")  # AT32 K1 0x0F clean bridge (not HF frame)
EXPECTED_REQUEST_HEX = "01e0fc091000100100ff5f1800"

FIRST_CONNECT_DELAY_S = 0.020
CONNECT_INTERVAL_S = 0.0043
HANDSHAKE_DEADLINE_S = 8.0
TOKEN_ALIGN_MAX_S = 0.05  # only for an already-started partial duplicate ACK/marker
REPLY_TIMEOUT_S = 15.0
POST_REPLY_DRAIN_S = 4.0
DRAIN_EXTRA_AFTER_BANNER_S = 0.30


def utc_now() -> str:
    return datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%S.%fZ")


def load_pinned_client():
    actual = hashlib.sha256(CLIENT_PATH.read_bytes()).hexdigest()
    if actual != CLIENT_SHA:
        raise SystemExit(f"pinned RX75 client hash mismatch: {actual} != {CLIENT_SHA}")
    spec = importlib.util.spec_from_file_location("rx75_hf6853_verify_readonly", CLIENT_PATH)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


class LiveSerialTransport:
    """Transport handed to the pinned RX75 client after bridge handshake."""

    def __init__(self, ser):
        self._ser = ser

    def write(self, data: bytes) -> None:
        self._ser.write(data)
        self._ser.flush()

    def read(self, timeout_s: float) -> bytes:
        self._ser.timeout = max(0.001, min(0.05, timeout_s))
        data = self._ser.read(1)  # 1 byte at a time preserves strict trailing-byte check
        return bytes(data) if data else b""

    def close(self) -> None:
        # wrapper owns and closes the serial port
        pass


def known_tokens(cli) -> tuple[bytes, ...]:
    return (cli.CONNECT_ACK,) + tuple(cli.BRIDGE_MARKERS)


def consume_known(buf: bytearray, cli, counts: dict) -> list[tuple[str, str]]:
    events: list[tuple[str, str]] = []
    progressed = True
    while progressed:
        progressed = False
        for marker in cli.BRIDGE_MARKERS:
            if buf.startswith(marker):
                del buf[:len(marker)]
                counts["markers"] += 1
                events.append(("marker", marker.decode("ascii", "replace").strip()))
                progressed = True
        if buf.startswith(cli.CONNECT_ACK):
            del buf[:len(cli.CONNECT_ACK)]
            counts["acks"] += 1
            events.append(("ack", str(counts["acks"])))
            progressed = True
    return events


def is_known_prefix(buf: bytearray, cli) -> bool:
    if not buf:
        return True
    b = bytes(buf)
    return any(tok.startswith(b) for tok in known_tokens(cli))


def parse_version_banner(data: bytes) -> str:
    """Extract printable VERSION:... context from post-reply boot banner bytes."""
    text = data.decode("latin-1", "replace")
    idx = text.find("VERSION:")
    if idx < 0:
        return ""
    end = idx
    while end < len(text) and text[end] not in "\r\n":
        end += 1
    return text[idx:end]


def main() -> int:
    if not PORT:
        raise SystemExit("Pass the RT-4D cable port explicitly")
    for p in (LOG_PATH, RESULT_JSON):
        if p.exists():
            print(f"refusing to overwrite existing raw evidence: {p}", file=sys.stderr)
            return 4
    cli = load_pinned_client()
    if cli.VERIFY.hex() != EXPECTED_REQUEST_HEX:
        print(f"pinned VERIFY frame mismatch: {cli.VERIFY.hex()} != {EXPECTED_REQUEST_HEX}", file=sys.stderr)
        return 4
    if cli.CONNECT not in cli.ALLOWED_TX_FRAMES or cli.VERIFY not in cli.ALLOWED_TX_FRAMES:
        print("pinned client allowlist does not contain CONNECT/VERIFY", file=sys.stderr)
        return 4
    try:
        import serial
    except Exception as exc:
        print(f"pyserial unavailable: {exc}", file=sys.stderr)
        return 4

    logger = cli.RawLogger(str(LOG_PATH))
    ser = None
    start_utc = utc_now()
    result = {
        "exit_code": 4,
        "status": "failed",
        "phase": "init",
        "port": PORT,
        "baud": BAUD,
        "start_utc": start_utc,
        "pinned_client_path": str(CLIENT_PATH),
        "pinned_client_sha256": CLIENT_SHA,
        "expected_request_hex": EXPECTED_REQUEST_HEX,
        "expected_reply_hex": "040e0801e0fc10a1200b6f",
        "expected_crc": "0x6F0B20A1",
        "range_start": "0x00011000",
        "range_end_inclusive": "0x00185FFF",
        "range_length": 0x175000,
        "read_only": True,
        "k1_wake_burst_bytes": len(WAKE_BYTES),
        "k1_wake_pre_reset_rx_bytes": 0,
        "verify_sent": False,
        "post_reply_drain_bytes": 0,
        "image_version_banner": None,
        "raw_log": str(LOG_PATH),
        "note": (
            "K1 wake burst 128x0x55 precedes K1 0x0F; 0x0F is AT32 host-link clean bridge entry, "
            "not an HF6853 frame; ALL HF TX frames are exactly allowlisted CONNECT and one VERIFY; "
            "VERIFY sent immediately on first exact CONNECT_ACK with no quiet-settle wait; "
            "no writes/repairs/retry; quarantined K1 loader not imported or executed"
        ),
    }
    counts = {"acks": 0, "markers": 0, "connect_sent": 0}
    handshake_error = ""
    handshake_ok = False
    try:
        ser = serial.Serial(
            port=PORT, baudrate=BAUD, exclusive=True, bytesize=8, parity="N", stopbits=1,
            timeout=0.0,  # non-blocking: never slow the 4.3 ms CONNECT cadence
            write_timeout=2.0, xonxoff=False, rtscts=False, dsrdtr=False,
        )
        try:
            ser.dtr = False
            ser.rts = False
        except Exception:
            pass
        ser.reset_input_buffer()
        logger.note("utc_start", value=start_utc)

        # Required K1 wake burst before any KISS command (host link idle-releases after ~5 s).
        logger.note("phase", value="k1_wake_burst")
        ser.write(WAKE_BYTES)
        ser.flush()
        logger.tx(WAKE_BYTES)
        time.sleep(WAKE_DELAY_S)
        # Record (non-protocol note) any normal-app heartbeat queued during wake, then clear.
        try:
            waiting = ser.in_waiting
            pre_reset = bytes(ser.read(waiting)) if waiting else b""
        except Exception:
            pre_reset = b""
        if pre_reset:
            result["k1_wake_pre_reset_rx_bytes"] = len(pre_reset)
            logger.note("k1_wake_pre_reset_rx", hex=pre_reset.hex(), n=len(pre_reset))
        ser.reset_input_buffer()
        logger.note("k1_wake_done", sleep_s=WAKE_DELAY_S, reset_input_buffer=True)

        logger.note("phase", value="k1_bridge_enter")
        logger.note(
            "k1_bridge_command",
            frame_hex=KISS_BRIDGE_ENTER.hex(),
            note="AT32 K1 host-link clean bridge entry; not an HF6853 frame",
        )

        # Enter clean bridge and perform handshake with immediate VERIFY on CONNECT_ACK.
        t0 = time.monotonic()
        ser.write(KISS_BRIDGE_ENTER)
        ser.flush()
        logger.tx(KISS_BRIDGE_ENTER)
        next_send = t0 + FIRST_CONNECT_DELAY_S
        deadline = t0 + HANDSHAKE_DEADLINE_S
        connected = False
        connected_at = None
        host_send_paused = False
        buf = bytearray()
        logger.note("phase", value="bridge_connect_handshake_nosettle")

        while True:
            now = time.monotonic()
            if not connected:
                if now >= deadline:
                    handshake_error = (
                        f"no CONNECT_ACK within {HANDSHAKE_DEADLINE_S:g}s "
                        f"(connect frames sent={counts['connect_sent']})"
                    )
                    logger.note("error", phase="bridge_handshake_timeout", reason=handshake_error)
                    break
                if now >= next_send and not host_send_paused:
                    # Only the exact allowlisted CONNECT frame is sent during setup.
                    assert cli.CONNECT in cli.ALLOWED_TX_FRAMES
                    ser.write(cli.CONNECT)
                    ser.flush()
                    logger.tx(cli.CONNECT)
                    counts["connect_sent"] += 1
                    next_send = now + CONNECT_INTERVAL_S
            else:
                # No quiet wait. Only align an already-started partial duplicate ACK/marker
                # token if present (bounded 50 ms); otherwise leave immediately.
                if not buf:
                    handshake_ok = True
                    break
                if now >= connected_at + TOKEN_ALIGN_MAX_S:
                    handshake_error = (
                        "partial known token did not complete within "
                        f"{TOKEN_ALIGN_MAX_S:g}s after CONNECT_ACK: {bytes(buf).hex()}"
                    )
                    logger.note("error", phase="bridge_token_align", reason=handshake_error)
                    break

            # timeout=0 non-blocking; in_waiting avoids byte-at-a-time poll, read(1) covers lag.
            waiting = ser.in_waiting
            data = bytes(ser.read(waiting if waiting else 1))
            if data:
                logger.rx(data)
                buf.extend(data)
                last_rx = time.monotonic()
                events = consume_known(buf, cli, counts)
                for kind, value in events:
                    if kind == "marker":
                        if value == "#PT":
                            host_send_paused = True
                        elif value == "#PD":
                            host_send_paused = False
                        logger.note("rx_bridge_marker", marker=value)
                    else:
                        logger.note(
                            "connect_ack",
                            count=counts["acks"],
                            t_ms=round((last_rx - t0) * 1000.0, 3),
                            connect_frames_sent=counts["connect_sent"],
                        )
                if counts["acks"] >= 1 and not connected:
                    connected = True
                    connected_at = last_rx
                    logger.note(
                        "phase",
                        value="bridge_connected_no_settle",
                        connect_frames_sent=counts["connect_sent"],
                        elapsed_ms=round((connected_at - t0) * 1000.0, 3),
                    )

            if buf and not is_known_prefix(buf, cli):
                handshake_error = f"unexpected bytes during bridge handshake: {bytes(buf).hex()}"
                logger.note("error", phase="bridge_handshake_parse", reason=handshake_error)
                break

            # Immediate exit once first exact CONNECT_ACK is consumed and parser buffer is aligned.
            if connected and not buf:
                handshake_ok = True
                break

            time.sleep(0.0002)

        setup_elapsed_ms = round((time.monotonic() - t0) * 1000.0, 3)
        result.update({
            "connect_acks": counts["acks"],
            "connect_frames_sent": counts["connect_sent"],
            "bridge_markers_seen": counts["markers"],
            "handshake_elapsed_ms": setup_elapsed_ms,
            "bridge_handshake_ok": handshake_ok,
        })
        if not handshake_ok:
            result.update({
                "exit_code": 3 if "timeout" in handshake_error or "no CONNECT_ACK" in handshake_error else 4,
                "status": "failed",
                "phase": "k1_bridge_handshake",
                "reason": handshake_error,
            })
            return int(result["exit_code"])

        # Handshake complete. Use pinned RX75 client allowlist choke point and parser unchanged.
        transport = LiveSerialTransport(ser)
        client = cli.ReadOnlyClient(transport, logger, expected_crc=0x6F0B20A1)

        logger.note(
            "phase",
            value="send_verify_immediate",
            request_hex=cli.VERIFY.hex(),
            connect_frames_sent=counts["connect_sent"],
            connect_acks=counts["acks"],
        )
        verify_write_start = time.monotonic()
        client._send_allowlisted(cli.VERIFY)  # exact allowlisted fixed-range VERIFY, no settle
        verify_write_done = time.monotonic()
        result["verify_sent"] = True
        result["verify_sent_utc"] = utc_now()
        result["ack_to_verify_start_ms"] = round((verify_write_start - connected_at) * 1000.0, 3)
        result["ack_to_verify_done_ms"] = round((verify_write_done - connected_at) * 1000.0, 3)

        reply, nrep, err = client._wait_for_verify_reply(REPLY_TIMEOUT_S)
        result["verify_replies"] = nrep
        if err or reply is None:
            result.update({
                "exit_code": 3 if "no complete verify reply" in err else 4,
                "status": "failed",
                "phase": "hf_verify",
                "reason": err,
            })
            logger.note("error", phase="verify", reason=err)
            return int(result["exit_code"])
        if not reply.startswith(cli.VERIFY_REPLY_PREFIX) or len(reply) != 11:
            reason = f"malformed verify reply: {reply.hex()}"
            result.update({
                "exit_code": 4,
                "status": "failed",
                "phase": "hf_verify",
                "reason": reason,
            })
            logger.note("error", phase="verify", reason=reason)
            return 4

        observed = struct.unpack("<I", reply[7:11])[0]
        result["reply_hex"] = reply.hex()
        result["observed_crc"] = f"0x{observed:08X}"
        result["reply_utc"] = utc_now()
        logger.note(
            "verify_reply",
            observed_crc=f"0x{observed:08X}",
            expected_crc=f"0x{0x6F0B20A1:08X}",
            reply_hex=reply.hex(),
        )
        if observed != 0x6F0B20A1:
            result.update({
                "exit_code": 2,
                "status": "crc_mismatch",
                "phase": "hf_verify",
                "reason": f"CRC mismatch observed=0x{observed:08X} expected=0x{0x6F0B20A1:08X}",
            })
            logger.note("error", phase="compare", reason=result["reason"])
        else:
            result.update({
                "exit_code": 0,
                "status": "crc_match",
                "phase": "hf_verify",
                "reason": "",
            })
            logger.note("phase", value="done_read_only_no_exit_frame")

        # Passive post-reply drain only (no TX) to capture boot banner/version context.
        # Bridge idle reset follows 6 s after last host TX; cap drain at 4 s from reply.
        logger.note("phase", value="post_reply_passive_drain")
        drain = bytearray()
        drain_end = time.monotonic() + POST_REPLY_DRAIN_S
        banner_seen_at = None
        while time.monotonic() < drain_end:
            waiting = ser.in_waiting
            if waiting:
                data = bytes(ser.read(waiting))
            else:
                ser.timeout = 0.02
                data = bytes(ser.read(1))
            if data:
                logger.rx(data)
                drain.extend(data)
                if banner_seen_at is None and b"VERSION:" in drain:
                    banner_seen_at = time.monotonic()
            if banner_seen_at is not None and (time.monotonic() - banner_seen_at) >= DRAIN_EXTRA_AFTER_BANNER_S:
                break
            if banner_seen_at is None and not data:
                time.sleep(0.001)
        banner = parse_version_banner(bytes(drain))
        result["post_reply_drain_bytes"] = len(drain)
        result["image_version_banner"] = banner or None
        result["post_reply_drain_hex_prefix"] = bytes(drain[:256]).hex()
        result["end_utc"] = utc_now()
        logger.note(
            "post_reply_drain_summary",
            bytes=len(drain),
            image_version_banner=banner or None,
        )
        return int(result["exit_code"])
    except Exception as exc:
        try:
            logger.note("error", phase="exception", reason=f"{type(exc).__name__}: {exc}")
        except Exception:
            pass
        result.update({
            "exit_code": 4,
            "status": "failed",
            "phase": "exception",
            "reason": f"{type(exc).__name__}: {exc}",
            "end_utc": utc_now(),
        })
        return 4
    finally:
        if ser is not None:
            try:
                ser.close()
            except Exception:
                pass
        if "end_utc" not in result:
            result["end_utc"] = utc_now()
        try:
            result["raw_log_sha256"] = hashlib.sha256(LOG_PATH.read_bytes()).hexdigest()
        except Exception:
            result["raw_log_sha256"] = None
        try:
            RESULT_JSON.write_text(json.dumps(result, indent=2) + "\n")
        except Exception:
            pass
        logger.close()


if __name__ == "__main__":
    rc = main()
    try:
        print(RESULT_JSON.read_text())
    except Exception:
        print(json.dumps({"exit_code": rc, "status": "failed", "reason": "result file unavailable"}))
    raise SystemExit(rc)
