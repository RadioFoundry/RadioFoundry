#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Write a build to the BT01 mic in update mode (PTT + PF3 + power), with RadioFoundry's update-mode code
(tools/rfoundry/rfoundry/anytone.py, the same protocol the radios use). Only 0x08004000 and up is written: the mic's
16 KB startup program is never touched.

    python flash_mic.py --probe                    ask the mic its model, write nothing
    python flash_mic.py                            write the newest out\\BT01_RF_bNN.CDD
    python flash_mic.py out\\BT01_RF_b07.CDD        write that build
    python flash_mic.py --restore STOCK.CDD        stock firmware back (its .CDI and .spi beside it)
"""
import glob
import os
import re
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.environ.get("RFOUNDRY_TOOLS") or os.path.normpath(os.path.join(HERE, "..", "..", "tools"))
sys.path.insert(0, os.path.join(TOOLS, "rfoundry"))
from rfoundry import anytone as at  # noqa: E402

BASE = 0x08004000
END = 0x08100000
MODEL = "BT-MIC"
VID, PID = 0x2E3C, 0x5740           # the mic in update mode


def find_port():
    from serial.tools import list_ports
    for p in list_ports.comports():
        if p.vid == VID and p.pid == PID:
            return p.device
    raise SystemExit("No mic in update mode (USB 2E3C:5740): mic off, hold PTT + PF3, then power, until the red "
                     "light blinks; USB cable in")


def newest():
    files = glob.glob(os.path.join(HERE, "out", "BT01_RF_b*.CDD"))
    if not files:
        raise SystemExit("no out\\BT01_RF_bNN.CDD: build first")
    return max(files, key=lambda f: int(re.search(r"_b(\d+)\.CDD$", f).group(1)))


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
