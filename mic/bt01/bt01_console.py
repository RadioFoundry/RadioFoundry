#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Open the BT01 mic's debug console (RadioFoundry test firmware, build 4 or later) over its USB cable.

    python bt01_console.py               finds the mic by its USB ID (1209:0001) and opens the console
    python bt01_console.py COM7          or name the port
    python bt01_console.py --report      prints ver, status, fault and the boot log, then exits (paste that back)

Type commands and press Enter ("help" lists them). Ctrl+C quits. Everything shown is also saved to
dump/console_<date>_<time>.txt next to this script. If the mic restarts, the console reconnects by itself.
Needs pyserial (pip install pyserial). PuTTY works too: Serial, the mic's COM port, any speed.
"""
import os
import sys
import threading
import time

import serial
import serial.tools.list_ports

VID, PID = 0x1209, 0x0001
HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "dump")


def find_port():
    for p in serial.tools.list_ports.comports():
        if p.vid == VID and p.pid == PID:
            return p.device
    return None


class Log:
    def __init__(self):
        os.makedirs(OUT, exist_ok=True)
        self.path = os.path.join(OUT, f"console_{time.strftime('%Y%m%d_%H%M%S')}.txt")
        self.f = open(self.path, "a", encoding="utf-8", newline="")

    def write(self, text):
        sys.stdout.write(text)
        sys.stdout.flush()
        self.f.write(text.replace("\r\n", "\n").replace("\r", ""))
        self.f.flush()


def open_port(name, quiet=False):
    """The named port, or wait for the mic to appear."""
    said = False
    while True:
        port = name or find_port()
        if port:
            try:
                s = serial.Serial(port, 115200, timeout=0.1)
                s.write(b"\r")          # the mic talks once someone types: its greeting and boot log follow
                return s
            except serial.SerialException as e:
                if not said:
                    print(f"[{port} busy: {e}. Close other consoles (PuTTY, dump_bootloader.py)]")
        if not said and not quiet:
            print("[waiting for the mic: on, running the test firmware, USB cable in]")
        said = True
        time.sleep(0.5)


def report(name):
    log = Log()
    s = open_port(name)
    time.sleep(1.0)                     # the greeting and boot log come after the first CR
    for cmd in ("ver", "status", "fault"):
        s.write(cmd.encode() + b"\r")
        time.sleep(0.4)
    t0 = time.time()
    while time.time() - t0 < 1.0:
        b = s.read(4096)
        if b:
            log.write(b.decode("utf-8", "replace"))
            t0 = time.time()
    s.close()
    print(f"\n[saved in {log.path}]")


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    name = args[0] if args else None
    if "--report" in sys.argv:
        report(name)
        return
    log = Log()
    state = {"s": open_port(name), "quit": False}
    print(f"[console on {state['s'].port}; type help, Ctrl+C quits; saving to {log.path}]")

    def reader():
        while not state["quit"]:
            s = state["s"]
            try:
                b = s.read(4096)
                if b:
                    log.write(b.decode("utf-8", "replace"))
            except (serial.SerialException, OSError):
                log.write("\n[mic gone: restarted, turned off or unplugged; waiting for it]\n")
                try:
                    s.close()
                except Exception:
                    pass
                time.sleep(1.0)
                state["s"] = open_port(name, quiet=True)
                log.write(f"[reconnected on {state['s'].port}]\n")

    threading.Thread(target=reader, daemon=True).start()
    try:
        while True:
            line = input()
            log.f.write(line + "\n")
            try:
                state["s"].write(line.encode("utf-8", "replace") + b"\r")
            except (serial.SerialException, OSError):
                print("[not connected right now: try again in a moment]")
    except (KeyboardInterrupt, EOFError):
        pass
    state["quit"] = True
    print(f"\n[closed; the session is saved in {log.path}]")


if __name__ == "__main__":
    main()
