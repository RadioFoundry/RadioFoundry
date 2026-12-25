#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""FOTA updates over the debug link (docs/spec/fota.md, the FOTA command in docs/spec/debuglink.md 3.33): sends a new
image, or a delta from the image the radio runs, over any debug link port, then installs it.

  fota_push.py --port PORT info                        the radio's FOTA state
  fota_push.py --port PORT push NEW.bin                send the image (compressed when that fits), verify, install
  fota_push.py --port PORT push NEW.bin --from OLD.bin send a delta from OLD.bin (the image the radio runs)
  fota_push.py --port PORT push NEW.bin --sig NEW.bin.rfsig   a signed image (tools/fota/fota_sign.py); --key KEY.pem
                                                      signs on the fly
  fota_push.py --port PORT cancel                      drop a transfer

push refuses an image that would take away a way the radio takes updates now (unsigned images, Bluetooth): after
it installs, the next update would need a signature or the cable. --force sends it anyway.

PORT is anything the debug link opens: a serial device (a Bluetooth serial port included), socket://HOST:PORT,
rfc2217://HOST:PORT; or ws://RADIO, the radio's web control over the network link (one request in flight, from the
computer the radio is plugged into only). A transfer that stops (a lost link, Ctrl-C) resumes where it was: run the same push again
before the radio restarts and only the missing chunks go. NEW.bin is the application image (build/<board>/
rfoundry_<board>.bin), not the _install.bin with the BL2 in front."""
import argparse
import bisect
import hashlib
import os
import struct
import sys
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "rfoundry"))
import rfoundry_debug as dl  # noqa: E402
import rfoundry_ws  # noqa: E402
import fota_delta  # noqa: E402
import fota_sign  # noqa: E402
from rfoundry import stamp  # noqa: E402

CMD_FOTA = dl.FOTA
OP_INFO, OP_START, OP_DATA, OP_STATUS, OP_VERIFY, OP_INSTALL, OP_CANCEL, OP_SIGN = range(8)
KIND_FULL, KIND_DELTA = 0, 1
WIRE = 1
X_OK, X_BAD_ARG, X_BUSY, X_UNAVAILABLE, X_REFUSED = 0, 2, 3, 4, 7
X_FLASH, X_HASH, X_IMAGE, X_DELTA, X_ROOM, X_BASE, X_BATTERY = 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16
X_SIG, X_OLDER = 0x17, 0x18
APP_UNSIGNED, APP_BT_LINK = 0x0002, 0x0004  # app header flags (core/fota/fota_format.h)
STATUS = {X_OK: "ok", 1: "unknown command (firmware without CONFIG_FOTA)", X_BAD_ARG: "bad argument", X_BUSY: "busy",
          X_UNAVAILABLE: "no staging area on this radio", 6: "request too long (firmware without CONFIG_FOTA)",
          X_REFUSED: "refused", X_FLASH: "flash write failed", X_HASH: "the object's SHA-256 does not match",
          X_IMAGE: "the image is not for this radio (board, address or length)",
          X_DELTA: "the delta is not for the image the radio runs, or is damaged", X_ROOM: "too big for the staging area",
          X_BASE: "the delta was made from an image linked at another address than the radio's app",
          X_BATTERY: "the radio's battery is low: charge the radio, then install again (the image stays on the radio)",
          X_SIG: "the signature is wrong, or made with a key the radio doesn't hold, or for another image",
          X_OLDER: "the image is an older build than the radio runs (sign it with --downgrade to allow that)"}
REC = ["none", "pending", "writing", "trial", "confirmed", "rolling back", "rolled back", "failed", "superseded"]
XFER = ["idle", "receiving", "verifying", "ready", "failed"]
RETRIES = 32  # sends of one chunk in a pass; then the pass leaves it to STATUS
PHASE = ["", "hash", "old image", "apply delta", "new image", "plan", "done", "signature", "old image copy"]
FAIL = ["", "plan", "image header", "dry run", "flash", "verify", "never confirmed", "record log"]
APP_HDR_OFFSET = 0x400
APP_MAGIC = 0x48414652  # "RFAH"
APP_HDR = struct.Struct("<IHHIIIHH16s")
DATA_HDR = 9
LOST = (5, 6)  # DL_CMD_ERROR statuses for a request that arrived damaged (bad CRC, a length too long): it was lost


class FotaError(Exception):
    pass


def app_header(img):
    """The image's app header (core/fota/fota_format.h), or None"""
    if len(img) < APP_HDR_OFFSET + APP_HDR.size:
        return None
    f = APP_HDR.unpack_from(img, APP_HDR_OFFSET)
    if f[0] != APP_MAGIC:
        return None
    return {"app_start": f[3], "app_end": f[4], "build_seq": f[5], "flags": f[7],
            "board": f[8].split(b"\0")[0].decode("ascii", "replace")}


def decode_info(r):
    if len(r) < 55:
        raise FotaError(f"short INFO reply ({len(r)} bytes)")
    (wire, rec, rec_value, xs, kind, chunk, unit, full_max, delta_max, ln, have, chunks, build_seq, board,
     flags) = struct.unpack_from("<BBIBBHIIIIIII16sB", r)
    return {"wire": wire, "rec": rec, "rec_value": rec_value, "xfer": xs, "kind": kind, "chunk": chunk, "unit": unit,
            "full_max": full_max, "delta_max": delta_max, "len": ln, "have": have, "chunks": chunks,
            "build_seq": build_seq, "board": board.split(b"\0")[0].decode("ascii", "replace"),
            "unsigned": bool(flags & 1), "signed": bool(flags & 2), "delta_apart": bool(flags & 4),
            "keys": list(r[59:]) if len(r) > 59 else [],
            "running_len": struct.unpack_from("<I", r, 55)[0] if len(r) >= 59 else 0}


class Fota:
    """The FOTA command on one debug link"""

    def __init__(self, link, window=2, timeout=None):
        self.link = link
        self.window = max(1, window)
        self.timeout = timeout or link.timeout

    def _send(self, payload):
        self.link.seq = (self.link.seq + 1) & 0xFF
        self.link.s.write(dl.frame(CMD_FOTA, self.link.seq, payload))
        return self.link.seq

    def _recv(self, deadline):
        """(seq, status, data) of the next FOTA reply, None at the deadline. A request the radio got damaged comes back
        as (seq, None, status): it was lost, and is sent again like one that got no answer"""
        while True:
            r = self.link._read_frame(deadline)
            if r is None:
                return None
            cmd, seq, data = r
            if cmd == dl.CMD_ERROR:
                st = data[0] if data else None
                if st in LOST:
                    return seq, None, st
                raise FotaError(f"FOTA command: {STATUS.get(st, st)}")
            if cmd == CMD_FOTA | 0x80 and data:
                return seq, data[0], bytes(data[1:])

    def request(self, payload, tries=3, resent=None):
        """(status, data) of one request; sent again when no reply comes or the radio got it damaged. resent, a
        list, gets True when the request went more than once"""
        why = f"no answer to FOTA op {payload[0]} within {self.timeout} s"
        for t in range(tries):
            if t and resent is not None:
                resent.append(True)
            seq = self._send(payload)
            deadline = time.monotonic() + self.timeout
            while True:
                r = self._recv(deadline)
                if r is None:
                    break
                if r[1] is None:
                    # The seq of a damaged frame may be damaged too; with one request in flight it was this one
                    why = f"FOTA op {payload[0]}: {STATUS.get(r[2], r[2])}"
                    break
                if r[0] == seq:
                    return r[1], r[2]
        raise FotaError(f"{why}, {tries} tries, on {self.link.port}")

    def must(self, payload, what):
        st, data = self.request(payload)
        if st != X_OK:
            raise FotaError(f"{what}: {STATUS.get(st, st)}")
        return data

    def info(self):
        return decode_info(self.must(bytes([OP_INFO]), "INFO"))

    def start(self, kind, obj, sig=None):
        """START, then SIGN when sig (manifest and signature, fota_sign.py) is given"""
        man = sig[:fota_sign.MANIFEST.size] if sig else b""
        data = self.must(struct.pack("<BBI", OP_START, kind, len(obj)) + hashlib.sha256(obj).digest() + man, "START")
        chunk, chunks, have = struct.unpack_from("<HII", data)
        if sig:
            self.must(bytes([OP_SIGN]) + sig[fota_sign.MANIFEST.size:], "SIGN")
        return chunk, chunks, have

    def missing(self, chunks):
        """The chunk numbers the radio doesn't have, and its transfer state"""
        out, at, xs = [], 0, None
        while at < chunks:
            data = self.must(struct.pack("<BI", OP_STATUS, at), "STATUS")
            xs, _, n, frm = struct.unpack_from("<BIII", data)
            bits = data[13:]
            if n != chunks or not bits:
                raise FotaError(f"STATUS: the radio has {n} chunks, expected {chunks}")
            for j, b in enumerate(bits):
                for k in range(8):
                    i = frm + 8 * j + k
                    if i < chunks and not (b >> k) & 1:
                        out.append(i)
            at = frm + 8 * len(bits)
        return out, xs

    def send_chunks(self, obj, chunk, todo, progress=None):
        """Sends the chunks in todo with up to window requests in flight; returns the ones to send again. A radio that
        programs its image a whole unit at a time, in order, answers busy to a chunk past a unit still missing one: a
        lost chunk goes again at once, ahead of the rest, and a busy one goes back in order behind it"""
        todo = sorted(todo)
        again = []
        flight = {}  # seq -> (idx, sent at)
        tries = {}  # idx -> sends so far
        done = 0
        stalled = False  # a busy answer came: nothing more goes while earlier requests are still out

        def retry(i, ahead):
            tries[i] = tries.get(i, 1) + 1
            if tries[i] > RETRIES:
                again.append(i)
            elif ahead:
                todo.insert(0, i)
            else:
                bisect.insort(todo, i)
        while todo or flight:
            while todo and len(flight) < self.window and not (stalled and flight):
                i = todo.pop(0)
                b = obj[i * chunk:(i + 1) * chunk]
                seq = self._send(struct.pack("<BII", OP_DATA, i, zlib.crc32(b)) + b)
                flight[seq] = (i, time.monotonic())
            stalled = False
            oldest = min(t for _, t in flight.values())
            r = self._recv(oldest + self.timeout)
            if r is None:
                # The oldest request or its reply was lost; the ones after it may still answer
                for seq, (i, t) in list(flight.items()):
                    if t <= oldest:
                        del flight[seq]
                        retry(i, True)
                continue
            seq, st, data = r
            if seq not in flight:
                continue  # a late reply to a request already given up on, or a damaged seq: the timeout finds it
            i, _ = flight.pop(seq)
            if st is None or st == X_BAD_ARG:
                retry(i, True)  # the radio got the request or the chunk damaged
            elif st == X_OK:
                done += 1
                if progress:
                    progress(done)
            elif st == X_BUSY:
                # Waits for the requests still out (the missing chunk among them) instead of asking again at once
                retry(i, False)
                stalled = True
            elif st == X_FLASH:
                # A page or unit that starts over: STATUS after the pass finds every chunk it lost
                again.append(i)
            elif st == X_REFUSED:
                raise FotaError("DATA refused: the transfer is gone (the radio restarted or another host cancelled)")
            else:
                raise FotaError(f"DATA {i}: {STATUS.get(st, st)}")
        return again

    def verify(self, progress=None):
        while True:
            st, data = self.request(bytes([OP_VERIFY]))
            if len(data) >= 9:
                phase, done, total = struct.unpack_from("<BII", data)
                if progress:
                    progress(phase, done, total)
            if st == X_OK:
                return
            if st != X_BUSY:
                raise FotaError(f"VERIFY: {STATUS.get(st, st)}")

    def install(self, token):
        resent = []
        st, data = self.request(struct.pack("<BI", OP_INSTALL, token), resent=resent)
        if st == X_REFUSED and resent:
            # The first INSTALL may have been taken and only its reply lost: then the record says pending
            try:
                if self.info()["rec"] == 1:
                    return
            except FotaError:
                return  # no answer: the radio restarted to install
        if st != X_OK:
            why = data[0] if data else 0
            raise FotaError(f"INSTALL: {STATUS.get(st, st)}" + (f" (restart refused, reason {why})" if why else ""))

    def cancel(self):
        self.must(bytes([OP_CANCEL]), "CANCEL")


class FotaWs(Fota):
    """The FOTA requests as binary /ws frames ('O' and the request, docs/spec/tcp-services.md 5.1), one in flight: a
    reply carries no sequence number, so a late one could be taken for the next request's"""

    def __init__(self, ws, timeout):
        self.link = ws
        self.link.port = "/ws"
        self.window = 1
        self.timeout = timeout
        self.seq = 0

    def _send(self, payload):
        self.seq = (self.seq + 1) & 0xFF
        self.link.send(b"O" + bytes(payload), op=rfoundry_ws.OP_BINARY)
        return self.seq

    def _recv(self, deadline):
        r = self.link.recv(max(0.01, deadline - time.monotonic()), binary=b"O")
        if r is None or len(r) < 2:
            return None
        return self.seq, r[1], r[2:]


def link_call(fn, tries=3):
    """fn() on the debug link, again when the radio got the request damaged or no answer came"""
    for t in range(tries):
        try:
            return fn()
        except dl.DebugLinkError as e:
            if (e.status is not None and e.status not in LOST) or t == tries - 1:
                raise


def show_info(i):
    rec = REC[i["rec"]] if i["rec"] < len(REC) else str(i["rec"])
    if i["rec"] == 7:
        rec += f" ({FAIL[i['rec_value']] if i['rec_value'] < len(FAIL) else i['rec_value']})"
    elif i["rec"] == 3:
        rec += f" (start {i['rec_value']})"
    print(f"board {i['board'] or '?'}, build {i['build_seq']}, last install: {rec}")
    room = (f"{i['full_max']} bytes for a full image, {i['delta_max']} for a delta" if i["full_max"] or i["delta_max"]
            else "none now (the staging flash doesn't answer, or the running image is too long)")
    print(f"staging: {room}, erase unit {i['unit']}; "
          f"unsigned images {'taken' if i['unsigned'] else 'refused (build without CONFIG_FOTA_UNSIGNED)'}")
    if i["signed"]:
        names = {0: "empty", fota_sign.ALG_RSA2048: "RSA-2048"}
        print("key slots: " + ", ".join(f"{k} {names.get(a, a)}" for k, a in enumerate(i["keys"])))
    xs = XFER[i["xfer"]] if i["xfer"] < len(XFER) else str(i["xfer"])
    if i["xfer"]:
        kind = "delta" if i["kind"] == KIND_DELTA else "full image"
        print(f"transfer: {xs}, {kind} of {i['len']} bytes, {i['have']} of {i['chunks']} chunks")
    else:
        print("transfer: idle")


def fits(patch, new, info):
    """The delta and the image it builds fit the staging area together (the delta sits at its top); the swap also
    takes the running image's pages when that one is longer. A radio that stages in an external image keeps the delta
    apart from the image it builds: each has its own room"""
    if info.get("delta_apart"):
        return len(patch) <= info["delta_max"] and len(new) <= info["full_max"]
    unit = max(1, info["unit"])
    image = max(len(new), info.get("running_len", 0))
    return len(patch) <= info["delta_max"] and image + -(-len(patch) // unit) * unit <= info["delta_max"] + unit


def choose(new, old, info, out=print):
    """(kind, object): a delta from old when the radio runs it, else a delta from nothing (the image LZ4 compressed);
    the whole image when that is no smaller or does not fit the staging area"""
    if old is not None:
        oh = app_header(old)
        if oh is None:
            raise FotaError("--from: no app header in the old image")
        if oh["build_seq"] != info["build_seq"] or oh["board"] != info["board"]:
            raise FotaError(f"--from: the radio runs build {info['build_seq']}, the old image is build "
                           f"{oh['build_seq']}: send the whole image (no --from) or the image the radio runs")
    patch = fota_delta.make(old or b"", new)
    what = "delta" if old is not None else "compressed image"
    if len(patch) >= len(new):
        out(f"{what} {len(patch)} bytes is no smaller than the image: sending the whole image")
        return KIND_FULL, new
    if not fits(patch, new, info):
        out(f"{what} {len(patch)} bytes and the image do not fit the staging area together: sending the whole image")
        return KIND_FULL, new
    out(f"{what}: {len(patch)} bytes for a {len(new)}-byte image ({100 * len(patch) / len(new):.1f} %)")
    return KIND_DELTA, patch


def running_version(fota):
    """The radio's VERSION keys ({} when it doesn't answer); over /ws, the hello"""
    if hasattr(fota.link, "hello"):  # /ws: the hello carries the model
        return fota.link.hello
    try:
        return link_call(fota.link.version)
    except (dl.DebugLinkError, FotaError):
        return {}


def lost_ways(h, info, v):
    """The ways the radio takes updates now that the image h (app_header) would take away"""
    lost = []
    if info["unsigned"] and not h["flags"] & APP_UNSIGNED:
        lost.append("unsigned images (the image is built without CONFIG_FOTA_UNSIGNED: later updates need a signature)")
    if "BT_HOSTLINK" in v.get("features", "").split(",") and not h["flags"] & APP_BT_LINK:
        lost.append("Bluetooth (the image is built without CONFIG_BT_HOSTLINK: later updates need the cable)")
    return lost


def stamped(fota, new, old, model, v=None):
    """new stamped with model, else with the model the radio runs (docs/spec/image-stamp.md), as an installer does;
    old as the radio holds it: stamped with that model only when it came from the stamp (model_from=stamp, or no
    model_from from firmware before the key), else blank, so a delta is made from the bytes the radio holds. v: the
    radio's VERSION keys, when already read"""
    if v is None:
        v = running_version(fota)
    running = v.get("model")
    model = model or running
    if model and stamp.find(new) is not None:
        new = stamp.patch(new, model)
    if old is not None and running and v.get("model_from", "stamp") == "stamp" and stamp.find(old) is not None:
        old = stamp.patch(old, running)
    return new, old


def push(fota, new, old=None, install=True, token=None, rounds=20, out=print, model=None, sig=None, force=False):
    info = fota.info()
    if info["wire"] != WIRE:
        raise FotaError(f"the radio speaks FOTA wire version {info['wire']}, this tool {WIRE}")
    if not info["full_max"] and not info["delta_max"]:
        raise FotaError("the radio has no staging room now: its staging flash doesn't answer, or the running image is "
                       "too long. The radio keeps running; update it by cable")
    h = app_header(new)
    if h is None:
        raise FotaError("no app header at 0x400: pass the application image, built with CONFIG_FOTA (not _install.bin)")
    if h["board"] != info["board"]:
        raise FotaError(f"the image is for {h['board']}, the radio is {info['board'] or 'unknown'}")
    if h["app_end"] - h["app_start"] != len(new):
        raise FotaError(f"the image is {len(new)} bytes, its header says {h['app_end'] - h['app_start']}")
    if sig is not None:
        if len(sig) != fota_sign.MANIFEST.size + fota_sign.RSA_BYTES or sig[:fota_sign.MANIFEST.size] != \
                fota_sign.manifest(new, sig[2], bool(sig[3] & fota_sign.MAN_DOWNGRADE)):
            raise FotaError("the signature file is not for this image")
    elif not info["unsigned"]:
        raise FotaError("the radio takes signed images only: pass --sig or --key (firmware without "
                       "CONFIG_FOTA_UNSIGNED=y)")
    v = running_version(fota)
    lost = lost_ways(h, info, v)
    if lost and not force:
        raise FotaError("after this image installs, the radio would no longer take updates by " + "; or by ".join(lost)
                        + ". Rebuild with those switches, or pass --force to send it anyway")
    for w in lost:
        out(f"--force: the radio will no longer take updates by {w}")
    new, old = stamped(fota, new, old, model, v)
    kind, obj = choose(new, old, info, out)
    chunk, chunks, have = fota.start(kind, obj, sig)
    if have:
        out(f"resuming: the radio has {have} of {chunks} chunks")
    t0 = time.monotonic()
    sent = [0]

    def progress(done):
        sent[0] = done
        if done % 16 == 0:
            rate = done * chunk / max(1e-3, time.monotonic() - t0)
            sys.stderr.write(f"\r  {done} chunks, {rate / 1024:.1f} KB/s ")
            sys.stderr.flush()

    for _ in range(rounds):
        todo, _ = fota.missing(chunks)
        if not todo:
            break
        out(f"sending {len(todo)} of {chunks} chunks of {chunk} bytes")
        fota.send_chunks(obj, chunk, todo, progress)
        sys.stderr.write("\n")
    else:
        todo, _ = fota.missing(chunks)
        if todo:
            raise FotaError(f"{len(todo)} chunks still missing after {rounds} rounds: run the push again to resume")
    secs = time.monotonic() - t0
    out(f"sent in {secs:.0f} s; verifying")

    def vprog(phase, done, total):
        name = PHASE[phase] if phase < len(PHASE) else str(phase)
        sys.stderr.write(f"\r  {name}: {done}/{total}      ")
        sys.stderr.flush()

    fota.verify(vprog)
    sys.stderr.write("\n")
    if not install:
        out("verified; not installed (--no-install). INSTALL later with the same push, or cancel")
        return
    if token is None and hasattr(fota.link, "hello"):
        token = fota.link.hello.get("fota_token")     # /ws: in the hello, to the host only
        if token is None:
            raise FotaError("/ws gave no restart token (fota_token): not the host, or no FOTA area")
    if token is None:
        try:
            token = link_call(fota.link.chip)["token"]
        except dl.DebugLinkError as e:
            raise FotaError(f"INFO_CHIP for the restart token: {e}")
    fota.install(token)
    out("installing: the radio restarts, installs and starts the new image, which confirms after it runs for "
        "10 s. A new image that never confirms is rolled back after 3 starts. Check with: fota_push.py info")


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="debug link port: a device, socket://HOST:PORT, rfc2217://HOST:PORT; or "
                    "ws://HOST, the radio's web control")
    ap.add_argument("--timeout", type=float, default=2.0, help="seconds to wait for a reply (default 2; "
                    "allow 3 or more over Bluetooth)")
    ap.add_argument("--window", type=int, default=2, help="DATA requests in flight (default 2)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("info")
    p = sub.add_parser("push")
    p.add_argument("image")
    p.add_argument("--from", dest="old", help="the image the radio runs: send a delta from it")
    p.add_argument("--no-install", action="store_true", help="stop after the radio verified the image")
    p.add_argument("--model", help="the model to stamp in the image (default: the one the radio runs with)")
    p.add_argument("--sig", help="the image's signature file (fota_sign.py sign)")
    p.add_argument("--key", help="sign with this private key (PEM) instead")
    p.add_argument("--force", action="store_true", help="send an image that would take away a way the radio takes "
                   "updates now (unsigned images, Bluetooth)")
    sub.add_parser("cancel")
    args = ap.parse_args(argv)
    try:
        if args.port and args.port.startswith("ws://"):
            host, _, port = args.port[5:].rstrip("/").partition(":")
            link = rfoundry_ws.WebControl(host, int(port or 80), timeout=max(args.timeout, 5.0))
            if not link.hello.get("control"):
                raise FotaError("/ws: FOTA is taken only from the computer the radio is plugged into")
        else:
            link = dl.DebugLink(args.port, timeout=args.timeout)
        with link:
            fota = FotaWs(link, args.timeout) if isinstance(link, rfoundry_ws.WebControl) else \
                Fota(link, args.window, args.timeout)
            if args.cmd == "info":
                show_info(fota.info())
            elif args.cmd == "cancel":
                fota.cancel()
                print("cancelled")
            else:
                new = open(args.image, "rb").read()
                old = open(args.old, "rb").read() if args.old else None
                sig = open(args.sig, "rb").read() if args.sig else \
                    fota_sign.sign_image(new, args.key) if args.key else None
                push(fota, new, old, install=not args.no_install, model=args.model, sig=sig, force=args.force)
    except (FotaError, dl.DebugLinkError, fota_delta.DeltaError, stamp.StampError, fota_sign.SignError, rfoundry_ws.WebControlError,
            OSError) as e:
        print(f"fota_push: {e}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\nstopped: run the same push again to resume", file=sys.stderr)
        return 130
    return 0


if __name__ == "__main__":
    sys.exit(main())
