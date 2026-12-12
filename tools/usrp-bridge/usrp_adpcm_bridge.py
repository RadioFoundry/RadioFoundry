#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""USRP bridge between a RadioFoundry radio that speaks IMA ADPCM (USRP type 5, docs/spec/usrp-adpcm.md 5) and a
peer that speaks 16-bit PCM (USRP type 0), such as an AllStarLink 3 node's USRP channel.

Only for serial radios (no USB networking): a radio with USB networking sends PCM itself and needs no bridge. The
radio's host link (115200 baud PPP on its UART) carries ADPCM but not PCM; the LAN between this host and the
node carries PCM easily. The bridge runs on the radio's host:

    radio  --ADPCM-->  this host :32001  --PCM-->  node :<its rx port>
    radio  <--ADPCM--  radio :34001      <--PCM--  this host :<--pcm-listen>

    usrp_adpcm_bridge.py --pcm 127.0.0.1:32001 [--pcm-listen 34001] [--radio 12.47.131.140 | --radio-if ppp7]
                         [--listen 32001]

With the node on the same host as the radio's listener, give the bridge other ports than 32001 / 34001 and point the
node there: rxchannel = USRP/<this host>:<--pcm-listen>:<--pcm port>.

Both directions keep the header's keyup, talkgroup and the other fields, and number their own frames. An AllStarLink
node keys on 320-byte payloads and ignores the keyup flag (docs/spec/usrp-asl3.md), so the radio's keyup 0 frame goes
to the PCM side header only, as the node itself ends a transmission. Toward the
radio the coder carries its state from frame to frame within a transmission and starts from rest at each one; a frame
of silence is coded from rest. Frames of other types pass through unchanged. Python 3.11 (Debian 12, which AllStarLink 3
runs on), no packages.

    usrp_adpcm_bridge.py --self-test     codec against the spec's vectors, then both directions over loopback
"""
import argparse
import math
import select
import socket
import struct
import sys
import time

HEADER = 32
SAMPLES = 160
PCM_LEN = HEADER + 2 * SAMPLES	# 352
ADPCM_STATE = 4
ADPCM_LEN = HEADER + ADPCM_STATE + SAMPLES // 2	# 116
TYPE_PCM, TYPE_ADPCM = 0, 5

STEP = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97,
        107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
        876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
        5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623,
        27086, 29794, 32767]
INDEX = [-1, -1, -1, -1, 2, 4, 6, 8]


class Coder:
    """IMA / DVI ADPCM state: the predictor and the step index, which encoder and decoder keep in step."""

    def __init__(self, predictor=0, index=0):
        self.predictor, self.index = predictor, min(max(index, 0), 88)

    def update(self, code):
        step = STEP[self.index]
        diff = step >> 3
        if code & 4:
            diff += step
        if code & 2:
            diff += step >> 1
        if code & 1:
            diff += step >> 2
        p = self.predictor - diff if code & 8 else self.predictor + diff
        self.predictor = max(-32768, min(32767, p))
        self.index = max(0, min(88, self.index + INDEX[code & 7]))
        return self.predictor

    def code(self, s):
        diff = s - self.predictor
        code = 0
        if diff < 0:
            code, diff = 8, -diff
        step = STEP[self.index]
        for bit in (4, 2, 1):
            if diff >= step:
                code |= bit
                diff -= step
            step >>= 1
        self.update(code)
        return code

    def encode(self, pcm):
        """An even number of samples into half as many bytes, the earlier sample in the low nibble."""
        return bytes(self.code(pcm[i]) | (self.code(pcm[i + 1]) << 4) for i in range(0, len(pcm) - 1, 2))

    def decode(self, data):
        out = []
        for b in data:
            out.append(self.update(b & 15))
            out.append(self.update(b >> 4))
        return out


def header(seq, keyup, typ, rest=(0, 0, 0)):
    """rest: memory, talkgroup, mpxid as received (the reserved word is 0)."""
    memory, talkgroup, mpxid = rest
    return b"USRP" + struct.pack(">7I", seq & 0xFFFFFFFF, memory, 1 if keyup else 0, talkgroup, typ, mpxid, 0)


def parse(d):
    """(seq, keyup, type, (memory, talkgroup, mpxid), payload), or None for a datagram that isn't USRP."""
    if len(d) < HEADER or d[:4] != b"USRP":
        return None
    seq, memory, keyup, talkgroup, typ, mpxid, _ = struct.unpack(">7I", d[4:HEADER])
    return seq, keyup != 0, typ, (memory, talkgroup, mpxid), d[HEADER:]


def adpcm_frame(seq, keyup, pcm, coder, rest=(0, 0, 0)):
    """One type 5 datagram: the coder state the frame starts from, then the codes. pcm None = silence from rest."""
    if pcm is None or not any(pcm):
        coder.predictor, coder.index = 0, 0
        pcm = [0] * SAMPLES
    state = struct.pack("<hBB", coder.predictor, coder.index, 0)
    return header(seq, keyup, TYPE_ADPCM, rest) + state + coder.encode(pcm)


def adpcm_samples(payload):
    predictor, index = struct.unpack_from("<hB", payload, 0)
    return Coder(predictor, index).decode(payload[ADPCM_STATE:ADPCM_STATE + SAMPLES // 2])


def if_peer(ifname):
    """The peer address of a point-to-point interface (the radio's end of PPP), None while it is down. Linux only:
    fcntl is imported here, so tools/usrp_client.py, which imports this module for the codec, still runs on Windows"""
    try:
        import fcntl
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            ifr = fcntl.ioctl(s.fileno(), 0x8917, struct.pack("16s24x", ifname.encode()))	# SIOCGIFDSTADDR
        return socket.inet_ntoa(ifr[20:24])
    except (OSError, ImportError):
        return None


class Bridge:
    def __init__(self, radio_sock, pcm_sock, pcm_addr, radio_addr=None, radio_port=34001, log=print, radio_if=None):
        self.rs, self.ps = radio_sock, pcm_sock
        self.pcm_addr = pcm_addr
        self.radio_addr = radio_addr	# None: learned from the radio's frames, or radio_if's peer
        self.radio_fixed = radio_addr is not None	# --radio: frames from anyone else are dropped
        self.radio_if = radio_if
        self.radio_port = radio_port
        self.log = log
        self.to_pcm_seq = 0
        self.to_radio_seq = 0
        self.coder = Coder()
        self.key_from_radio = None
        self.key_from_pcm = None
        self.stats = {"from_radio": 0, "to_pcm": 0, "from_pcm": 0, "to_radio": 0, "bad": 0, "send_err": 0}

    def radio_in(self, d, addr):
        f = parse(d)
        if f is None or (self.radio_fixed and addr[0] != self.radio_addr[0]):
            self.stats["bad"] += 1	# not USRP, or not the radio given: it must not key the node
            return
        self.stats["from_radio"] += 1
        if self.radio_addr is None or self.radio_addr[0] != addr[0]:
            self.radio_addr = (addr[0], self.radio_port)
            self.log(f"radio at {addr[0]}, sending to port {self.radio_port}")
        _, keyup, typ, rest, payload = f
        if keyup != self.key_from_radio:
            self.log(f"radio keyup {int(keyup)} (type {typ})")
            self.key_from_radio = keyup
        if typ == TYPE_ADPCM and len(d) == ADPCM_LEN and keyup:
            out = header(self.to_pcm_seq, keyup, TYPE_PCM, rest) + struct.pack(f"<{SAMPLES}h", *adpcm_samples(payload))
        elif typ == TYPE_ADPCM and len(d) in (HEADER, ADPCM_LEN):
            # The end of a transmission, header only: an AllStarLink node ignores keyup and keys on any 320-byte
            # payload, so the radio's last frame of silence would only hold it keyed 20 ms longer
            out = header(self.to_pcm_seq, keyup, TYPE_PCM, rest)
        elif typ == TYPE_ADPCM:
            self.stats["bad"] += 1
            return
        else:
            out = header(self.to_pcm_seq, keyup, typ, rest) + payload	# PCM and the rest pass through
        if not self.send(self.ps, out, self.pcm_addr):
            return
        self.to_pcm_seq += 1
        self.stats["to_pcm"] += 1

    def pcm_in(self, d, addr):
        f = parse(d)
        if f is None:
            self.stats["bad"] += 1
            return
        self.stats["from_pcm"] += 1
        _, keyup, typ, rest, payload = f
        if keyup != self.key_from_pcm:
            self.log(f"peer keyup {int(keyup)} (type {typ})")
            if keyup:
                self.coder = Coder()	# a transmission starts from rest
            self.key_from_pcm = keyup
        if self.radio_addr is None and self.radio_if is not None:
            ip = if_peer(self.radio_if)	# the radio sends only while it receives: don't wait to hear it
            if ip is not None:
                self.radio_addr = (ip, self.radio_port)
                self.log(f"radio at {ip} ({self.radio_if}), sending to port {self.radio_port}")
        if self.radio_addr is None:
            return	# nowhere to send until the radio has been heard
        if typ == TYPE_PCM and len(d) == PCM_LEN:
            pcm = list(struct.unpack(f"<{SAMPLES}h", payload))
            out = adpcm_frame(self.to_radio_seq, keyup, pcm, self.coder, rest)
        elif typ == TYPE_PCM and len(d) == HEADER:
            out = header(self.to_radio_seq, keyup, TYPE_ADPCM, rest)
        elif typ == TYPE_PCM:
            self.stats["bad"] += 1
            return
        else:
            out = header(self.to_radio_seq, keyup, typ, rest) + payload
        if not keyup:
            self.coder = Coder()
        if not self.send(self.rs, out, self.radio_addr):
            return
        self.to_radio_seq += 1
        self.stats["to_radio"] += 1

    def send(self, sock, data, addr):
        """False when the send failed (the PPP link down, its route gone): counted, not fatal"""
        try:
            sock.sendto(data, addr)
            return True
        except OSError as e:
            self.stats["send_err"] += 1
            if self.stats["send_err"] == 1:
                self.log(f"send to {addr[0]}:{addr[1]}: {e}")
            return False

    def poll(self, timeout):
        r, _, _ = select.select([self.rs, self.ps], [], [], timeout)
        for s in r:
            d, addr = s.recvfrom(2048)
            (self.radio_in if s is self.rs else self.pcm_in)(d, addr)


def hostport(s, port=None):
    host, _, p = s.rpartition(":")
    if not host:
        if port is None:
            raise argparse.ArgumentTypeError(f"{s}: host:port")
        return s, port
    return host, int(p)


def self_test():
    # The spec's vector (docs/spec/usrp-adpcm.md 5): a 1 kHz sine, amplitude 8000, phase 0.3 rad, coded from rest
    pcm = [int(round(8000 * math.sin(2 * math.pi * 1000 * n / 8000 + 0.3))) for n in range(2 * SAMPLES)]
    assert pcm[:4] == [2364, 7076, 7643, 3732], pcm[:4]
    c = Coder()
    f1 = adpcm_frame(0, True, pcm[:SAMPLES], c)
    f2 = adpcm_frame(1, True, pcm[SAMPLES:], c)
    assert len(f1) == ADPCM_LEN and f1[HEADER:HEADER + 4] == bytes(4), f1[HEADER:HEADER + 4].hex()
    assert f1[36:44].hex() == "7777ffcf77a0ab28", f1[36:44].hex()
    assert (c.predictor, c.index) == (-3996, 68), (c.predictor, c.index)
    assert f2[HEADER:HEADER + 4].hex() == "e1f14200" and f2[36:44].hex() == "35b0ad2825a0bc38", f2[32:44].hex()
    assert adpcm_samples(f1[HEADER:])[-1] == -3615
    # A frame decodes on its own: frame 2 alone equals frame 2 after frame 1
    seq = Coder()
    seq.decode(f1[36:])
    assert adpcm_samples(f2[HEADER:]) == seq.decode(f2[36:])
    # Silence is coded from rest and decodes to zeros
    z = adpcm_frame(2, False, None, c)
    assert z[HEADER:HEADER + 4] == bytes(4) and adpcm_samples(z[HEADER:]) == [0] * SAMPLES

    # Both directions over loopback: a fake radio and a fake PCM peer
    def udp():
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.bind(("127.0.0.1", 0))
        s.settimeout(1.0)
        return s
    radio, peer, b_radio, b_pcm = udp(), udp(), udp(), udp()
    logs = []
    b = Bridge(b_radio, b_pcm, peer.getsockname(), radio_port=radio.getsockname()[1], log=logs.append)
    # radio -> peer: two ADPCM frames and the keyup 0 end, as PCM with the header fields kept
    c = Coder()
    for i, f in enumerate((adpcm_frame(7, True, pcm[:SAMPLES], c, (0, 313987, 0)),
                           adpcm_frame(8, True, pcm[SAMPLES:], c, (0, 313987, 0)),
                           adpcm_frame(9, False, None, c, (0, 313987, 0)))):
        radio.sendto(f, b_radio.getsockname())
        b.poll(1.0)
    got = [parse(peer.recvfrom(2048)[0]) for _ in range(3)]
    assert [g[0] for g in got] == [0, 1, 2] and [g[1] for g in got] == [True, True, False]
    assert all(g[2] == TYPE_PCM and g[3][1] == 313987 for g in got)
    assert [len(g[4]) for g in got] == [2 * SAMPLES, 2 * SAMPLES, 0]	# the keyup 0 end header only
    back = list(struct.unpack(f"<{SAMPLES}h", got[1][4]))
    err = sum((x - y) ** 2 for x, y in zip(back, pcm[SAMPLES:]))
    sig = sum(x * x for x in pcm[SAMPLES:])
    assert 10 * math.log10(sig / err) > 20, "decoded audio too far from the input"
    # peer -> radio: PCM frames come back as ADPCM to the address the radio was heard from
    for i, chunk in enumerate((pcm[:SAMPLES], pcm[SAMPLES:])):
        peer.sendto(header(100 + i, True, TYPE_PCM) + struct.pack(f"<{SAMPLES}h", *chunk), b_pcm.getsockname())
        b.poll(1.0)
    peer.sendto(header(102, False, TYPE_PCM), b_pcm.getsockname())	# a header-only end
    b.poll(1.0)
    out = [radio.recvfrom(2048)[0] for _ in range(3)]
    assert [len(o) for o in out] == [ADPCM_LEN, ADPCM_LEN, HEADER], [len(o) for o in out]
    assert out[0] == adpcm_frame(0, True, pcm[:SAMPLES], Coder())	# from rest at keyup, byte for byte the spec's
    assert out[1][HEADER:HEADER + 4].hex() == "e1f14200" and out[1][36:44].hex() == "35b0ad2825a0bc38"
    assert parse(out[2])[1:3] == (False, TYPE_ADPCM)
    # A new transmission starts from rest again
    peer.sendto(header(103, True, TYPE_PCM) + struct.pack(f"<{SAMPLES}h", *pcm[SAMPLES:]), b_pcm.getsockname())
    b.poll(1.0)
    assert radio.recvfrom(2048)[0][HEADER:HEADER + 4] == bytes(4)
    # With --radio, a frame from any other address keys nothing; a failed send is counted, not fatal
    b = Bridge(b_radio, b_pcm, peer.getsockname(), ("127.0.0.2", radio.getsockname()[1]), log=logs.append)
    radio.sendto(adpcm_frame(0, True, pcm[:SAMPLES], Coder()), b_radio.getsockname())
    b.poll(1.0)
    assert b.stats["bad"] == 1 and b.stats["to_pcm"] == 0, b.stats
    assert not b.send(b_pcm, b"x", ("127.0.0.1", 0)) and b.stats["send_err"] == 1, b.stats
    assert if_peer("rfoundry-none0") is None
    for s in (radio, peer, b_radio, b_pcm):
        s.close()
    print("usrp_adpcm_bridge: self-test passed")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--pcm", type=hostport, help="host:port the PCM peer listens on (the node's rx port)")
    ap.add_argument("--pcm-listen", type=int, default=34001, help="port the PCM peer sends to (default 34001)")
    ap.add_argument("--listen", type=int, default=32001, help="port the radio sends to (default 32001)")
    ap.add_argument("--radio", help="the radio's address; frames from any other are dropped (default: learned from its "
                    "frames, or --radio-if)")
    ap.add_argument("--radio-if", help="the PPP interface to the radio (ppp7 for rfoundry_ppp.sh): its peer address "
                    "is the radio's until the radio is heard")
    ap.add_argument("--radio-port", type=int, default=34001, help="the radio's USRP port (default 34001)")
    ap.add_argument("--stats", type=float, default=0, help="print counters every this many seconds")
    a = ap.parse_args()
    if a.self_test:
        self_test()
        return
    if a.pcm is None:
        ap.error("--pcm host:port is needed")
    rs = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    rs.bind(("0.0.0.0", a.listen))
    ps = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    ps.bind(("0.0.0.0", a.pcm_listen))
    log = lambda m: print(time.strftime("%H:%M:%S"), m, flush=True)	# noqa: E731
    b = Bridge(rs, ps, a.pcm, (a.radio, a.radio_port) if a.radio else None, a.radio_port, log, a.radio_if)
    log(f"radio side :{a.listen}, PCM side :{a.pcm_listen} -> {a.pcm[0]}:{a.pcm[1]}")
    last = time.monotonic()
    try:
        while True:
            b.poll(0.5)
            if a.stats and time.monotonic() - last >= a.stats:
                last = time.monotonic()
                log(" ".join(f"{k}={v}" for k, v in b.stats.items()))
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    sys.exit(main())
