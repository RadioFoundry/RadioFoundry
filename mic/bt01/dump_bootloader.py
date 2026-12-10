#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Save the BT01 mic's factory startup program (bootloader) from the RadioFoundry test firmware, over the mic's USB.

The mic must be running the RadioFoundry test firmware, build 4 or later (on its screen: "USB connected: ready to
dump"). Close any console (bt01_console.py, PuTTY) on the mic's port first. Then:

    python dump_bootloader.py            (finds the mic by its USB ID, 1209:0001)
    python dump_bootloader.py COM7       (or name the port)

Writes into dump/ next to this script:
    bt01_bootloader.bin      the 16 KB at 0x08000000-0x08003FFF
    bt01_bootloader.sha256   its SHA-256 (sha256sum format)
    bt01_usd.bin             the 48-byte user system data at 0x1FFFF800 (readout protection byte first)
    bt01_info.txt            chip ID, flash size, unique ID, readout protection, CRCs, SHA-256
An existing bt01_bootloader.bin is never overwritten: a second, different dump is saved beside it with the time in
its name, and the script says that they differ. Needs pyserial (pip install pyserial).
"""
import hashlib
import os
import struct
import sys
import time
import zlib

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


def read_exact(s, n):
    b = b""
    t0 = time.time()
    while len(b) < n:
        c = s.read(n - len(b))
        if c:
            b += c
            t0 = time.time()
        elif time.time() - t0 > 5:
            raise SystemExit(f"Timed out: got {len(b)} of {n} bytes. Unplug the mic's USB, plug it back in and retry.")
    return b


def find_magic(s, magic=b"BT01DUMP", limit=8192):
    """Skip the console's text (echo, log) up to the stream's first bytes."""
    buf = b""
    t0 = time.time()
    while True:
        c = s.read(1)
        if c:
            buf = (buf + c)[-len(magic):]
            limit -= 1
            if buf == magic:
                return magic
            if limit <= 0:
                raise SystemExit("No dump came back: is the mic on build 4 or later? (build 1-3 used a different start)")
        elif time.time() - t0 > 8:
            raise SystemExit("Timed out waiting for the dump. Unplug the mic's USB, plug it back in and retry.")


def save_new(name, data):
    """Write data as name, unless a file of that name already holds different bytes: then beside it, timestamped."""
    path = os.path.join(OUT, name)
    if os.path.exists(path):
        with open(path, "rb") as f:
            old = f.read()
        if old == data:
            return path, "same as the copy already saved"
        root, ext = os.path.splitext(name)
        path = os.path.join(OUT, f"{root}_{time.strftime('%Y%m%d_%H%M%S')}{ext}")
        note = f"DIFFERENT from the saved {name}: kept both"
    else:
        note = "new"
    with open(path, "wb") as f:
        f.write(data)
    return path, note


def main():
    port = sys.argv[1] if len(sys.argv) > 1 else find_port()
    if not port:
        raise SystemExit("No mic found (USB ID 1209:0001). Is it on, running the RadioFoundry test firmware, with the "
                         "USB cable in? Or name the port: python dump_bootloader.py COM7")
    print(f"Mic on {port}")
    with serial.Serial(port, 115200, timeout=1) as s:
        time.sleep(0.5)                 # the console's greeting and boot log
        s.reset_input_buffer()
        s.write(b"\r")
        time.sleep(0.3)
        s.reset_input_buffer()
        s.write(b"dump\r")
        head = find_magic(s) + read_exact(s, 8)
        magic, fmt, nsec = head[:8], *struct.unpack("<II", head[8:])
        if magic != b"BT01DUMP" or fmt != 1 or not 1 <= nsec <= 16:
            raise SystemExit(f"Not a dump from the mic: {head!r}")
        sections, total, ok = {}, 16, True
        for _ in range(nsec):
            tag, addr, ln = struct.unpack("<4sII", read_exact(s, 12))
            if ln > 0x10000:
                raise SystemExit(f"Bad section length {ln}")
            data = read_exact(s, ln)
            crc = struct.unpack("<I", read_exact(s, 4))[0]
            good = zlib.crc32(data) & 0xFFFFFFFF == crc
            ok &= good
            tag = tag.decode("ascii", "replace").strip()
            sections[tag] = (addr, data, crc)
            print(f"  {tag:4} 0x{addr:08X} {ln:6} bytes  CRC {crc:08X} {'ok' if good else 'MISMATCH'}")
            total += 12 + ln + 4
        end, count = struct.unpack("<4sI", read_exact(s, 8))
        if end != b"END!" or count != total:
            raise SystemExit(f"Stream end wrong: {end!r} {count} (expected {total})")
        if not ok or "BOOT" not in sections:
            raise SystemExit("CRC mismatch: nothing saved. Retry.")

        os.makedirs(OUT, exist_ok=True)
        boot = sections["BOOT"][1]
        sha = hashlib.sha256(boot).hexdigest()
        bpath, note = save_new("bt01_bootloader.bin", boot)
        bname = os.path.basename(bpath)
        with open(os.path.splitext(bpath)[0] + ".sha256", "w", newline="\n") as f:
            f.write(f"{sha}  {bname}\n")
        info = [f"BT01 mic dump, {time.strftime('%Y-%m-%d %H:%M:%S %z')}", f"bootloader file: {bname} ({note})",
                f"bootloader 0x08000000-0x08003FFF: {len(boot)} bytes, CRC-32 {sections['BOOT'][2]:08X}, SHA-256 {sha}"]
        blank = all(b == 0xFF for b in boot)
        if blank:
            info.append("WARNING: the bootloader area reads all 0xFF")
        if "USD" in sections:
            usd = sections["USD"][1]
            upath, _ = save_new("bt01_usd.bin", usd)
            fap, nfap = usd[0], usd[1]
            if fap == 0xA5 and nfap == 0x5A:
                state = "off (FAP 0xA5 / 0x5A: flash readable over SWD)"
            else:
                state = f"ON or unusual (FAP 0x{fap:02X} / 0x{nfap:02X}; 0xA5 / 0x5A means off)"
            info.append(f"readout protection: {state}")
            info.append(f"user system data ({os.path.basename(upath)}): {usd.hex(' ')}")
        if "UID" in sections:
            info.append(f"unique ID: {sections['UID'][1].hex().upper()}")
        if "FSIZ" in sections:
            info.append(f"flash size: {struct.unpack('<H', sections['FSIZ'][1][:2])[0]} KB")
        if "IDCD" in sections:
            info.append(f"debug ID code: 0x{struct.unpack('<I', sections['IDCD'][1])[0]:08X}")
        with open(os.path.join(OUT, "bt01_info.txt"), "a", newline="\n") as f:
            f.write("\n".join(info) + "\n\n")
        print("\n".join(info))
        # Tell the mic what was saved: it shows "Bootloader saved" when the CRC matches its own
        time.sleep(0.2)
        s.reset_input_buffer()
        s.write(f"ack {zlib.crc32(boot) & 0xFFFFFFFF:08X}\r".encode())
        s.flush()
        time.sleep(0.5)
        reply = s.read(s.in_waiting or 1).decode("ascii", "replace")
        for ln in reply.splitlines():
            if "Bootloader" in ln or "CRC" in ln:
                print(f"Mic says: {ln.strip()}")
    print(f"Saved in {OUT}")


if __name__ == "__main__":
    main()
