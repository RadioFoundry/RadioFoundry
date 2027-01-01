#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Check that every DMR modem driver has every hook of hal_dmr_modem_t, or a reason here for each it leaves out, and
meets the parts of the interface that no hook shows (DUTIES).

    tools/check_modem_hooks.py [--self-test]

The core calls an optional hook only when a driver has it, so a missing one builds, passes the host tests and leaves a
radio without part of a feature. This reads the hooks (function pointers) from hal/hal_dmr_modem.h and each driver's
table (const hal_dmr_modem_t NAME = { ... }) under drivers/, platform/ and boards/. It fails on

- a hook a table doesn't set with no reason in MISSING: a new hook asks every driver, a new driver every hook,
- a reason for a hook the driver sets now, or for a driver or hook that is gone,
- a table whose driver source isn't in DRIVERS, or a driver source that never calls a function in DUTIES.

A reason says why the radios lose nothing, or names the issue for what they lose. Exit status 0 when all agree, 1
otherwise.
"""
import os
import re
import sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
HEADER = "hal/hal_dmr_modem.h"
DIRS = ("drivers", "platform", "boards")

_VOCODER = "only for a modem with its own vocoder (BOARD_PACKET_MODEM); here the MCU has the voice frames"
_BURST_MODEM = {
    "tx_release": _VOCODER,
    "play_begin": _VOCODER, "play_frame": _VOCODER, "play_end": _VOCODER,
    "rec_begin": _VOCODER, "rec_frame": _VOCODER, "rec_end": _VOCODER,
    "pcm_start": _VOCODER, "pcm_stop": _VOCODER, "pcm_tx": _VOCODER,
    "voice_frames": _VOCODER,
    "slot_verified": "read only from a packet modem; the driver settles the slots itself before an aligned start",
    "rx_acquiring": "read only from a packet modem",
    "tx_split": "set by the second SoC's wrapper (core/rx2/rx2_dmr.c), not by a chip's driver",
    "tx_split_stats": "with tx_split",
    "bs_slew": "no driver slews: ALIGN moves the slot clock with bs_restart while unkeyed (docs/spec/split-duplex.md 3.8)",
}
_NO_LISTEN = ("receiving between our own bursts isn't written: no single frequency repeater (BOARD_NOT_WRITTEN SFR), "
              "and an over goes on when its repeater drops")
_NO_SPLIT_DUPLEX = "the base station outbound isn't written (BOARD_NOT_WRITTEN HOTSPOT_SPLIT)"

_GPS_LC = "the chip sends a GPS Info LC mid-call like any other embedded LC"
_MOVED = "the driver keeps nothing of a frequency's transmitters that rx_restart doesn't drop"

# {the table's name: {hook: why the driver leaves it out}}
MISSING = {
    "hrc_glue_dmr": dict(_BURST_MODEM, tx_no_gps_lc=_GPS_LC, rx_moved=_MOVED),
    "hrc_dmr": dict(_BURST_MODEM, tx_no_gps_lc=_GPS_LC, rx_moved=_MOVED,
                    rx_call_ended="the driver gives every embedded LC heard, so no call's LC is held back"),
    "sct_dmr_modem": {
        "tx_listen": _NO_LISTEN, "tx_listen_split": _NO_LISTEN, "tx_fill": _NO_LISTEN,
        "tx_split": _BURST_MODEM["tx_split"], "tx_split_stats": "with tx_split",
        "now_us": _NO_SPLIT_DUPLEX, "slot_clock": _NO_SPLIT_DUPLEX, "bs_start": _NO_SPLIT_DUPLEX,
        "bs_key": _NO_SPLIT_DUPLEX, "bs_queue": _NO_SPLIT_DUPLEX, "bs_space": _NO_SPLIT_DUPLEX,
        "bs_pending": _NO_SPLIT_DUPLEX, "bs_stop": _NO_SPLIT_DUPLEX, "bs_keyed": _NO_SPLIT_DUPLEX,
        "bs_queue_at": _NO_SPLIT_DUPLEX, "bs_restart": _NO_SPLIT_DUPLEX, "bs_slew": _NO_SPLIT_DUPLEX,
    },
}

# {the table's name: the driver source that makes its bursts}
DRIVERS = {
    "hrc_glue_dmr": "drivers/modem/hrc_common/hrc6000_dmr.c",
    "hrc_dmr": "drivers/modem/hrc7000/hrc7000_dmr.c",
    "sct_dmr_modem": "drivers/modem/sct/sct_dmr.c",
}
# {function every driver source calls: what radios lose without it}
DUTIES = {
    "dmrFecPrivacyFieldOfHeader": "voice burst F doesn't carry an encrypted call's algorithm and key ID, and a "
                                  "receiver that missed the PI header plays noise (docs/spec/dmr-voice.md 5.1)",
}


def strip_comments(text):
    return re.sub(r"/\*.*?\*/|//[^\n]*", "", text, flags=re.S)


def hooks(header):
    """The function pointers of hal_dmr_modem_t, in order."""
    text = strip_comments(header)
    end = text.rindex("} hal_dmr_modem_t;")
    return re.findall(r"\(\*(\w+)\)\s*\(", text[text.rindex("typedef struct {", 0, end):end])


def tables(source):
    """{name: the hooks it sets} of each hal_dmr_modem_t table in a C file. A macro in a table counts with every
    definition the file has of it (SPLIT_OPS, empty with the feature off)."""
    text = strip_comments(source)
    macros = {}
    for name, body in re.findall(r"^[ \t]*#[ \t]*define[ \t]+(\w+)[ \t]+((?:.*\\\n)*.*)$", text, re.M):
        macros[name] = macros.get(name, "") + " " + body
    out = {}
    for name, body in re.findall(r"\bhal_dmr_modem_t\s+(\w+)\s*=\s*\{(.*?)\n\};", text, re.S):
        for word in set(re.findall(r"\b[A-Z][A-Z0-9_]+\b", body)):
            body += macros.get(word, "")
        out[name] = {h for h, v in re.findall(r"\.(\w+)\s*=\s*(\w+)", body) if v != "NULL"}
    return out


def problems(all_hooks, found, missing):
    """found: {table: (path, hooks set)}"""
    out = []
    for name, (path, has) in sorted(found.items()):
        why = missing.get(name, {})
        for h in all_hooks:
            if h not in has and h not in why:
                out.append(f"{path}: {name} doesn't set {h}: write it, or say in tools/check_modem_hooks.py MISSING "
                           "why the radios lose nothing or which issue has it")
            elif h in has and h in why:
                out.append(f"{path}: {name} sets {h}: take its reason out of tools/check_modem_hooks.py MISSING")
        for h in sorted(set(why) - set(all_hooks)):
            out.append(f"tools/check_modem_hooks.py: {name} has a reason for {h}, not a hook of {HEADER}")
    for name in sorted(set(missing) - set(found)):
        out.append(f"tools/check_modem_hooks.py: no driver table named {name}")
    return out


def duty_problems(tables_found, drivers, sources):
    """sources: {driver source path: its text}"""
    out = []
    for name in sorted(tables_found):
        path = drivers.get(name)
        if path is None:
            out.append(f"tools/check_modem_hooks.py: DRIVERS doesn't name the driver source of {name}")
            continue
        text = strip_comments(sources.get(path, ""))
        for func, loss in DUTIES.items():
            if not re.search(rf"\b{func}\s*\(", text):
                out.append(f"{path}: never calls {func}: {loss}")
    return out


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def find_tables():
    found = {}
    for d in DIRS:
        for base, _, files in os.walk(os.path.join(ROOT, d)):
            for f in sorted(files):
                if f.endswith(".c"):
                    path = os.path.join(base, f)
                    for name, has in tables(read(path)).items():
                        found[name] = (os.path.relpath(path, ROOT), has)
    return found


def self_test():
    header = """typedef struct { int x; } other_t;
typedef struct {
	bool (*start)(int a);	// (*not_a_hook)(void)
	bool flag;
	void (*set_embedded_lc)(const uint8_t lc[9]);
	void (*bs_key)(bool on);
} hal_dmr_modem_t;"""
    source = """#if A
#define OPS	.bs_key = key, \\
		.flag = true,
#else
#define OPS
#endif
const hal_dmr_modem_t one = {
	.start = start,	// .set_embedded_lc = x
	OPS
};
"""
    h = hooks(header)
    t = {n: ("a.c", v) for n, v in tables(source).items()}
    cases = (
        (h == ["start", "set_embedded_lc", "bs_key"], "the hooks, comments and flags left out"),
        (t["one"][1] == {"start", "bs_key", "flag"}, "a table with a macro"),
        (len(problems(h, t, {})) == 1 and "set_embedded_lc" in problems(h, t, {})[0], "a hook left out without a reason"),
        (problems(h, t, {"one": {"set_embedded_lc": "why"}}) == [], "a hook left out with one"),
        (len(problems(h, t, {"one": {"set_embedded_lc": "why", "start": "old"}})) == 1, "a reason that no longer holds"),
        (len(problems(h, t, {"one": {"set_embedded_lc": "why"}, "gone": {}})) == 1, "a driver that is gone"),
    )
    call = "if (dmrFecPrivacyFieldOfHeader(k, p, n, f)) {}"
    cases += (
        (duty_problems(t, {"one": "d.c"}, {"d.c": call}) == [], "a driver that sets burst F"),
        (len(duty_problems(t, {"one": "d.c"}, {"d.c": "// " + call})) == 1, "a driver that doesn't"),
        (len(duty_problems(t, {}, {"d.c": call})) == 1, "a table with no driver source named"),
    )
    for good, what in cases:
        print(("ok   " if good else "FAIL ") + what)
    return 0 if all(good for good, _ in cases) else 1


def main():
    if "--self-test" in sys.argv[1:]:
        return self_test()
    all_hooks, found = hooks(read(os.path.join(ROOT, HEADER))), find_tables()
    bad = problems(all_hooks, found, MISSING)
    bad += duty_problems(found, DRIVERS, {p: read(os.path.join(ROOT, p)) for p in DRIVERS.values()})
    for p in bad:
        print(p)
    print(f"check_modem_hooks: {len(bad)} problems" if bad else
          f"check_modem_hooks: {len(found)} drivers, {len(all_hooks)} hooks each set or explained")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
