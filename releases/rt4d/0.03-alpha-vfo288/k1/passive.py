"""Passive RT-4D K1 admission check. Never write a serial byte."""
import argparse
import json
import os
import re
import stat
import subprocess
import time

import serial

MARKER = re.compile(rb"\r\n#K1\r\n|#B([\x20-\x84])")

def classify(data):
    matches = list(MARKER.finditer(data))
    # Opening the port mid-message can leave a prefix or suffix outside the capture.
    # Refuse unfamiliar bytes between complete markers or after a complete line.
    clean = MARKER.sub(b"", data)
    if clean.strip(b"\r\n"):
        return "activity", None
    if not any(match.group(0).startswith(b"\r\n#K1") for match in matches):
        return "radio-unconfirmed", None
    battery = [match.group(1)[0] - 32 for match in matches if match.group(1)]
    if not battery or any(value > 100 for value in battery):
        return "battery-unavailable", None
    charge = min(battery)
    return ("ready" if charge > 20 else "charge-required"), charge

def probe(port):
    if not os.path.exists(port):
        return "adapter-missing", None
    device = os.stat(port)
    if not stat.S_ISCHR(device.st_mode):
        return "invalid-device", None
    paths = [path for path in (port, port.replace("/cu.", "/tty.")) if os.path.exists(path)]
    owners = subprocess.run(["/usr/sbin/lsof", "-t", *paths], capture_output=True)
    if owners.stdout.strip():
        return "port-in-use", None
    if owners.returncode != 1 or owners.stderr:
        return "ownership-unverified", None
    with serial.Serial(port, 115200, timeout=0.2, exclusive=True) as link:
        if os.fstat(link.fileno()).st_rdev != device.st_rdev:
            return "adapter-changed", None
        until = time.monotonic() + 5.0
        chunks = bytearray()
        while time.monotonic() < until:
            chunks.extend(link.read(128))
            if len(chunks) > 1024:
                return "activity", None
        if not os.path.exists(port) or not os.path.samestat(device, os.stat(port)):
            return "adapter-changed", None
    return classify(bytes(chunks))

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True)
    args = parser.parse_args()
    try:
        status, battery = probe(args.port)
    except (OSError, serial.SerialException) as error:
        status, battery = "port-unavailable", None
    print(json.dumps({"status": status, "battery_percent": battery, "port": args.port}))
    return 0 if status == "ready" else 1

if __name__ == "__main__":
    raise SystemExit(main())
