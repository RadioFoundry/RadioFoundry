# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""ysftool decode --voice: which voice frames go into the output file. No radio and no build: tools/ci.sh runs these.
A capture with a DN frame among VW speech wrote only the DN frames, and the VW speech was lost without a message."""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools", "bench"))
import ysftool  # noqa: E402

DN = {"ev": "dn", "v": "00" * 9}
VW = {"ev": "vw", "v": "11" * 11, "errs": 0}
MIXED = [DN] * 20 + [VW] * 62


def test_imbe_gets_vw_speech_beside_dn():
    frames, kind, other = ysftool.voice_out(MIXED, "call.imbe")
    assert kind == "vw" and len(frames) == 62 and other == ("dn", 20)


def test_ambe_gets_dn():
    frames, kind, other = ysftool.voice_out(MIXED, "call.ambe")
    assert kind == "dn" and len(frames) == 20 and other == ("vw", 62)


def test_other_name_gets_the_larger_kind():
    frames, kind, other = ysftool.voice_out(MIXED, "call.bin")
    assert kind == "vw" and len(frames) == 62
    assert ysftool.voice_out([DN] * 3, "x")[1:] == ("dn", None)
