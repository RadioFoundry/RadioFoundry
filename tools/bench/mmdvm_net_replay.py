#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""
mmdvm_net_replay: record a network call a mode's gateway hands to MMDVMHost on the same host, and play it back into
MMDVMHost later, so a hotspot transmits the same call over RF on demand (a repeatable signal for a radio's receive
test). The packets are kept as they were sent, never parsed: the tool only knows the two UDP ports.

Runs on the hotspot (Python 3.7+, stdlib only); record needs root (a raw socket on the loopback interface), play
stops the gateway's service while it sends from the gateway's port, and starts it again.

    sudo python3 mmdvm_net_replay.py record OUT.jsonl [--gw-port 42020] [--host-port 32010] [--calls 1]
                                     [--minutes 120] [--min-packets 20]
    sudo python3 mmdvm_net_replay.py play IN.jsonl [--call 1] [--repeat 1] [--gap 3] [--service p25gateway]
                                     [--gw-port 42020] [--host-port 32010]
    python3 mmdvm_net_replay.py list IN.jsonl

The defaults are Pi-Star's P25 ports (/etc/p25gateway RptPort and LocalPort, /etc/mmdvmhost [P25 Network]). A call is
a run of packets with less than --split seconds between them; record stops once --calls of at least --min-packets
packets have ended. Recordings carry other stations' voice: keep them out of any repository.
"""
import argparse
import json
import socket
import struct
import subprocess
import sys
import time

ETH_P_IP = 0x0800
PACKET_OUTGOING = 4
LOOPBACK_HDR = 14	# Linux gives the loopback interface an Ethernet-style header


def udp_payload(frame):
    """(src port, dst port, payload) of an IPv4 UDP frame from the loopback interface, else None"""
    if len(frame) < LOOPBACK_HDR + 20 or struct.unpack_from("!H", frame, 12)[0] != ETH_P_IP:
        return None
    ip = frame[LOOPBACK_HDR:]
    ihl = (ip[0] & 0x0F) * 4
    if ip[0] >> 4 != 4 or ip[9] != 17 or len(ip) < ihl + 8:
        return None
    sport, dport, ulen = struct.unpack_from("!HHH", ip, ihl)
    return sport, dport, ip[ihl + 8:ihl + ulen]


def cmd_record(a):
    s = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(ETH_P_IP))
    s.bind(("lo", 0))
    s.settimeout(0.5)
    end = time.monotonic() + a.minutes * 60
    t0 = None
    kept, cur, last = [], [], None
    print(f"recording {a.gw_port} -> {a.host_port} on lo for up to {a.minutes} min", flush=True)
    while time.monotonic() < end and len(kept) < a.calls:
        now = time.monotonic()
        if cur and now - last > a.split:
            if len(cur) >= a.min_packets:
                kept.append(cur)
                print(f"call {len(kept)}: {len(cur)} packets, {cur[-1]['t'] - cur[0]['t']:.1f} s", flush=True)
            cur = []
        try:
            frame, addr = s.recvfrom(65535)
        except socket.timeout:
            continue
        if addr[2] == PACKET_OUTGOING:	# each loopback packet is seen leaving and arriving: keep one
            continue
        u = udp_payload(frame)
        if u is None or u[0] != a.gw_port or u[1] != a.host_port:
            continue
        now = time.monotonic()
        if t0 is None:
            t0 = now
        cur.append({"t": round(now - t0, 4), "d": u[2].hex()})
        last = now
    with open(a.out, "w") as f:
        for i, call in enumerate(kept):
            for p in call:
                f.write(json.dumps({"call": i + 1, "t": round(p["t"] - call[0]["t"], 4), "d": p["d"]}) + "\n")
    print(f"{len(kept)} call(s) -> {a.out}")
    return 0 if kept else 1


def load(path):
    calls = {}
    with open(path) as f:
        for line in f:
            p = json.loads(line)
            calls.setdefault(p["call"], []).append(p)
    return calls


def cmd_list(a):
    for n, call in sorted(load(a.inp).items()):
        print(f"call {n}: {len(call)} packets, {call[-1]['t']:.1f} s")
    return 0


def service(op, name):
    subprocess.run(["systemctl", op, name], check=True)


def cmd_play(a):
    calls = load(a.inp)
    if a.call not in calls:
        print(f"no call {a.call} in {a.inp}", file=sys.stderr)
        return 2
    call = calls[a.call]
    if a.service:
        service("stop", a.service)
        time.sleep(1.0)
    try:
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.bind(("127.0.0.1", a.gw_port))	# MMDVMHost takes the gateway's packets from the gateway's port
        dest = ("127.0.0.1", a.host_port)
        for r in range(a.repeat):
            start = time.monotonic()
            print(f"{time.strftime('%H:%M:%S', time.gmtime())} UTC play {r + 1}/{a.repeat}: "
                  f"{len(call)} packets, {call[-1]['t']:.1f} s", flush=True)
            for p in call:
                wait = start + p["t"] - time.monotonic()
                if wait > 0:
                    time.sleep(wait)
                s.sendto(bytes.fromhex(p["d"]), dest)
            if r + 1 < a.repeat:
                time.sleep(a.gap)
        s.close()
    finally:
        if a.service:
            service("start", a.service)
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("record", "play"):
        p = sub.add_parser(name)
        p.add_argument("--gw-port", type=int, default=42020, help="the gateway's port toward MMDVMHost")
        p.add_argument("--host-port", type=int, default=32010, help="MMDVMHost's network port")
    r = sub.choices["record"]
    r.add_argument("out")
    r.add_argument("--calls", type=int, default=1)
    r.add_argument("--minutes", type=float, default=120)
    r.add_argument("--min-packets", type=int, default=20)
    r.add_argument("--split", type=float, default=2.0, help="seconds of silence that end a call")
    p = sub.choices["play"]
    p.add_argument("inp")
    p.add_argument("--call", type=int, default=1)
    p.add_argument("--repeat", type=int, default=1)
    p.add_argument("--gap", type=float, default=3.0, help="seconds between repeats")
    p.add_argument("--service", default="p25gateway", help="the gateway's service, stopped while playing ('' keeps it)")
    lp = sub.add_parser("list")
    lp.add_argument("inp")
    a = ap.parse_args(argv)
    return {"record": cmd_record, "play": cmd_play, "list": cmd_list}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
