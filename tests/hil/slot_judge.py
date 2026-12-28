# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""
Which slot a radio transmitted on through a repeater, from the air alone: the bursts the SDR bench decoded on the
repeater's output and input, on one clock. The slot numbers come from the CACH TC of the output's own bursts (ETSI
TS 102 361-1 4.5), never from what the repeater's software or the radio says. A radio on TSx transmits under the
output's TSx (5.1.1, aligned timing).
"""
import collections

SLOT_S = 0.030
STEP_S = 0.002          # a burst this far off the grid isn't on it
# A start later than this after the output's last mark had no repeater to align to: the last burst counts for 4 slots after
# its own, and a board that has to switch over to transmit first decides 2 slots ahead
BLIND_S = 7 * SLOT_S + STEP_S
MISS_S = 1.0            # an output silent for longer is a new keying, whatever its timing
OVER_GAP_S = 0.2        # a pause between two overs of one radio
VOICE_KINDS = ("VLC_HDR", "PI_HDR", "VOICE", "TERM_LC")


def times(rows, fs, sc0):
    """rows with `at`: seconds from the sample count sc0 (32 bits, wraps), so a step of the board's UTC moves nothing"""
    out = []
    for r in rows:
        d = (r["sc"] - sc0) & 0xFFFFFFFF
        out.append(dict(r, at=(d - (1 << 32) if d >> 31 else d) / fs))
    return out


def _fits(t0, tc0, r):
    k = round((r["at"] - t0) / SLOT_S)
    return abs(r["at"] - t0 - k * SLOT_S) <= STEP_S and (tc0 + k) & 1 == r["cach_tc"]


def keyings(output):
    """(keyings, stray) from the output's bursts: a keying is its marks, a run of marks on one 30 ms grid with TC alternating slot
    by slot. A new grid or numbering counts from its second mark that agrees; a lone mark that fits nothing is a bit
    error (stray)"""
    out, cur, odd, stray = [], None, None, 0
    for r in output:
        if r.get("cach_tc") is None or r.get("cach_tact_errors"):
            continue
        t = r["at"]
        # Against the last mark, not the first: the clocks drift apart over a long keying
        if cur is not None and t - cur["last"]["at"] <= MISS_S and _fits(cur["last"]["at"], cur["last"]["cach_tc"], r):
            cur["last"] = r
            cur["rows"].append(r)
            stray += odd is not None
            odd = None
        elif odd is not None and t - odd["at"] <= MISS_S and _fits(odd["at"], odd["cach_tc"], r):
            cur = {"last": r, "rows": [odd, r]}
            out.append(cur)
            odd = None
        else:
            stray += odd is not None
            odd = r
    return [k["rows"] for k in out], stray + (odd is not None)


def slot_at(keys, t):
    """(TS on the output at t, how far off its burst t is in s, s since the output's last mark): TS None when no
    keying covers t"""
    before = None
    for rows in keys:
        if rows[0]["at"] - SLOT_S / 2 <= t:
            before = rows
    if before is None:
        return None, None, None
    r = min(before, key=lambda x: abs(x["at"] - t))
    k = round((t - r["at"]) / SLOT_S)
    ts = ((r["cach_tc"] + k) & 1) + 1
    return ts, t - r["at"] - k * SLOT_S, t - before[-1]["at"]


def overs(inbound):
    """The radio's voice overs: lists of its voice bursts, a new one at a voice LC header after a voice burst or a
    terminator, and after a pause. Wake-ups and other CSBKs are on the radio's own timing and not in them"""
    out = []
    for r in inbound:
        kind = str(r.get("kind") or "")
        if not kind.startswith(VOICE_KINDS):
            continue
        if not out or r["at"] - out[-1][-1]["at"] > OVER_GAP_S or \
                (kind == "VLC_HDR" and not str(out[-1][-1]["kind"]).startswith("VLC_HDR")):
            out.append([])
        out[-1].append(r)
    return out


def judge(over, keys, ts):
    """One over that should be on ts: ("ok" | "wrong" | "off_time" | "blind", ms off the slot of its first burst).
    Judged over all its bursts under the keying it began in: one that came up later can't have been aligned to"""
    first = over[0]["at"]
    got, off, age = slot_at(keys, first)
    if got is None or age > BLIND_S:
        return "blind", None
    began = [k for k in keys if k[0]["at"] - SLOT_S / 2 <= first][-1]
    n = collections.Counter()
    for r in over:
        if r["at"] > began[-1]["at"] + BLIND_S:
            break
        t, d, _ = slot_at([began], r["at"])
        n["wrong" if t != ts else "off_time" if abs(d) > STEP_S else "ok"] += 1
    bad = "wrong" if n["wrong"] >= 2 or n["wrong"] == sum(n.values()) else "off_time" if n["off_time"] >= 2 else "ok"
    return bad, round(off * 1e3, 2)


def repeated(output, t0, t1):
    """Seconds from t0 to the first voice burst on the repeater's output before t1, None: none"""
    return next((r["at"] - t0 for r in output
                 if t0 <= r["at"] < t1 and str(r.get("kind") or "").startswith(VOICE_KINDS)), None)


def match(all_overs, calls, slack=1.0):
    """The over of each call: calls are (start, end) on the bursts' clock. An over belongs to the last call that
    started before it. None: nothing was sent"""
    out = [None] * len(calls)
    for o in all_overs:
        t = o[0]["at"]
        k = max((i for i, c in enumerate(calls) if c[0] - 0.1 <= t), default=None)
        if k is not None and t <= calls[k][1] + slack and out[k] is None:
            out[k] = o
    return out
