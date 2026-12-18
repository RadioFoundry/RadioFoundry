#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The BT01 mic's debug link: RadioFoundry's tools/rfoundry_debug.py, pointed at the mic (USB ID 1209:0001).

    python bt01_debug.py version              any rfoundry_debug.py command: ping, version, diag, view, log [--follow],
    python bt01_debug.py log --follow         screenshot -o FILE.png, key NAME, ptt --seconds S, chip, peek ADDR[:LEN],
    python bt01_debug.py screenshot -o s.png  dump --addr A --len N -o FILE, reboot, crash [show|clear|test trap|hang],
                                              watchdog [show|test starve], support, bt "AT+VER?"
    python bt01_debug.py trace on|off|at|link|keys   the mic's live trace (into the log: then log --follow)
    python bt01_debug.py screen [upright|left|right|flipped]   turn the screen (or show which way it is)
    python bt01_debug.py live                 trace on and log --follow until Ctrl+C, then trace off

Keys: up down left (CH-) right (CH+) select (MENU) back (EXIT) quick (*) context (#) 0-9 user1-3 (P1-P3) ptt.
Finds rfoundry_debug.py in ..\\..\\RadioFoundry-d578\\tools, or set RFOUNDRY_TOOLS to its folder. Needs pyserial.
"""
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.environ.get("RFOUNDRY_TOOLS") or os.path.normpath(os.path.join(HERE, "..", "..", "RadioFoundry-d578",
                                                                          "tools"))
VID, PID = 0x1209, 0x0001
TRACE_CMD = 0x40            # the mic's own command: the trace's kinds
TRACE_BITS = {"at": 1, "link": 2, "keys": 4}
SCREEN_CMD = 0x41           # the mic's own: which way the screen is turned
SCREEN_WAYS = ["upright", "left", "right", "flipped"]


def find_mic():
    import serial.tools.list_ports
    for p in serial.tools.list_ports.comports():
        if p.vid == VID and p.pid == PID:
            return p.device
    return None


def main(argv):
    if not os.path.exists(os.path.join(TOOLS, "rfoundry_debug.py")):
        raise SystemExit(f"rfoundry_debug.py not found in {TOOLS}: set RFOUNDRY_TOOLS to RadioFoundry's tools folder")
    sys.path.insert(0, TOOLS)
    import rfoundry_debug as rd

    if "--port" not in argv and not os.environ.get("RFOUNDRY_PORT"):
        port = find_mic()
        if not port:
            raise SystemExit("No mic found (USB 1209:0001): on, running the RadioFoundry test firmware (build 5 or "
                             "later), USB cable in? Close bt01_console.py / PuTTY first. Or give --port COMx")
        argv = ["--port", port] + argv
    port = argv[argv.index("--port") + 1] if "--port" in argv else os.environ["RFOUNDRY_PORT"]
    rest = [a for i, a in enumerate(argv) if a != "--port" and (i == 0 or argv[i - 1] != "--port")]

    if rest and rest[0] == "screen":
        with rd.DebugLink(port) as link:
            arg = b""
            if len(rest) > 1:
                if rest[1] not in SCREEN_WAYS:
                    raise SystemExit("screen: one of " + ", ".join(SCREEN_WAYS))
                arg = bytes([SCREEN_WAYS.index(rest[1])])
            way = link.request(SCREEN_CMD, arg)[1][0]
            print("screen: %s" % (SCREEN_WAYS[way] if way < len(SCREEN_WAYS) else way))
            return 0
    if rest and rest[0] in ("trace", "live"):
        with rd.DebugLink(port) as link:
            cur = link.request(TRACE_CMD)[1][0]
            if rest[0] == "live":
                link.request(TRACE_CMD, bytes([7]))
                print("[live trace: AT lines, link frames, keys. Ctrl+C stops]")
                try:
                    while True:
                        dropped, text = link.log()
                        if dropped:
                            print("(lines dropped: the log ring went round)")
                        sys.stdout.write(text)
                        sys.stdout.flush()
                        time.sleep(0.2)
                except KeyboardInterrupt:
                    pass
                finally:
                    link.request(TRACE_CMD, bytes([cur]))
                return 0
            words = rest[1:]
            new = cur
            if words[:1] == ["on"]:
                new = 7
            elif words[:1] == ["off"]:
                new = 0
            for w in words:
                if w in TRACE_BITS:
                    new ^= TRACE_BITS[w]
            if new != cur:
                link.request(TRACE_CMD, bytes([new]))
            names = [n for n, b in TRACE_BITS.items() if new & b]
            print(f"trace: {', '.join(names) if names else 'off'}")
            return 0
    return rd.main(argv)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]) or 0)
