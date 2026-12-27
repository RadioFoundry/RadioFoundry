# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The debug link's view section numbers (docs/spec/debuglink.md 3.7): fixed, the same in the firmware and in
tools/rfoundry_debug.py. No radio: these run anywhere, and tools/ci.sh runs them."""
import os
import re

from rfoundry_hil import ROOT  # first: puts tools/ on sys.path
from rfoundry_debug import VIEW_SECTIONS  # noqa: E402

# Every section's number as released, kept apart from the firmware's table and the tool's list on purpose: those two
# can be reordered together, and this list makes a move a visible edit to a test. A host asks by number, so an entry
# here never moves, is never removed and is never renamed: a new section is appended, with the next number
PINNED = ["core", "channel", "dmr", "dmr_call", "dmr_stats", "hotspot", "link", "features", "dmr_data", "storage",
          "dmr_ext", "dmr_data_stats", "roam", "aprs", "aprs_set", "dmr_ip", "net", "snmp", "usrp", "sfr", "tasks",
          "crash", "watchdog", "reset", "air", "net_svc", "net_link", "cps", "board", "audio", "t3", "t3_svc",
          "t3_roam", "voice_cap", "t3_msg", "t3_ra", "p25", "p25_trunk", "nxdn", "power", "dmrip", "sensors",
          "ysf", "ysf_rx", "ysf_rooms", "bt", "fota", "aprs_rx", "dmr_modem", "p25_p2", "radio_set", "net_tcp",
          "board_more", "m17", "m17_cal", "tasks_cpu", "m17_rx", "m17_voice"]


def _read(rel):
    with open(os.path.join(ROOT, rel), encoding="utf-8") as f:
        return f.read()


def _firmware():
    """The firmware's sections as {number: name}, from DL_VIEW_TABLE in debuglink.h"""
    h = _read("core/debuglink/debuglink.h")
    start = h.index("#define DL_VIEW_TABLE(X)")
    body = h[start:h.index("\n\n", start)]
    body = re.sub(r"/\*.*?\*/", "", body)
    rows = re.findall(r"\bX\(([^)]*)\)", body)
    out = {}
    for row in rows:
        m = re.fullmatch(r"\s*(\w+)\s*,\s*(\d+)\s*,\s*\"(\w+)\"\s*", row)
        assert m, f"DL_VIEW_TABLE row not X(ID, decimal number, \"name\"): X({row})"
        num = int(m.group(2))
        assert num not in out, f"two sections numbered {num}"
        out[num] = m.group(3)
    assert out, "DL_VIEW_TABLE not found in debuglink.h"
    return out


def test_numbers_are_contiguous():
    fw = _firmware()
    assert sorted(fw) == list(range(len(fw))), f"gaps in the section numbers: {sorted(fw)}"


def test_released_numbers_never_move():
    fw = _firmware()
    for num, name in enumerate(PINNED):
        assert fw.get(num) == name, f"section {num} is {fw.get(num)!r}, released as {name!r}: append new sections"


def test_new_sections_are_pinned():
    assert len(_firmware()) == len(PINNED), "a new section: append its name to PINNED here"


def test_tool_matches_firmware():
    fw = _firmware()
    assert VIEW_SECTIONS == [fw[i] for i in range(len(fw))], "tools/rfoundry_debug.py VIEW_SECTIONS differs"
