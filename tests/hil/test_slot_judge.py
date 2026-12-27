# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""slot_judge.py on made-up bursts (no radio, no bench)"""
import slot_judge as J

FS = 1_000_000


def output(t0, n, tc0=0, skip=()):
    return [{"sc": int((t0 + k * 0.03) * FS), "cach_tc": (tc0 + k) & 1, "cach_tact_errors": 0, "kind": "IDLE"}
            for k in range(n) if k not in skip]


def voice(t0, n=8):
    kinds = ["VLC_HDR"] * 2 + ["VOICE_" + "ABCDEF"[k % 6] for k in range(n - 3)] + ["TERM_LC"]
    return [{"sc": int((t0 + k * 0.06) * FS), "kind": kinds[k]} for k in range(n)]


def run(out, inb):
    keys, stray = J.keyings(J.times(out, FS, 0))
    return keys, stray, J.overs(J.times(inb, FS, 0))


def test_under_the_same_slot():
    keys, stray, o = run(output(1.0, 100), voice(1.6))      # 1.6 s: slot 20, TC 0
    assert len(keys) == 1 and stray == 0 and len(o) == 1
    assert J.judge(o[0], keys, 1) == ("ok", 0.0)
    assert J.judge(o[0], keys, 2)[0] == "wrong"


def test_off_time():
    keys, _, o = run(output(1.0, 100), voice(1.611))
    assert J.judge(o[0], keys, 1)[0] == "off_time"


def test_blind_after_the_drop():
    keys, _, o = run(output(1.0, 10), voice(1.6))
    assert J.judge(o[0], keys, 1)[0] == "blind"
    assert J.judge(o[0], [], 1)[0] == "blind"


def test_a_return_with_new_numbers():
    out = output(1.0, 20) + output(2.017, 60, tc0=1)
    keys, stray, o = run(out, voice(2.017 + 10 * 0.03))     # slot 10 of the second keying, TC 1
    assert len(keys) == 2 and stray == 0
    assert J.judge(o[0], keys, 2)[0] == "ok" and J.judge(o[0], keys, 1)[0] == "wrong"


def test_a_return_during_an_over_isnt_held_against_it():
    keys, _, o = run(output(1.0, 21) + output(1.75, 60, tc0=1), voice(1.6))
    assert J.judge(o[0], keys, 1)[0] == "ok"


def test_marks_lost_or_wrong():
    out = output(1.0, 100, skip=(5, 6, 7, 40))
    out[30]["cach_tc"] ^= 1                                  # a bit error the code took for a good one
    keys, stray, o = run(out, voice(2.2))
    assert len(keys) == 1 and stray == 1 and J.judge(o[0], keys, 1)[0] == "ok"
    out[31]["cach_tact_errors"] = 1
    assert len(J.keyings(J.times(out, FS, 0))[0]) == 1


def test_renumbered_inside_one_keying():
    keys, _, _ = run(output(1.0, 20) + output(1.6, 20, tc0=1), [])
    assert len(keys) == 2


def test_overs_and_calls():
    inb = [{"sc": int(0.9 * FS), "kind": "CSBK"}] + voice(1.0) + voice(1.5) + voice(3.0)
    o = J.overs(J.times(inb, FS, 0))
    assert [len(x) for x in o] == [8, 8, 8]
    m = J.match(o, [(0.8, 1.4), (1.45, 1.9), (2.2, 2.4), (2.9, 3.4)])
    assert [None if x is None else round(x[0]["at"], 2) for x in m] == [1.0, 1.5, None, 3.0]


def test_the_sample_count_wraps():
    rows = J.times([{"sc": 5}, {"sc": 0xFFFFFFFF}], FS, 0xFFFFFFFB)
    assert [round(r["at"] * FS) for r in rows] == [10, 4]


def test_repeated():
    out = [{"at": 1.0, "kind": "VOICE"}, {"at": 2.0, "kind": "IDLE"}, {"at": 2.5, "kind": "VLC_HDR"}]
    assert J.repeated(out, 1.5, 4.0) == 1.0
    assert J.repeated(out, 1.5, 2.5) is None
