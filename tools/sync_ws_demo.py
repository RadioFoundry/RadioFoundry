#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Copy the screen and audio decoders (rgb, frame, play) from the radio's own page into the standalone /ws demo.

The demo (tools/ws_rig_control.html) is one file you download and open, so it can't load the radio's scripts. It
carries a copy between two marker lines instead, and this keeps the copy the same as the radio's page.

    tools/sync_ws_demo.py           update the demo if its copy differs (make ws-demo)
    tools/sync_ws_demo.py --check   only report: exit 1 and show the difference if it does
"""
import difflib
import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SRC = ROOT / "core/net/webctl_assets/index.html"
DEMO = ROOT / "tools/ws_rig_control.html"
NAMES = ("const rgb =", "function frame(", "function play(")
BEGIN = "// ---- Copied from core/net/webctl_assets/index.html by make ws-demo: change it there, not here ----"
END = "// ---- End of the copied code ----"


def definition(lines, head):
    """The definition that starts with head, its comment lines before it included"""
    at = [i for i, l in enumerate(lines) if l.startswith(head)]
    if len(at) != 1:
        sys.exit(f"{SRC.relative_to(ROOT)}: expected one line starting {head!r}, found {len(at)}")
    start = end = at[0]
    while start and lines[start - 1].startswith("//"):
        start -= 1
    if head.startswith("function"):
        end = lines.index("}", end)
    else:
        while not lines[end].endswith(";"):
            end += 1
    return lines[start:end + 1]


def main():
    args = sys.argv[1:]
    if args not in ([], ["--check"]):
        sys.exit(__doc__)
    src = SRC.read_text(encoding="utf-8").split("\n")
    block = []
    for head in NAMES:
        block += definition(src, head) + [""]
    demo = DEMO.read_text(encoding="utf-8").split("\n")
    try:
        b = demo.index(BEGIN)
        e = demo.index(END, b)
    except ValueError:
        sys.exit(f"{DEMO.relative_to(ROOT)}: the marker lines are missing or out of order:\n{BEGIN}\n{END}")
    new = demo[:b + 1] + block[:-1] + demo[e:]
    if new == demo:
        return 0
    if args:
        sys.stdout.writelines(difflib.unified_diff([l + "\n" for l in demo], [l + "\n" for l in new],
            str(DEMO.relative_to(ROOT)), "after make ws-demo"))
        print(f"{DEMO.relative_to(ROOT)}: its decoders differ from the radio's page; run make ws-demo")
        return 1
    DEMO.write_text("\n".join(new), encoding="utf-8")
    print(f"{DEMO.relative_to(ROOT)}: decoders updated from {SRC.relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
