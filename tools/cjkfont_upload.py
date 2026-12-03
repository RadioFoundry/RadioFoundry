#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Write the CJK flash face to a radio over TFTP (docs/spec/tftp.md 5.3).

The face image (tools/cjkfont.py --out-bin) does not fit in the firmware: it lives in the radio's data flash and
is written through the TFTP server the radio runs on its USB network link. This script is that client, so a new
firmware gets its face with one command after flashing. Only the Python standard library is used: no package to
install, and TFTP is small (RFC 1350 with the blksize and tsize options of RFC 2347, 2348, 2349).

    python3 tools/cjkfont_upload.py --host 192.168.10.2 build/cjkfont.bin
    python3 tools/cjkfont_upload.py --host rfoundry-1234567.local build/cjkfont.bin
    python3 tools/cjkfont_upload.py --check build/cjkfont.bin

The image is checked here first (magic, version, glyph size, slot count, CRC), the radio is asked for info.txt so
its board and firmware show, and the stored face is read back and compared after the write (--no-verify turns the
read back off). The radio must be in USB network mode with Settings > Connections > TFTP codeplug write on; it
erases the stored face as the transfer starts, so a transfer that stops leaves no face, never a half one.
"""
import argparse
import os
import socket
import struct
import sys
import time
import zlib

OP_RRQ, OP_WRQ, OP_DATA, OP_ACK, OP_ERROR, OP_OACK = 1, 2, 3, 4, 5, 6

ERROR_NAMES = {
    0: "not defined", 1: "file not found", 2: "access denied", 3: "disk full", 4: "illegal operation",
    5: "unknown transfer id", 6: "file exists", 7: "no such user", 8: "option refused",
}

# The radio's UDP gateway carries 600-byte frames, so its TFTP takes at most 554 bytes a block (docs/spec/tftp.md 1)
MAX_BLKSIZE = 554

# The flash face image: the header cjk_font_flash_hdr_t (core/ui/cjk_font.h) and its slot size
MAGIC = 0x314B4A43        # "CJK1"
VERSION = 1
HEADER = 32
GLYPH_BYTES = 32


class TftpFailure(Exception):
    """A transfer that failed: an error packet from the radio, or no answer."""

    def __init__(self, message, code=None):
        Exception.__init__(self, message)
        self.code = code


def error_packet(pkt):
    code = struct.unpack("!H", pkt[2:4])[0]
    text = pkt[4:].split(b"\x00")[0].decode("ascii", "replace")
    return TftpFailure("radio answered error %d (%s): %s" % (code, ERROR_NAMES.get(code, "?"), text), code)


def opcode(pkt):
    return struct.unpack("!H", pkt[:2])[0] if len(pkt) >= 2 else None


def block_number(pkt):
    return struct.unpack("!H", pkt[2:4])[0]


def parse_options(payload):
    """The name/value pairs of an OACK (RFC 2347): {'blksize': '554', 'tsize': '671776'}."""
    fields = payload.split(b"\x00")
    out = {}
    for i in range(0, len(fields) - 1, 2):
        if not fields[i]:
            break
        out[fields[i].decode("ascii", "replace").lower()] = fields[i + 1].decode("ascii", "replace")
    return out


def resolve(host, port):
    try:
        info = socket.getaddrinfo(host, port, socket.AF_INET, socket.SOCK_DGRAM)
    except socket.gaierror as exc:
        raise TftpFailure("cannot resolve %s (%s): pass the radio's IP address, e.g. --host 192.168.10.2"
                          % (host, exc))
    return info[0][4]


class Client:
    """A one-transfer-at-a-time TFTP client, IPv4, octet mode."""

    def __init__(self, host, port, blksize, timeout, retries):
        self.addr = resolve(host, port)
        self.blksize = max(8, min(blksize, MAX_BLKSIZE))
        self.timeout = timeout
        self.retries = retries
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.peer = None

    def close(self):
        self.sock.close()

    def _request(self, op, remote, options):
        parts = [remote.encode("ascii"), b"\x00octet\x00"]
        for name, value in options.items():
            parts += [name.encode("ascii"), b"\x00", str(value).encode("ascii"), b"\x00"]
        return struct.pack("!H", op) + b"".join(parts)

    def _round(self, pkt, to, check):
        """Send pkt and return what check() accepts; a silent peer gets the same packet again."""
        for _ in range(self.retries + 1):
            try:
                self.sock.sendto(pkt, to)
            except OSError:
                continue
            deadline = time.monotonic() + self.timeout
            while True:
                left = deadline - time.monotonic()
                if left <= 0:
                    break
                self.sock.settimeout(left)
                try:
                    reply, addr = self.sock.recvfrom(65536)
                except socket.timeout:
                    break
                except OSError:
                    break       # a closed port answers with an ICMP error: treat it as silence and retry
                got = check(reply, addr)
                if got is not None:
                    return got
        raise TftpFailure("no answer from %s:%d" % to)

    def put(self, data, remote, progress=None):
        """Write data as remote, options first, returning when the radio ACKed the last block."""
        req = self._request(OP_WRQ, remote, {"blksize": self.blksize, "tsize": len(data)})
        blk = {"n": self.blksize}

        def start(reply, addr):
            op = opcode(reply)
            if op == OP_ERROR:
                raise error_packet(reply)
            if op == OP_OACK:
                opts = parse_options(reply[2:])
                blk["n"] = max(8, min(int(opts.get("blksize", blk["n"])), self.blksize))
                self.peer = addr
                return True
            if op == OP_ACK and block_number(reply) == 0:
                blk["n"] = 512      # the radio ignored the options
                self.peer = addr
                return True
            return None

        self._round(req, self.addr, start)
        size, off, number = len(data), 0, 1
        if progress:
            progress(0, size)
        while True:
            chunk = data[off:off + blk["n"]]
            pkt = struct.pack("!HH", OP_DATA, number) + chunk

            def acked(reply, addr, want=number):
                op = opcode(reply)
                if op == OP_ERROR:
                    raise error_packet(reply)
                if op == OP_ACK and block_number(reply) == want:
                    return True
                return None

            self._round(pkt, self.peer, acked)
            off += len(chunk)
            if progress:
                progress(off, size)
            number = (number + 1) & 0xFFFF
            if len(chunk) < blk["n"]:
                return

    def get(self, remote, progress=None):
        """Read remote in full. The radio's tsize drives the progress bar when it answers with one."""
        req = self._request(OP_RRQ, remote, {"blksize": self.blksize, "tsize": 0})
        blk = {"n": self.blksize}
        total = {"n": None}

        def start(reply, addr):
            op = opcode(reply)
            if op == OP_ERROR:
                raise error_packet(reply)
            if op == OP_OACK:
                opts = parse_options(reply[2:])
                blk["n"] = max(8, min(int(opts.get("blksize", blk["n"])), self.blksize))
                if "tsize" in opts:
                    total["n"] = int(opts["tsize"])
                self.peer = addr
                return ("oack",)
            if op == OP_DATA:
                self.peer = addr
                return ("data", block_number(reply), reply[4:])
            return None

        first = self._round(req, self.addr, start)
        out = bytearray()
        if first[0] == "oack":
            number = 1
            ack = struct.pack("!HH", OP_ACK, 0)
        else:
            _, number, payload = first
            blk["n"] = 512      # the radio ignored the options
            out += payload
            if progress:
                progress(len(out), total["n"])
            ack = struct.pack("!HH", OP_ACK, number)
            if len(payload) < blk["n"]:
                self.sock.sendto(ack, self.peer)
                return bytes(out)
            number = (number + 1) & 0xFFFF

        while True:
            def data_block(reply, addr, want=number):
                op = opcode(reply)
                if op == OP_ERROR:
                    raise error_packet(reply)
                if op == OP_DATA and block_number(reply) == want:
                    return reply[4:]
                return None

            payload = self._round(ack, self.peer, data_block)
            out += payload
            if progress:
                progress(len(out), total["n"])
            ack = struct.pack("!HH", OP_ACK, number)
            if len(payload) < blk["n"]:
                self.sock.sendto(ack, self.peer)
                return bytes(out)
            number = (number + 1) & 0xFFFF


def progress_line(done, total):
    if total:
        text = "%3d%% %d/%d bytes" % (done * 100 // total, done, total)
    else:
        text = "%d bytes" % done
    sys.stderr.write("\r  " + text + "   ")
    if total and done >= total:
        sys.stderr.write("\n")
    sys.stderr.flush()


def check_image(path):
    """The image as (bytes, start, count, filled) after the checks the radio's writer applies, or raise ValueError."""
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < HEADER:
        raise ValueError("shorter than the %d-byte header" % HEADER)
    magic, start, count, glyph, version, crc, _reserved = struct.unpack("<IHHHHII", data[:20])
    if magic != MAGIC:
        raise ValueError("not a CJK face image (magic %08X, not %08X)" % (magic, MAGIC))
    if version != VERSION:
        raise ValueError("version %d, not %d" % (version, VERSION))
    if glyph != GLYPH_BYTES:
        raise ValueError("glyph size %d, not %d" % (glyph, GLYPH_BYTES))
    if count == 0 or start + count > 0x10000:
        raise ValueError("the code points are not in the BMP")
    expected = HEADER + count * GLYPH_BYTES
    if len(data) != expected:
        raise ValueError("%d bytes, but the header's %d slots need %d" % (len(data), count, expected))
    if zlib.crc32(data[HEADER:]) & 0xFFFFFFFF != crc:
        raise ValueError("CRC mismatch: the image is corrupt or was edited by hand")
    blank = b"\x00" * GLYPH_BYTES
    filled = sum(1 for i in range(count)
                 if data[HEADER + i * GLYPH_BYTES:HEADER + (i + 1) * GLYPH_BYTES] != blank)
    return data, start, count, filled


def main(argv=None):
    ap = argparse.ArgumentParser(description="Write the CJK flash face to a radio over TFTP")
    ap.add_argument("image", nargs="?", default=os.path.join("build", "cjkfont.bin"),
                    help="the face image (default build/cjkfont.bin)")
    ap.add_argument("--host", help="the radio's address or mDNS name, e.g. rfoundry-1234567.local")
    ap.add_argument("--port", type=int, default=69, help="the TFTP port (default 69)")
    ap.add_argument("--blksize", type=int, default=MAX_BLKSIZE,
                    help="bytes a block (default and maximum %d)" % MAX_BLKSIZE)
    ap.add_argument("--timeout", type=float, default=3.0, help="seconds before a block is sent again (default 3)")
    ap.add_argument("--retries", type=int, default=5, help="resends before giving up (default 5)")
    ap.add_argument("--check", action="store_true", help="check the image and exit, no radio")
    ap.add_argument("--no-verify", action="store_true", help="do not read the face back and compare")
    ap.add_argument("--backup", metavar="PATH", help="save the stored face there before writing")
    ap.add_argument("--force", action="store_true", help="write without asking")
    args = ap.parse_args(argv)

    if not args.host and not args.check:
        ap.error("give --host (or --check to only check the image)")

    try:
        data, start, count, filled = check_image(args.image)
    except OSError as exc:
        ap.error("cannot read %s: %s (build it with tools/cjkfont.py --gb2312-level1 --out-bin)"
                 % (args.image, exc))
    except ValueError as exc:
        ap.error("%s: %s" % (args.image, exc))

    print("image %s" % args.image)
    print("  %d bytes, %d slots U+%04X..U+%04X, %d with a glyph"
          % (len(data), count, start, start + count - 1, filled))
    if args.check:
        return 0

    try:
        client = Client(args.host, args.port, args.blksize, args.timeout, args.retries)
    except TftpFailure as exc:
        print("error: %s" % exc, file=sys.stderr)
        return 1

    try:
        try:
            info = client.get("info.txt").decode("ascii", "replace")
            for line in info.splitlines():
                if line.startswith(("board:", "firmware:", "codeplug_write:")):
                    print("radio %s" % line)
            if "codeplug_write: off" in info:
                print("error: TFTP codeplug writes are off: turn on Settings > Connections > "
                      "TFTP codeplug write", file=sys.stderr)
                return 1
        except TftpFailure as exc:
            print("warning: info.txt: %s" % exc, file=sys.stderr)

        if args.backup:
            try:
                old = client.get("cjkfont.bin")
                with open(args.backup, "wb") as f:
                    f.write(old)
                print("stored face saved to %s (%d bytes)" % (args.backup, len(old)))
            except TftpFailure as exc:
                print("no stored face to save: %s" % exc)

        if not args.force:
            try:
                answer = input("Write %d bytes to %s (the stored face is lost if this stops)? [y/N] "
                               % (len(data), args.host))
            except EOFError:
                answer = ""
            if answer.strip().lower() not in ("y", "yes"):
                print("stopped, nothing written")
                return 1

        print("writing cjkfont.bin")
        client.put(data, "cjkfont.bin", progress_line)
        print("written: %d bytes" % len(data))

        if not args.no_verify:
            print("reading it back")
            back = client.get("cjkfont.bin", progress_line)
            if back == data:
                print("verified: the stored face is byte for byte the image")
            else:
                where = next((i for i in range(min(len(back), len(data))) if back[i] != data[i]),
                             min(len(back), len(data)))
                print("error: the stored face differs (%d bytes back): first difference at byte %d"
                      % (len(back), where), file=sys.stderr)
                return 2
    except TftpFailure as exc:
        print("error: %s" % exc, file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("\ninterrupted: the radio has no stored face until this runs again", file=sys.stderr)
        return 1
    finally:
        client.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
