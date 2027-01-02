#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""
APRS host helper for a RadioFoundry radio in KISS mode (docs/spec/aprs.md 9): the APRS-IS connection for the
radio's iGate, a KISS TCP port for APRS programs (APRSdroid, Xastir, YAAC ...), and NMEA forwarding from a GPS on the
computer.

    aprs_gate.py --port /dev/cu.usbmodemXXXX | --port udp:192.168.10.1 [--call CALL] [--passcode N]
                 [--server rotate.aprs2.net:14580] [--filter "m/50"] [--no-is]
                 [--kiss-tcp 8001 [--kiss-host 0.0.0.0]] [--nmea /dev/cu.gps | --nmea-file track.nmea] [-v]

The radio gates and decides (the iGate rules are in the firmware, aprs_igate.c); this tool only carries lines:

- radio -> APRS-IS: KISS SetHardware frames tagged 'G' carry finished APRS-IS lines (RF packets with qAR, our own
  beacons with TCPIP*). Sent as they are, with CR LF.
- APRS-IS -> radio: every server line that isn't a comment ('#') goes to the radio as a SetHardware 'G' frame; the
  radio passes on only messages to stations it heard directly (iGate TX on), and drops the rest.
- KISS TCP clients <-> radio: DATA frames both ways (what the radio hears, RX builds; what the client sends goes out
  on RF if its source is the radio's callsign, rate limited by the radio).
- NMEA: $GPRMC / $GPGGA lines from a serial GPS or a file go to the radio as SetHardware 'N' frames (the radio's
  "Computer" position source).

Turn KISS on first: Tools > APRS > KISS on USB, or `rfoundry_debug.py aprs set kiss 1`. The radio must not be in hotspot
mode. The passcode is computed from the callsign when not given (the public APRS-IS hash); without --call the tool
logs in receive-only ("-1"), which APRS-IS takes for reading but not for gating.
"""
import argparse
import ipaddress
import logging
import os
import selectors
import socket
import sys
import threading
import time

FEND, FESC, TFEND, TFESC = 0xC0, 0xDB, 0xDC, 0xDD
CMD_DATA, CMD_SETHW = 0x00, 0x06
TAG_IS, TAG_NMEA = ord("G"), ord("N")
KISS_FRAME_MAX = 380     # the longest frame of a radio: the type byte, the tag and a full APRS-IS line (AX25_TNC2_MAX)
VERSION = "RadioFoundry-aprs_gate 1.0"


def kiss_encode(cmd: int, payload: bytes) -> bytes:
    out = bytearray([FEND, cmd & 0x0F])
    for b in payload:
        if b == FEND:
            out += bytes([FESC, TFEND])
        elif b == FESC:
            out += bytes([FESC, TFESC])
        else:
            out.append(b)
    out.append(FEND)
    return bytes(out)


class KissDecoder:
    """Bytes in, (type byte, payload) frames out. A frame longer than the radio takes is dropped."""

    def __init__(self):
        self.buf = bytearray()
        self.inside = False
        self.esc = False

    def feed(self, data: bytes):
        frames = []
        for b in data:
            if b == FEND:
                if self.inside and self.buf:
                    frames.append((self.buf[0], bytes(self.buf[1:])))
                self.buf = bytearray()
                self.inside = True
                self.esc = False
            elif not self.inside:
                continue
            elif self.esc:
                self.add(FEND if b == TFEND else FESC if b == TFESC else b)
                self.esc = False
            elif b == FESC:
                self.esc = True
            else:
                self.add(b)
        return frames

    def add(self, b: int):
        if len(self.buf) < KISS_FRAME_MAX:
            self.buf.append(b)
        else:
            self.buf = bytearray()
            self.inside = False     # until the next FEND


def passcode(call: str) -> int:
    """The APRS-IS passcode of a callsign (base call, upper case): the published 15-bit hash."""
    base = call.upper().split("-")[0]
    h = 0x73E2
    for i in range(0, len(base), 2):
        h ^= ord(base[i]) << 8
        if i + 1 < len(base):
            h ^= ord(base[i + 1])
    return h & 0x7FFF


def nmea_ok(line: str) -> bool:
    if not line.startswith("$") or "*" not in line:
        return False
    body, _, cs = line[1:].partition("*")
    c = 0
    for ch in body.encode("ascii", "replace"):
        c ^= ch
    try:
        return int(cs[:2], 16) == c
    except ValueError:
        return False


class SerialPipe:
    """A serial port that selectors can wait on everywhere. On Windows, select() takes only sockets, so a thread reads
    the port and passes the bytes through a local socket pair; elsewhere the port itself is the file object."""

    def __init__(self, port: str, baud: int):
        import serial
        self.threaded = os.name == "nt"
        self.ser = serial.Serial(port, baud, timeout=0.05 if self.threaded else 0)
        if not self.threaded:
            self.fileobj = self.ser
            return
        self.fileobj, tx = socket.socketpair()
        self.fileobj.setblocking(False)

        def pump():
            try:
                while True:
                    data = self.ser.read(4096)
                    if data:
                        tx.sendall(data)
            except (OSError, serial.SerialException):
                tx.close()     # the reader sees end of file

        threading.Thread(target=pump, daemon=True).start()

    def read(self, n: int = 4096) -> bytes:
        if not self.threaded:
            return self.ser.read(n)
        try:
            data = self.fileobj.recv(n)
        except BlockingIOError:
            return b""
        if not data:
            sys.exit("serial port closed")
        return data

    def write(self, data: bytes):
        self.ser.write(data)


class Radio:
    """The radio's host port: a USB serial port, or udp:<ip>[:3334] for a radio in USB network mode."""

    def __init__(self, port: str):
        self.udp = port.startswith("udp:")
        if self.udp:
            host, _, p = port[4:].partition(":")
            self.addr = (host, int(p or 3334))
            self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            self.sock.setblocking(False)
            self.fileobj = self.sock
        else:
            try:
                import serial
            except ImportError:
                sys.exit("needs pyserial for a serial port: pip install pyserial")
            self.pipe = SerialPipe(port, 115200)
            try:    # an FTDI cable passes received bytes on after 1 ms, not 16 (Linux only)
                self.pipe.ser.set_low_latency_mode(True)
            except (AttributeError, NotImplementedError, OSError, ValueError):
                pass
            self.fileobj = self.pipe.fileobj

    def read(self) -> bytes:
        if self.udp:
            try:
                data, _ = self.sock.recvfrom(2048)
                return data
            except BlockingIOError:
                return b""
        return self.pipe.read()

    def write(self, data: bytes):
        if self.udp:
            self.sock.sendto(data, self.addr)
        else:
            self.pipe.write(data)

    def keepalive(self):
        # An empty KISS frame keeps the radio's host link in its TNC mode (it ends after 30 s without frames)
        self.write(bytes([FEND, FEND]))


class AprsIs:
    """The APRS-IS connection, in the selector while it is open."""

    def __init__(self, server: str, call: str, code: int, filt: str, sel: selectors.BaseSelector):
        host, _, p = server.partition(":")
        self.target = (host, int(p or 14580))
        self.call, self.code, self.filt = call, code, filt
        self.sel = sel
        self.sock = None
        self.buf = b""
        self.next_try = 0.0

    def connect(self):
        if time.time() < self.next_try:
            return False
        login = f"user {self.call} pass {self.code} vers {VERSION}"
        if self.filt:
            login += f" filter {self.filt}"
        s = None
        try:
            s = socket.create_connection(self.target, timeout=10)
            s.sendall((login + "\r\n").encode("ascii"))
        except OSError as e:
            if s is not None:
                s.close()
            logging.warning("APRS-IS %s:%d: %s, retrying in 30 s", *self.target, e)
            self.next_try = time.time() + 30
            return False
        s.setblocking(False)
        self.sock = s
        self.sel.register(s, selectors.EVENT_READ, "is")
        logging.info("APRS-IS connected to %s:%d as %s", *self.target, self.call)
        return True

    def lines(self):
        try:
            data = self.sock.recv(4096)
        except BlockingIOError:
            return []
        except OSError:
            data = b""
        if not data:
            logging.warning("APRS-IS connection closed")
            self.close()
            return []
        self.buf += data
        *done, self.buf = self.buf.split(b"\n")
        return [d.rstrip(b"\r") for d in done]

    def send(self, line: bytes):
        if self.sock is None:
            return
        try:
            self.sock.sendall(line + b"\r\n")
        except OSError:
            self.close()

    def close(self):
        if self.sock is not None:
            self.sel.unregister(self.sock)
            self.sock.close()
        self.sock = None
        self.next_try = time.time() + 30


def kiss_listener(host: str, port: int) -> socket.socket:
    lst = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        # On Windows SO_REUSEADDR lets another program take the same port
        reuse = socket.SO_EXCLUSIVEADDRUSE if os.name == "nt" else socket.SO_REUSEADDR
        lst.setsockopt(socket.SOL_SOCKET, reuse, 1)
        lst.bind((host, port))
        lst.listen(4)
        lst.setblocking(False)
    except OSError:
        lst.close()
        raise
    return lst


def ipv4_address(text: str) -> str:
    # Checked here because bind() takes "" for every network, as an unset variable in a script gives it
    try:
        return str(ipaddress.IPv4Address(text))
    except ValueError:
        raise argparse.ArgumentTypeError(f"{text!r} is not an IPv4 address") from None


def arg_parser() -> argparse.ArgumentParser:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", default=os.environ.get("RFOUNDRY_PORT"), help="radio serial port, or udp:<radio ip>[:port]")
    ap.add_argument("--call", help="callsign for APRS-IS (the radio's own, with the SSID it uses)")
    ap.add_argument("--passcode", type=int, help="APRS-IS passcode (default: computed from --call)")
    ap.add_argument("--server", default="rotate.aprs2.net:14580")
    ap.add_argument("--filter", default="", help='APRS-IS filter, e.g. "m/50" (messages need none: the server '
                    "sends messages for stations the connection gated)")
    ap.add_argument("--no-is", action="store_true", help="no APRS-IS connection (KISS TCP / NMEA only)")
    ap.add_argument("--kiss-tcp", type=int, default=0, help="listen for KISS TCP clients on this port (e.g. 8001)")
    ap.add_argument("--kiss-host", type=ipv4_address, metavar="ADDRESS",
                    help="this computer's IPv4 address to listen on for KISS TCP clients, 0.0.0.0 for all of them "
                    "(default: 127.0.0.1, programs on this computer only). There is no login: whoever can connect can "
                    "transmit through the radio")
    ap.add_argument("--nmea", help="a serial GPS whose NMEA goes to the radio")
    ap.add_argument("--nmea-file", help="replay an NMEA file to the radio, one sentence per second")
    ap.add_argument("-v", "--verbose", action="store_true")
    return ap


def main(argv=None) -> int:
    ap = arg_parser()
    a = ap.parse_args(argv)
    logging.basicConfig(level=logging.DEBUG if a.verbose else logging.INFO, format="%(asctime)s %(message)s")
    if not a.port:
        ap.error("--port (or $RFOUNDRY_PORT) is required")
    if a.kiss_host and not a.kiss_tcp:
        ap.error("--kiss-host needs --kiss-tcp")

    radio = Radio(a.port)
    sel = selectors.DefaultSelector()
    sel.register(radio.fileobj, selectors.EVENT_READ, "radio")
    dec = KissDecoder()

    ais = None
    if not a.no_is:
        call = (a.call or "NOCALL").upper()     # APRS-IS receive-only login without one
        code = a.passcode if a.passcode is not None else (passcode(call) if a.call else -1)
        ais = AprsIs(a.server, call, code, a.filter, sel)

    clients = {}
    if a.kiss_tcp:
        host = a.kiss_host or "127.0.0.1"
        try:
            lst = kiss_listener(host, a.kiss_tcp)
        except (OSError, OverflowError) as e:
            sys.exit(f"cannot listen on {host}:{a.kiss_tcp}: {e}")
        sel.register(lst, selectors.EVENT_READ, "listen")
        logging.info("KISS TCP on %s:%d", *lst.getsockname())

    def drop_client(c):
        sel.unregister(c)
        del clients[c]
        c.close()

    gps = None
    gps_buf = b""
    if a.nmea:
        gps = SerialPipe(a.nmea, 4800)
        sel.register(gps.fileobj, selectors.EVENT_READ, "gps")
    replay = open(a.nmea_file, "r", errors="replace") if a.nmea_file else None
    next_replay = 0.0
    next_keepalive = 0.0

    def to_radio_nmea(line: str):
        if nmea_ok(line) and line[3:6] in ("RMC", "GGA"):
            radio.write(kiss_encode(CMD_SETHW, bytes([TAG_NMEA]) + line.encode("ascii", "replace")))

    while True:
        if ais is not None and ais.sock is None:
            ais.connect()
        now = time.time()
        if now >= next_keepalive:
            radio.keepalive()
            next_keepalive = now + 10
        if replay is not None and now >= next_replay:
            line = replay.readline()
            if not line:
                replay.seek(0)
            else:
                to_radio_nmea(line.strip())
            next_replay = now + 1.0
        for key, _ in sel.select(timeout=0.2):
            what = key.data
            if what == "radio":
                for typ, payload in dec.feed(radio.read()):
                    if typ & 0x0F == CMD_SETHW and payload[:1] == bytes([TAG_IS]):
                        logging.info("radio -> IS: %s", payload[1:].decode("latin-1"))
                        if ais is not None:
                            ais.send(payload[1:])
                    elif typ & 0x0F == CMD_DATA:
                        logging.debug("radio heard %d bytes", len(payload))
                        frame = kiss_encode(CMD_DATA, payload)
                        for c in list(clients):
                            try:
                                c.sendall(frame)
                            except OSError:
                                drop_client(c)
            elif what == "is":
                if ais.sock is None:
                    continue    # closed by a failed send in this pass
                for line in ais.lines():
                    if not line or line.startswith(b"#"):
                        if line:
                            logging.debug("IS: %s", line.decode("latin-1"))
                        continue
                    radio.write(kiss_encode(CMD_SETHW, bytes([TAG_IS]) + line[:300]))
            elif what == "listen":
                try:
                    c, peer = key.fileobj.accept()
                except OSError:
                    continue    # gone again already
                c.setblocking(False)
                c.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)     # a client that vanished is dropped in time
                clients[c] = KissDecoder()
                sel.register(c, selectors.EVENT_READ, "client")
                logging.info("KISS client %s:%d", *peer)
            elif what == "client":
                c = key.fileobj
                if c not in clients:
                    continue    # dropped by a failed send in this pass
                try:
                    data = c.recv(4096)
                except OSError:
                    data = b""
                if not data:
                    drop_client(c)
                    continue
                for typ, payload in clients[c].feed(data):
                    if typ & 0x0F == CMD_DATA and typ >> 4 == 0:
                        radio.write(kiss_encode(CMD_DATA, payload))
            elif what == "gps":
                gps_buf += gps.read(1024)
                *done, gps_buf = gps_buf.split(b"\n")
                for line in done:
                    to_radio_nmea(line.decode("ascii", "replace").strip())


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(0)
