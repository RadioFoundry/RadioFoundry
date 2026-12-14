#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Write a build to the BT01 mic. Only 0x08004000 and up is ever written: the mic's 16 KB startup program is never
touched.

    python flash_mic.py                            write the newest out\\BT01_RF_alphaNN.CDD
    python flash_mic.py out\\BT01_RF_alpha14.CDD    write that build
    python flash_mic.py --probe                    ask a mic in update mode its model, write nothing
    python flash_mic.py --keys [FILE]              write through update mode even if the mic is running
    python flash_mic.py --restore STOCK.CDD        stock firmware back (its .CDI and .spi beside it; update mode)

Two ways in, picked by itself:
- The mic running this firmware (Alpha 14 or later, USB 1209:0001): over USB as it is, no keys to hold. The mic
  checks the build in its spare flash (length, CRC-32, vector table), then copies it into place and restarts
  (selfupd.c).
- The mic in update mode (mic off, hold PTT + PF3, then power; USB 2E3C:5740): AnyTone's update protocol, with
  RadioFoundry's tools/rfoundry/rfoundry/anytone.py (the same protocol the radios use).
"""
import binascii
import glob
import os
import re
import struct
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.environ.get("RFOUNDRY_TOOLS") or os.path.normpath(os.path.join(HERE, "..", "..", "RadioFoundry-d578",
                                                                          "tools"))
sys.path.insert(0, os.path.join(TOOLS, "rfoundry"))
from rfoundry import anytone as at  # noqa: E402

BASE = 0x08004000
END = 0x08100000
MODEL = "BT-MIC"
VID, PID = 0x2E3C, 0x5740           # the mic in update mode
RUN_VID, RUN_PID = 0x1209, 0x0001   # the mic running this firmware
UPDATE_CMD = 0x42                   # the mic's own debug link command (dlink.c, selfupd.c)
CHUNK = 56                          # image bytes a frame (the debug link takes 64-byte requests)
SU_TEXT = {1: "size refused", 2: "flash erase/write failed", 3: "out of order", 4: "CRC mismatch",
           5: "not an image for 0x08004000"}


def find_port():
    from serial.tools import list_ports
    for p in list_ports.comports():
        if p.vid == VID and p.pid == PID:
            return p.device
    raise SystemExit("No mic in update mode (USB 2E3C:5740) and none running Alpha 14+: mic off, hold PTT + PF3, "
                     "then power, until the red light blinks; USB cable in")


def running_port():
    from serial.tools import list_ports
    for p in list_ports.comports():
        if p.vid == RUN_VID and p.pid == RUN_PID:
            return p.device
    return None


def newest():
    files = glob.glob(os.path.join(HERE, "out", "BT01_RF_alpha*.CDD"))
    if not files:
        raise SystemExit("no out\\BT01_RF_alphaNN.CDD: build first")
    return max(files, key=lambda f: int(re.search(r"_alpha(\d+)\.CDD$", f).group(1)))


def usb_update(port, data, what):
    """Over the running firmware's debug link: begin (erases the spare area), data, check, install"""
    sys.path.insert(0, TOOLS)
    import rfoundry_debug as rd
    data = data + b"\xff" * (-len(data) % 4)
    crc = binascii.crc32(data) & 0xFFFFFFFF

    def step(link, payload, timeout=2.0):
        r = link.request(UPDATE_CMD, payload, timeout=timeout)[1]
        if r[0] != 0:
            raise SystemExit("flash_mic: the mic said %s: nothing installed, the running build stays"
                             % SU_TEXT.get(r[0], r[0]))
        return struct.unpack_from("<I", r, 1)[0]

    with rd.DebugLink(port) as link:
        print("mic      %s: running %s" % (port, link.version().get("build", "?")))
        print("writing  %s: %d bytes over USB (CRC-32 %08X)" % (what, len(data), crc))
        t = time.time()
        try:
            step(link, struct.pack("<BII", 0, len(data), crc), timeout=15.0)
        except rd.DebugLinkError as e:
            if e.status in (1, rd.ST_BAD_ARG):
                raise SystemExit("flash_mic: this mic's build has no USB update (older than Alpha 14): use update mode "
                                 "once (PTT + PF3 + power), then this again")
            raise
        for off in range(0, len(data), CHUNK):
            step(link, struct.pack("<BI", 1, off) + data[off:off + CHUNK])
            if off % (CHUNK * 64) == 0:
                sys.stdout.write("\r  %3d %%" % (off * 100 // len(data)))
                sys.stdout.flush()
        sys.stdout.write("\r  100 %\n")
        step(link, bytes([2]), timeout=10.0)
        print("checked  by the mic: length and CRC-32 match, vector table fine")
        step(link, struct.pack("<BI", 3, link.chip()["token"]))
    print("install  sent after %.1f s: the mic shows \"Installing update\" and restarts" % (time.time() - t))
    for _ in range(50):
        time.sleep(0.2)
        if running_port() is None:
            break
    for _ in range(100):
        time.sleep(0.2)
        p = running_port()
        if p:
            time.sleep(1.0)
            with rd.DebugLink(p) as link:
                print("done     the mic is back: %s" % link.version().get("build", "?"))
            return 0
    print("note     the mic hasn't come back on USB within 20 s: look at its screen. Update mode (PTT + PF3 + power) "
          "always works")
    return 1


def main(argv):
    probe = "--probe" in argv
    restore = argv[argv.index("--restore") + 1] if "--restore" in argv else None
    args = [a for a in argv if not a.startswith("--") and a != restore]
    if restore:
        addr, data, models = at.read_stock(restore)
        what = "stock %s" % os.path.basename(restore)
    elif not probe:
        path = args[0] if args else newest()
        addr, data, models = BASE, open(path, "rb").read(), None
        what = os.path.basename(path)
    if not probe:
        if addr != BASE or addr + len(data) > END:
            raise SystemExit("refused: 0x%08X + %d bytes is not inside 0x%08X-0x%08X" % (addr, len(data), BASE, END))
        if models is not None and MODEL not in models:
            raise SystemExit("refused: that stock file is for %s, not %s" % (", ".join(sorted(models)), MODEL))
    run = None if (probe or restore or "--keys" in argv) else running_port()
    if run:
        return usb_update(run, data, what)
    port = find_port()
    radio = at.Radio(at.open_port(port))
    radio.hello()
    model, hw, ver = radio.identify()
    print("mic      %s: model %s, hardware %d, protocol %s" % (port, model, hw, ver))
    if model.strip() != MODEL:
        raise SystemExit("refused: the device says %r, not %s" % (model, MODEL))
    if probe:
        return 0
    print("writing  %s: %d bytes to 0x%08X, %d frames" % (what, len(data), addr, at.frames_needed(len(data))))
    t = time.time()
    n = radio.write(addr, data, progress=lambda i, k: (i == k or i % 64 == 0) and
                    sys.stdout.write("\r  %3d %%" % (i * 100 // k)) and sys.stdout.flush())
    print("\ndone     %d frames confirmed in %.1f s. Turn the mic off and on (power key) to start it" %
          (n, time.time() - t))
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except at.UpdateError as e:
        raise SystemExit("flash_mic: %s" % e)
