#!/usr/bin/env python3
"""RT4D-RECOVERY-228C stage-2 HF6853 app-only writer — native OEM-equivalent route.

Prepared and offline-replay tested only; live writes require the owner's explicit Stage 2 release.

Protocol provenance: pinned RX118 corrected loader (`rt4d_hf6853_k1_loader_pinned.py`,
sha 99012c7c...) supplies the exact OEM 43-entry erase table, write frames, fixed VERIFY request,
strict reply parser and JAMCRC. K1 wake/clean-bridge/CONNECT prelude follows the proven
RX109/RX228 read-only wrapper: nonblocking serial, 128x0x55 wake, clean bridge `c00f01c0`,
CONNECT paced at 4.3 ms, first CONNECT_ACK consumed immediately with only bounded partial-token
alignment (no 15 ms quiet drain). Only app range 0x011000..0x186000 is erased/written (43 erase
ACKs, 373 write ACKs, one VERIFY); no whole-chip erase, no B5/BE, no config/calibration/updater/
codeplug/bootloader writes, no legacy `flash_hf6853_k1.py`.

Evidence: JSONL log records each TX frame hash/offset/length and raw ACK bytes + hashes,
raw RX chunks, failures, and later reboot banner separately; evidence is flushed/fsynced on
failure/interruption. Live default timeouts are bounded; selftest replays the actual LiveLink
handshake/protocol code offline with fragmented ACKs, wrong ACKs and timeouts.
"""
from __future__ import annotations
import argparse, hashlib, importlib.util, json, os, struct, sys, time
from dataclasses import dataclass
from pathlib import Path

HERE = Path(__file__).resolve().parent
PINNED = HERE / "rt4d_hf6853_k1_loader_pinned.py"
PINNED_SHA = "99012c7c868e1e3a8532dff34814d041d64c8178c4dd3de52a207b22d15d2c49"
PINNED_IMG_SHA = "76035f765e1c4656f559b77da523762b3ec16ba58071d5f8df5378774092b9b0"
PINNED_IMG_SIZE = 1527808
EXPECTED_JAMCRC = 0xFA3C37A2
DEFAULT_PORT = None
KNOWN_MARKERS = (b"#PT\r\n", b"#PD\r\n")
WAKE = b"\x55" * 128
BRIDGE_ENTER = bytes.fromhex("c00f01c0")

def sha(b: bytes) -> str:
    return hashlib.sha256(b).hexdigest()

@dataclass(frozen=True)
class Timeouts:
    handshake: float = 8.0
    erase_ack: float = 4.0
    write_ack: float = 2.5
    verify: float = 15.0
    post_verify_drain: float = 4.0
    connect_interval: float = 0.0043
    first_connect_delay: float = 0.020
    token_align: float = 0.050
    poll_sleep: float = 0.0002
    overall: float = 600.0

def load_pinned():
    actual = sha(PINNED.read_bytes())
    if actual != PINNED_SHA:
        raise RuntimeError(f"pinned RX118 loader hash mismatch {actual} != {PINNED_SHA}")
    spec = importlib.util.spec_from_file_location("rx118_pinned_loader", PINNED)
    mod = importlib.util.module_from_spec(spec); sys.modules[spec.name] = mod; spec.loader.exec_module(mod)
    return mod

def load_image(path: Path, mod) -> bytes:
    b = Path(path).read_bytes(); digest = sha(b)
    if len(b) != PINNED_IMG_SIZE or digest != PINNED_IMG_SHA:
        raise ValueError(f"image pin mismatch size={len(b)} sha256={digest}")
    plan = mod.plan_image(b)
    if plan.jamcrc != EXPECTED_JAMCRC or plan.verify_request != bytes.fromhex("01e0fc091000100100ff5f1800"):
        raise ValueError("image plan/CRC/VERIFY pin mismatch")
    return b

class ExchangeLogger:
    def __init__(self, path: Path | None):
        self.path = Path(path) if path else None
        self.fh = self.path.open("x", buffering=1, encoding="utf-8") if self.path else None
        self.seq = 0; self._t0 = time.monotonic()
    def emit(self, **obj):
        if not self.fh: return
        obj.setdefault("seq", self.seq); self.seq += 1
        obj.setdefault("t_ms", round((time.monotonic() - self._t0) * 1000.0, 3))
        self.fh.write(json.dumps(obj, sort_keys=True) + "\n"); self.fh.flush()
    def sync(self):
        if self.fh:
            try: os.fsync(self.fh.fileno())
            except OSError: pass
    def close(self):
        if self.fh: self.sync(); self.fh.close(); self.fh = None

class LiveLink:
    """Serial transport using the proven nonblocking RX109/RX228 prelude."""
    def __init__(self, port: str | None = None, *, serial_factory=None, logger: ExchangeLogger | None = None):
        if serial_factory is None:
            import serial
            serial_factory = serial.Serial
        self.logger = logger
        self.ser = serial_factory(port=port, baudrate=115200, bytesize=8, parity="N", stopbits=1,
                                  timeout=0.0, write_timeout=2.0, xonxoff=False, rtscts=False, dsrdtr=False, exclusive=True)
        for attr, val in (("dtr", False), ("rts", False)):
            try: setattr(self.ser, attr, val)
            except Exception: pass
        self.clock = time.monotonic; self.sleep = time.sleep; self.buf = bytearray(); self.rx_log_count = 0
    def reset_input(self):
        self.ser.reset_input_buffer(); self.buf.clear()
    def write(self, data: bytes, kind: str = "raw"):
        if self.logger: self.logger.emit(event="tx", kind=kind, length=len(data), frame_sha256=sha(data))
        try:
            self.ser.write(data); self.ser.flush()
        except Exception as exc:
            if self.logger: self.logger.emit(event="write_error", kind=kind, length=len(data), error=type(exc).__name__, detail=str(exc))
            raise
    def poll(self) -> bytes:
        try:
            waiting = int(getattr(self.ser, "in_waiting", 0) or 0)
            chunk = self.ser.read(waiting if waiting else 1)
        except Exception as exc:
            if self.logger: self.logger.emit(event="read_error", error=type(exc).__name__, detail=str(exc))
            raise
        if chunk:
            chunk = bytes(chunk); self.buf.extend(chunk); self.rx_log_count += 1
            if self.logger:
                self.logger.emit(event="rx_chunk", length=len(chunk), hex=chunk.hex(), sha256=sha(chunk))
        return chunk
    def close(self):
        try: self.ser.close()
        except Exception: pass

def _consume_markers_and_dup_ack(link: LiveLink, mod, logger: ExchangeLogger | None):
    changed = True
    while changed:
        changed = False
        if link.buf.startswith(mod.CONNECT_ACK):
            del link.buf[:len(mod.CONNECT_ACK)]
            if logger: logger.emit(event="duplicate_connect_ack_skipped", raw_ack_hex=mod.CONNECT_ACK.hex(), sha256=sha(mod.CONNECT_ACK))
            changed = True; continue
        for m in KNOWN_MARKERS:
            if link.buf.startswith(m):
                del link.buf[:len(m)]
                if logger: logger.emit(event="bridge_marker_skipped", marker=m.decode("ascii", "replace"))
                changed = True; break

def handshake_live(mod, link: LiveLink, timeouts: Timeouts, logger: ExchangeLogger | None) -> int:
    # Proven RX109/RX228 prelude, nonblocking; no quiet drain.
    link.reset_input()
    link.write(WAKE, "k1_wake"); link.sleep(0.45); link.reset_input()
    link.write(BRIDGE_ENTER, "k1_bridge_enter")
    t0 = link.clock(); next_send = t0 + timeouts.first_connect_delay; deadline = t0 + timeouts.handshake
    connect_sent = 0; connected = False; connected_at = None
    while True:
        now = link.clock()
        if not connected:
            if now >= deadline:
                raise mod.AckTimeoutError(f"no CONNECT_ACK within {timeouts.handshake}s after {connect_sent} CONNECT frames; partial={bytes(link.buf).hex()}")
            if now >= next_send:
                if connect_sent >= 2000:
                    raise mod.AckTimeoutError("CONNECT frame bound exceeded")
                link.write(mod.CONNECT, "connect")
                if logger: logger.emit(event="exchange_tx", kind="connect", index=connect_sent, length=len(mod.CONNECT), frame_sha256=sha(mod.CONNECT))
                connect_sent += 1; next_send = now + timeouts.connect_interval
        chunk = link.poll()
        if not connected:
            while True:
                if link.buf.startswith(mod.CONNECT_ACK):
                    del link.buf[:len(mod.CONNECT_ACK)]
                    connected = True; connected_at = link.clock()
                    if logger: logger.emit(event="connect_ack", connect_sent=connect_sent, raw_ack_hex=mod.CONNECT_ACK.hex(), sha256=sha(mod.CONNECT_ACK), elapsed_ms=round((connected_at - t0) * 1000.0, 3))
                    break
                marker = next((m for m in KNOWN_MARKERS if link.buf.startswith(m)), None)
                if marker:
                    del link.buf[:len(marker)]
                    if logger: logger.emit(event="bridge_marker_skipped", marker=marker.decode("ascii", "replace"))
                    continue
                break
        if connected:
            # Consume complete duplicates; only wait for an already-started partial known token (bounded).
            _consume_markers_and_dup_ack(link, mod, logger)
            if not link.buf:
                return connect_sent
            known = (mod.CONNECT_ACK,) + KNOWN_MARKERS
            if any(tok.startswith(bytes(link.buf)) for tok in known):
                if link.clock() >= connected_at + timeouts.token_align:
                    raise mod.AckTimeoutError(f"partial token alignment timeout: {bytes(link.buf).hex()}")
            else:
                raise mod.AckMismatchError(f"unexpected bytes after CONNECT_ACK: {bytes(link.buf)[:64].hex()}")
        if not chunk:
            link.sleep(timeouts.poll_sleep)
        if link.clock() >= deadline and not connected:
            raise mod.AckTimeoutError(f"no CONNECT_ACK within {timeouts.handshake}s after {connect_sent} CONNECT frames; partial={bytes(link.buf).hex()}")

def read_expected_token(mod, link: LiveLink, expected: bytes, what: str, timeout_s: float, logger: ExchangeLogger | None, timeouts: Timeouts) -> bytes:
    """Read one exact token, tolerating fragmentation and duplicate handshake tokens."""
    deadline = link.clock() + timeout_s; started = link.clock()
    while True:
        _consume_markers_and_dup_ack(link, mod, logger)
        if link.buf:
            b = bytes(link.buf)
            if b.startswith(expected):
                if len(b) >= len(expected):
                    raw = b[:len(expected)]; del link.buf[:len(expected)]
                    return raw
            elif not (expected.startswith(b) or any(tok.startswith(b) for tok in (mod.CONNECT_ACK,) + KNOWN_MARKERS)):
                raise mod.AckMismatchError(f"{what}: unexpected bytes {b[:96].hex()} (len={len(b)})")
        if link.clock() >= deadline:
            raw = bytes(link.buf)
            msg = f"{what}: ACK timeout after {timeout_s}s partial={raw[:96].hex()} ({len(raw)} B)"
            if logger: logger.emit(event="ack_timeout", what=what, partial_hex=raw.hex(), partial_len=len(raw))
            raise mod.AckTimeoutError(msg)
        chunk = link.poll()
        if not chunk: link.sleep(timeouts.poll_sleep)

def read_verify_reply(mod, link: LiveLink, expected_crc: int, timeout_s: float, logger: ExchangeLogger | None, timeouts: Timeouts):
    deadline = link.clock() + timeout_s; n = mod.VERIFY_REPLY_LEN
    while True:
        # Always strip known markers/duplicate ACKs BEFORE checking reply length:
        # a token may be coalesced in the same poll/chunk with the 11-byte verify reply.
        _consume_markers_and_dup_ack(link, mod, logger)
        if len(link.buf) >= n: break
        if link.clock() >= deadline: break
        chunk = link.poll()
        if not chunk: link.sleep(timeouts.poll_sleep)
    if len(link.buf) < n:
        raw = bytes(link.buf)
        if not raw:
            if logger: logger.emit(event="verify_timeout", raw_hex="")
            raise mod.VerifyTimeoutError("verify reply timeout (0 bytes)")
        if logger: logger.emit(event="verify_truncated", raw_hex=raw.hex(), length=len(raw))
        raise mod.VerifyTruncatedError(f"verify reply truncated: {len(raw)} of {n} bytes ({raw.hex()})")
    raw = bytes(link.buf[:n]); del link.buf[:n]
    observed = mod.parse_verify_reply(raw, expected_crc)  # strict 11-byte prefix/CRC; raises on mismatch
    return observed, raw

def drain_post_verify(link: LiveLink, timeouts: Timeouts, logger: ExchangeLogger | None = None) -> bytes:
    """Drain and log later reboot banner separately; never part of the 11-byte verify reply."""
    data = bytearray(link.buf); link.buf.clear(); deadline = link.clock() + timeouts.post_verify_drain
    while link.clock() < deadline:
        chunk = link.poll()
        if chunk: data.extend(chunk)
        else: link.sleep(0.001)
    raw = bytes(data); text = raw.decode("latin-1", "replace"); version = ""
    idx = text.find("VERSION:")
    if idx >= 0:
        end = idx
        while end < len(text) and text[end] not in "\r\n": end += 1
        version = text[idx:end]
    if logger: logger.emit(event="post_verify_banner", length=len(raw), hex=raw.hex(), sha256=sha(raw), version=version)
    return raw

def run_protocol(mod, link: LiveLink, image: bytes, logger: ExchangeLogger | None, timeouts: Timeouts):
    plan = mod.plan_image(image)
    if logger: logger.emit(event="session_start", image_sha256=plan.sha256, image_size=plan.size, expected_jamcrc=f"0x{EXPECTED_JAMCRC:08X}", pinned_loader_sha256=PINNED_SHA)
    assert len(mod.OEM_ERASE_ENTRIES) == 43 and len(mod.write_addresses()) == 373
    t_start = link.clock()
    connect_sent = handshake_live(mod, link, timeouts, logger)
    logger and logger.sync()
    if logger: logger.emit(event="handshake_done", connect_sent=connect_sent)
    erase_count = 0
    for entry in mod.OEM_ERASE_ENTRIES:
        if link.clock() - t_start > timeouts.overall: raise TimeoutError("overall bounded timeout before erase")
        frame = mod.build_erase_frame(entry.encoded); t = link.clock()
        if logger: logger.emit(event="exchange_tx", kind="erase", index=entry.index, encoded_address=f"0x{entry.encoded:08X}", offset=f"0x{entry.sector_start:08X}", length=entry.size, frame_sha256=sha(frame))
        link.write(frame, f"erase[{entry.index}]")
        exp = mod.expected_erase_ack(entry.encoded)
        ack = read_expected_token(mod, link, exp, f"erase[{entry.index}] 0x{entry.sector_start:08X}", timeouts.erase_ack, logger, timeouts)
        erase_count += 1
        if logger: logger.emit(event="exchange", kind="erase", index=entry.index, encoded_address=f"0x{entry.encoded:08X}", offset=f"0x{entry.sector_start:08X}", length=entry.size, frame_sha256=sha(frame), raw_ack_hex=ack.hex(), ack_sha256=sha(ack), elapsed_ms=round((link.clock()-t)*1000.0, 3))
        if erase_count % 10 == 0 and logger: logger.sync()
    assert erase_count == 43
    write_count = 0
    for idx, addr in enumerate(mod.write_addresses()):
        if link.clock() - t_start > timeouts.overall: raise TimeoutError("overall bounded timeout before write")
        block = image[idx * mod.BLOCK:(idx + 1) * mod.BLOCK]; frame = mod.build_write_frame(addr, block); t = link.clock()
        if logger: logger.emit(event="exchange_tx", kind="write", index=idx, offset=f"0x{addr:08X}", length=len(block), frame_sha256=sha(frame))
        link.write(frame, f"write[{idx}]")
        exp = mod.expected_write_ack(addr)
        ack = read_expected_token(mod, link, exp, f"write[{idx}] 0x{addr:08X}", timeouts.write_ack, logger, timeouts)
        write_count += 1
        if logger: logger.emit(event="exchange", kind="write", index=idx, offset=f"0x{addr:08X}", length=len(block), frame_sha256=sha(frame), raw_ack_hex=ack.hex(), ack_sha256=sha(ack), elapsed_ms=round((link.clock()-t)*1000.0, 3))
        if write_count % 10 == 0 and logger: logger.sync()
    assert write_count == 373
    if link.clock() - t_start > timeouts.overall: raise TimeoutError("overall bounded timeout before verify")
    if logger: logger.emit(event="exchange_tx", kind="verify", offset="0x011000", length=mod.APP_SIZE, frame_sha256=sha(mod.VERIFY_REQUEST))
    link.write(mod.VERIFY_REQUEST, "verify")
    t = link.clock()
    observed, reply = read_verify_reply(mod, link, plan.jamcrc, timeouts.verify, logger, timeouts)
    if observed != EXPECTED_JAMCRC: raise RuntimeError(f"verify CRC mismatch {observed:#010x}")
    if logger: logger.emit(event="exchange", kind="verify", offset="0x011000", length=mod.APP_SIZE, frame_sha256=sha(mod.VERIFY_REQUEST), raw_ack_hex=reply.hex(), ack_sha256=sha(reply), observed_jamcrc=f"0x{observed:08X}", elapsed_ms=round((link.clock()-t)*1000.0, 3))
    banner = drain_post_verify(link, timeouts, logger)
    if logger: logger.sync()
    return {"connect_sent": connect_sent, "erase_acks": erase_count, "write_acks": write_count, "verify_replies": 1,
            "verify_reply_hex": reply.hex(), "observed_jamcrc": f"0x{observed:08X}", "image_sha256": plan.sha256,
            "image_size": plan.size, "post_verify_banner_bytes": len(banner), "post_verify_banner_hex": banner.hex()[:400]}

def _image_path_default():
    return str(HERE/"speaker.bin")

class _ReplaySerial:
    """pyserial-shaped offline replay double used only by selftest; no hardware/file/socket."""
    def __init__(self, mod, mode: str):
        self.mod = mod; self.mode = mode; self.rx: list[bytes] = []
        self.connected = False; self.erase_sent = 0; self.write_sent = 0; self.verify_sent = 0
        self.closed = False; self.timeout = 0.0; self.write_timeout = 2.0; self.baudrate = 115200
        self.dtr = False; self.rts = False
    @property
    def in_waiting(self):
        return len(self.rx[0]) if self.rx else 0
    def reset_input_buffer(self):
        self.rx.clear()
    def _queue_fragmented(self, data: bytes):
        # intentionally fragment ACKs/replies to exercise real reassembly
        parts = [data[:3], data[3:7], data[7:]]
        self.rx.extend([p for p in parts if p])
    def _queue_coalesced(self, data: bytes):
        # keep token+reply coalesced in the same chunk/poll (adversarial verifier case)
        self.rx.extend([data[:4], data[4:10], data[10:]])
    def write(self, data: bytes):
        if data == WAKE or data == BRIDGE_ENTER:
            return len(data)
        if data == self.mod.CONNECT:
            if self.mode == "connect_timeout":
                return len(data)
            if not self.connected:
                self.connected = True
                if self.mode == "connect_fragmented":
                    self._queue_fragmented(self.mod.CONNECT_ACK)
                    self.rx.extend([b"#PT\r\n"])
                elif self.mode == "duplicate_ack":
                    self._queue_fragmented(self.mod.CONNECT_ACK + self.mod.CONNECT_ACK)
                else:
                    self.rx.append(self.mod.CONNECT_ACK)
            return len(data)
        if len(data) == 13 and data[:8] == b"\x01\xe0\xfc\xff\xf4\x06\x00\x0f":
            enc = int.from_bytes(data[8:12], "little"); self.erase_sent += 1
            if self.mode == "erase_timeout" and self.erase_sent == 1: return len(data)
            exp = bytearray(self.mod.expected_erase_ack(enc))
            if self.mode == "wrong_erase_ack" and self.erase_sent == 1:
                exp[3] ^= 0x55
            self._queue_fragmented(bytes(exp)); return len(data)
        if len(data) == 12 + self.mod.BLOCK and data[:9] == b"\x01\xe0\xfc\xff\xf4\x05\x10\x07\x00" and data[11:12] == b"\x00":
            a16 = int.from_bytes(data[9:11], "little"); self.write_sent += 1
            if self.mode == "write_timeout" and self.write_sent == 1: return len(data)
            exp = bytearray(self.mod.expected_write_ack(a16 << 8))
            if self.mode == "wrong_write_ack" and self.write_sent == 1:
                exp[3] ^= 0x55
            self._queue_fragmented(bytes(exp)); return len(data)
        if data == self.mod.VERIFY_REQUEST:
            self.verify_sent += 1
            if self.mode == "verify_timeout": return len(data)
            crc = 0x1130FB6A if self.mode == "verify_mismatch" else EXPECTED_JAMCRC
            reply = bytearray(self.mod.expected_verify_reply(crc))
            if self.mode == "verify_truncated":
                self._queue_fragmented(bytes(reply[:7])); return len(data)
            if self.mode == "verify_wrong_prefix":
                reply[0] ^= 0xFF
            if self.mode == "coalesced_marker_verify":
                self._queue_coalesced(b"#PT\r\n" + bytes(reply))
            elif self.mode == "coalesced_dupconn_verify":
                self._queue_coalesced(self.mod.CONNECT_ACK + bytes(reply))
            elif self.mode == "unknown_before_verify":
                self._queue_fragmented(b"\x99\x88" + bytes(reply))
            else:
                self._queue_fragmented(bytes(reply))
            if self.mode == "later_banner":
                self.rx.append(b"\r\nHKLFBOOT......\r\n VERSION:01020024\r\n")
            return len(data)
        return len(data)
    def flush(self): pass
    def read(self, n=1):
        if not self.rx: return b""
        chunk = self.rx.pop(0)
        if len(chunk) <= n: return chunk
        self.rx.insert(0, chunk[n:]); return chunk[:n]
    def close(self): self.closed = True

def selftest() -> int:
    mod = load_pinned(); image = load_image(Path(_image_path_default()), mod)
    logdir = HERE / "offline-tests"; logdir.mkdir(exist_ok=True)
    stamp = time.strftime("%Y%m%dT%H%M%SZ", time.gmtime())
    fast = Timeouts(handshake=0.10, erase_ack=0.03, write_ack=0.03, verify=0.05, post_verify_drain=0.01,
                    first_connect_delay=0.005, connect_interval=0.001, token_align=0.02, poll_sleep=0.00005, overall=10.0)
    checks = []
    def run_case(mode, expect_error=None):
        fake_box = {}
        def factory(**kw):
            s = _ReplaySerial(mod, mode); fake_box["serial"] = s; return s
        lp = logdir / f"stage2-live-replay-{mode}-{stamp}.jsonl"
        logger = ExchangeLogger(lp); link = LiveLink("offline-replay", serial_factory=factory, logger=logger)
        err = None; result = None
        try:
            result = run_protocol(mod, link, image, logger, fast)
        except Exception as exc:
            err = exc
            logger.emit(event="failure", error=type(exc).__name__, detail=str(exc), buffered_rx_hex=bytes(link.buf).hex()); logger.sync()
        finally:
            link.close(); logger.close()
        rawlog = lp.read_text().splitlines()
        return fake_box["serial"], err, result, rawlog, lp
    # 1 OK with fragmented ACKs + later banner separately
    ser, err, res, rawlog, lp = run_case("ok")
    assert err is None, err
    assert ser.erase_sent == 43 and ser.write_sent == 373 and ser.verify_sent == 1, (ser.erase_sent, ser.write_sent, ser.verify_sent)
    assert res["verify_reply_hex"] == "040e0801e0fc10a2373cfa" and res["observed_jamcrc"] == "0xFA3C37A2"
    assert sum(json.loads(l).get("kind") == "erase" and json.loads(l).get("event") == "exchange" for l in rawlog) == 43
    assert sum(json.loads(l).get("kind") == "write" and json.loads(l).get("event") == "exchange" for l in rawlog) == 373
    assert any(json.loads(l).get("event") == "post_verify_banner" for l in rawlog)
    checks.append("ok_fragmented_acks_418_frames_later_banner_separate")
    # 2 fragmented connect + duplicate ack alignment
    ser, err, res, rawlog, lp = run_case("connect_fragmented")
    assert err is None and ser.erase_sent == 43 and ser.write_sent == 373
    checks.append("connect_fragmented_marker_alignment")
    ser, err, res, rawlog, lp = run_case("duplicate_ack")
    assert err is None and ser.erase_sent == 43 and ser.write_sent == 373
    assert any(json.loads(l).get("event") == "duplicate_connect_ack_skipped" for l in rawlog)
    checks.append("duplicate_connect_ack_aligned")
    # 3 later banner separated (explicit mode)
    ser, err, res, rawlog, lp = run_case("later_banner")
    assert err is None and any(json.loads(l).get("event") == "post_verify_banner" and "VERSION:01020024" in (json.loads(l).get("version") or "") for l in rawlog)
    checks.append("later_banner_logged_separately")
    # 3b coalesced marker/duplicate ACK with verify reply (GPL 228C adversarial review defect fix)
    for mode in ("coalesced_marker_verify", "coalesced_dupconn_verify"):
        ser, err, res, rawlog, lp = run_case(mode)
        assert err is None and ser.erase_sent == 43 and ser.write_sent == 373 and ser.verify_sent == 1, (mode, err, ser.erase_sent, ser.write_sent, ser.verify_sent)
        assert res["verify_reply_hex"] == "040e0801e0fc10a2373cfa" and res["observed_jamcrc"] == "0xFA3C37A2", (mode, res)
        checks.append(f"{mode}_stripped_before_verify_parse")
    # 4 wrong ACKs and timeouts stop fail-closed with preserved log
    for mode, excname, expected_erases, expected_writes in [
        ("wrong_erase_ack", "AckMismatchError", 1, 0), ("erase_timeout", "AckTimeoutError", 1, 0),
        ("wrong_write_ack", "AckMismatchError", 43, 1), ("write_timeout", "AckTimeoutError", 43, 1),
        ("connect_timeout", "AckTimeoutError", 0, 0), ("verify_mismatch", "VerifyCrcMismatchError", 43, 373),
        ("verify_timeout", "VerifyTimeoutError", 43, 373), ("verify_truncated", "VerifyTruncatedError", 43, 373),
        ("verify_wrong_prefix", "VerifyFrameError", 43, 373), ("unknown_before_verify", "VerifyFrameError", 43, 373)]:
        ser, err, res, rawlog, lp = run_case(mode)
        assert err is not None and type(err).__name__ == excname, (mode, type(err).__name__ if err else None, str(err))
        assert (ser.erase_sent, ser.write_sent) == (expected_erases, expected_writes), (mode, ser.erase_sent, ser.write_sent)
        assert any(json.loads(l).get("event") == "failure" and json.loads(l).get("error") == excname for l in rawlog), (mode, "failure not logged")
        checks.append(f"{mode}_fails_closed_log_preserved")
    # 5 wrong image target rejected before serial use
    try:
        wrong_image = logdir / f"wrong-image-{stamp}.bin"
        wrong_image.write_bytes(image[:-1] + bytes((image[-1] ^ 1,)))
        load_image(wrong_image, mod)
    except ValueError:
        checks.append("wrong_image_pin_rejected")
    else:
        raise AssertionError("wrong image accepted")
    live = Timeouts()
    assert live.post_verify_drain >= 4.0 and live.erase_ack >= 4.0 and live.write_ack >= 2.5 and live.verify >= 15.0 and live.handshake >= 8.0
    checks.append("live_default_timeouts_bounded_banner_ge_4s")
    print(json.dumps({"selftest": "PASS", "checks": len(checks), "checks_passed": checks, "expected_frames": 418,
                      "pinned_loader_sha256": PINNED_SHA, "expected_jamcrc": "0xFA3C37A2",
                      "live_defaults_unchanged": True, "selftest_logs_under": str(logdir)}))
    return 0

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--plan", action="store_true")
    ap.add_argument("--selftest-mock", action="store_true", help="offline replay of actual LiveLink/protocol code")
    ap.add_argument("--execute", action="store_true")
    ap.add_argument("--confirm-owner-write-release", action="store_true")
    ap.add_argument("--port", default=DEFAULT_PORT)
    ap.add_argument("--image", default=_image_path_default())
    ap.add_argument("--log", default="")
    a = ap.parse_args()
    mod = load_pinned(); image = load_image(Path(a.image), mod)
    if a.selftest_mock: return selftest()
    if a.plan or not a.execute:
        plan = mod.plan_image(image)
        print(json.dumps({"mode": "plan_only_no_device", "image_sha256": plan.sha256, "size": plan.size,
                          "jamcrc": f"0x{plan.jamcrc:08X}", "erase_entries": len(mod.OEM_ERASE_ENTRIES),
                          "write_blocks": len(mod.write_addresses()), "verify_request": plan.verify_request.hex(),
                          "expected_reply": plan.expected_reply.hex(), "allowed_frames": 418,
                          "live_requires": "--execute --confirm-owner-write-release and explicit owner Stage 2 release",
                          "transport": "native OEM-equivalent LiveLink (proven RX109 nonblocking prelude)"}, indent=2))
        return 0
    if not a.port:
        ap.error("live write requires --port")
    if not a.confirm_owner_write_release:
        print("refusing live write without --confirm-owner-write-release", file=sys.stderr); return 3
    if not a.log:
        print("live write requires explicit new --log path", file=sys.stderr); return 3
    # Lead-side strict single-writer check before opening device; read-only lsof probe.
    try:
        import subprocess
        busy = subprocess.run(["lsof", "-t", a.port], capture_output=True, text=True).stdout.strip()
        if busy:
            print(f"refusing live write: port {a.port} busy by PID(s) {busy}", file=sys.stderr); return 4
    except FileNotFoundError:
        pass
    logger = ExchangeLogger(Path(a.log)); link = None
    try:
        link = LiveLink(a.port, logger=logger)
        logger.emit(event="live_start", port=a.port, image=a.image, image_sha256=PINNED_IMG_SHA)
        res = run_protocol(mod, link, image, logger, Timeouts())
        logger.emit(event="live_done", **res); logger.sync()
        print(json.dumps({"event": "live_done", **res}, sort_keys=True), flush=True)
        return 0
    except BaseException as exc:
        logger.emit(event="live_failure", error=type(exc).__name__, detail=str(exc)); logger.sync()
        print(json.dumps({"event": "live_failure", "error": type(exc).__name__, "detail": str(exc)}), file=sys.stderr, flush=True)
        return 2 if not isinstance(exc, KeyboardInterrupt) else 130
    finally:
        if link: link.close()
        logger.close()

if __name__ == "__main__":
    raise SystemExit(main())
