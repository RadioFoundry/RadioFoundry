# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Helpers for the hardware-in-the-loop tests: the radio over its USB debug link (Radio), and the SDR bench with its
bench board (SdrBench). See README.md."""
import array
import collections
import contextlib
import json
import math
import os
import re
import shlex
import statistics
import struct
import subprocess
import sys
import threading
import time
import warnings

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, os.path.join(ROOT, "tools", "bench"))

import rfoundry_debug
rfoundry_debug.DebugLink.hold_session = True    # noise from a transmission must not take the port during a test
rfoundry_debug.DebugLink.hold_watch_s = 120     # and a link that dies restarts the radio, with a record of why
from hil_run import RigError  # noqa: E402 (the tests import it from here too)
from rfoundry_debug import (DebugLink, DebugLinkError, as_int, find_network_radios, find_ports,  # noqa: E402
                       parse_counters,
                       to_rgb, write_png, ACTIONS, PRESS, LONG, UP, APRS, APRS_OP_MESSAGE, APRS_OP_SEND_NOW,
                       APRS_OP_STATUS, DATA_OP_CALL_ALERT, DATA_OP_EMERGENCY, DATA_OP_IP_SEND,
                       DATA_OP_RADIO_CHECK, DATA_OP_SMS, DETOUR, DMR_DATA, KEY, OP_CHANNEL_STEP, OP_CLEAR_TEMP,
                       OP_DMR_FIELDS, OP_NXDN, OP_P25, OP_SETTING, OP_TONE_BURST, OP_VFO, OP_VFO_COPY, OP_VFO_SET,
                       OP_VFO_STEP, OP_YSF, OP_ZONE, OP_ZONE_POS, PTT, RADIO, ST_UNAVAILABLE,
                       T3)


# Layer 1 of the TX guard (README.md, "Transmit frequencies"): with --allow-rf, every debug link request that keys the
# radio is compared with the rig's tx_mhz first, on the frequency it would key, and refused outside it. A test finds its
# channel by RX frequency (find_channel), so a split or repeater channel would key a TX frequency no one compared. The
# check is on DebugLink.request, so it covers every link a test opens (the second radio's too). What the radio sends
# by itself (data replies, registration, beacons, roaming probes) no request can check: layer 2 (hil_plugin.py,
# tx_inhibit outside radio_tx tests) covers that.
TX_KEYS = {ACTIONS["ptt"], ACTIONS["emergency"]}

# DL_CMD_T3 ops (core/debuglink/debuglink_proto.h) that send on the Tier III system: start (registers unless the staged
# system is listen only), de-register, end a call, status, short data, diversion, ALS, interrupt, short data poll
T3_OP_SYSTEM, T3_OP_CTRL, T3_OP_START = 2, 3, 8
T3_SENDS = {T3_OP_START, 10, 11, 12, 13, 16, 17, 18, 19}
T3_OPT_LISTEN_ONLY = 0x0001

# The start of every text message a HIL test sends the radio: test_delete_message deletes one of these without asking
HIL_SMS_PREFIX = "RadioFoundry HIL "

DMR_VFO_TG = 9      # the DMR VFO's talk target without --dmr-tg: the VFO's default (dmr-voice.md 2.1)


def keys_tx(cmd, payload):
    """Where a debug link request transmits: "channel" (the channel's TX frequency), "position" (an APRS position, by
    the way out set.aprs_via picks), "aprs" (an APRS status or message), or None (it doesn't key). KEY's op 1 (physical
    key bits) is not known here: its bits are the board's. "t3": the Tier III system's inbound frequency."""
    p = bytes(payload)
    if cmd == PTT:
        return "channel" if p[:1] == b"\x01" else None
    if cmd == KEY and len(p) >= 2 and p[1] in TX_KEYS:
        if p[0] == 3 or p[0] == 0 and len(p) >= 3 and p[2] != UP:     # held, or any gesture but the release
            return "channel"
        return None
    if cmd == RADIO and p[:2] == bytes([OP_TONE_BURST, 1]):
        return "channel"
    if cmd == DMR_DATA and p:
        if p[0] in (DATA_OP_SMS, DATA_OP_CALL_ALERT, DATA_OP_RADIO_CHECK, DATA_OP_IP_SEND) or \
                p[:2] == bytes([DATA_OP_EMERGENCY, 1]):
            return "channel"
        return None
    if cmd == T3 and p[:1] and p[0] in T3_SENDS:
        return "t3"
    if cmd == APRS and p[:1] == bytes([APRS_OP_SEND_NOW]):
        return "position"
    if cmd == APRS and p[:1] and p[0] in (APRS_OP_STATUS, APRS_OP_MESSAGE):
        return "aprs"
    return None


# DETOUR RUN (debuglink.md 7.4) carries its own requests as items, run by the radio after the reply: the guard checks
# each item that keys on the frequency the items before it leave the radio on. OP_VFO_SET's frequency is known here;
# any other change of channel, zone, VFO or mode can't be followed, so a detour that makes one and then keys is refused.
# A detour never changes TX inhibit (SETTING 5) in a HIL run: layer 2 would be lifted where no test asked for it.
DETOUR_RUN_OP = 1
DETOUR_RETUNES = {OP_CHANNEL_STEP, OP_ZONE_POS, OP_ZONE, OP_VFO, OP_VFO_STEP, OP_CLEAR_TEMP, OP_DMR_FIELDS, OP_VFO_COPY,
                  OP_P25, OP_NXDN, OP_YSF}
SETTING_TX_INHIBIT = 5


def detour_tx_freqs(link, payload, check_tx=True):
    """The frequencies (MHz) a DETOUR RUN's items would key on; raises when an item can't be checked. check_tx=False
    only refuses a TX inhibit change (a run without --allow-rf: layer 2 covers the keying, as for a plain PTT)"""
    p, at, hz, out = bytes(payload), 3, None, []
    while at + 2 <= len(p):
        cmd, n = p[at], p[at + 1]
        item = p[at + 2:at + 2 + n]
        at += 2 + n
        if cmd == RADIO and item[:1] == bytes([OP_SETTING]) and item[1:2] == bytes([SETTING_TX_INHIBIT]):
            raise RuntimeError("TX refused: a detour must not change TX inhibit in a HIL run")
        if cmd == RADIO and item[:1] == bytes([OP_VFO_SET]) and len(item) >= 5:
            hz = int.from_bytes(item[5:9] if len(item) >= 9 else item[1:5], "little")      # TX, given or = RX
        elif cmd == RADIO and item[:1] and item[0] in DETOUR_RETUNES:
            hz = -1
        elif check_tx and keys_tx(cmd, item) is not None:
            if hz == -1:
                raise RuntimeError("TX refused: this detour keys after a change of channel, zone or mode, so its "
                                   "transmit frequency can't be checked (set the frequency with \"radio freq\")")
            out += [hz / 1e6] if hz else tx_freqs(link, "channel")
    return out


def tx_freqs(link, where):
    """The frequencies (MHz) a request that keys on `where` (keys_tx) would transmit on, as the radio says now"""
    # A position goes out by AFSK, over DMR or both (set.aprs_via; a firmware that doesn't say gets both checked);
    # a status or a message by AFSK only (aprs.md). Only what is needed is read: each view is a round trip
    if where == "t3":
        # Camped: the control channel the radio sends on. Not started yet: the first control channel staged through
        # this link (a system loaded from the codeplug is not known here: the firmware's TX limit covers it)
        v = link.view(["t3"])
        hz = int(v.get("t3.tx_hz") or 0) if v.get("t3.on") == "1" else 0
        staged = getattr(link, "_t3_staged", {})
        if not hz and staged.get("listen_only"):
            return []
        hz = hz or staged.get("tx_hz", 0)
        return [hz / 1e6] if hz else []
    via = "dmr" if where == "channel" else "rf" if where == "aprs" else \
        link.view(["aprs_set"]).get("set.aprs_via", "both")
    out = []
    if via != "dmr":
        a = link.view(["aprs"])
        afsk = int(a.get("aprs.freq_hz") or 0) / 1e6 if a.get("aprs.block") == "ok" else 0     # else no AFSK goes out
        out += [afsk] if afsk else []
    if via != "rf":
        core = _core_for_guard(link)
        if where == "channel" or core.get("mode") == "dmr":   # positions over DMR go on the DMR channel
            out.append(int(core.get("tx_hz") or 0) / 1e6)
    return out


# Over the air each read is a data burst each way (seconds): the guard reuses a core view read this recently, so a
# test can read the TX frequency before it starts a timed recording and the run's check costs nothing. A RADIO or
# DETOUR request may move the radio, so each one drops the reading (_guarded_request)
AIR_CORE_FRESH_S = 10.0


def _core_for_guard(link):
    if not getattr(link, "air", False):
        return link.view(["core"])
    at, core = getattr(link, "_guard_core", (None, None))
    if at is None or time.monotonic() - at > AIR_CORE_FRESH_S:
        core = link.view(["core"])
        link._guard_core = (time.monotonic(), core)
    return core


_request = DebugLink.request
LINK_REQUESTS = [0]     # debug link requests sent in this run, every link (hil_plugin counts them per test)


def _guarded_request(self, cmd, payload=b"", *args, **kwargs):
    import hil_config
    LINK_REQUESTS[0] += 1
    p = bytes(payload)
    if cmd == T3 and p[:1]:     # what tx_freqs needs to know of a system staged through this link
        staged = self.__dict__.setdefault("_t3_staged", {})
        if p[0] == 1:
            staged.clear()
        elif p[0] == T3_OP_SYSTEM and len(p) >= 11:
            staged["listen_only"] = bool(int.from_bytes(p[9:11], "little") & T3_OPT_LISTEN_ONLY)
        elif p[0] == T3_OP_CTRL and len(p) >= 11 and "tx_hz" not in staged:
            staged["tx_hz"] = int.from_bytes(p[7:11], "little")
    detour = cmd == DETOUR and p[:1] == bytes([DETOUR_RUN_OP])
    freqs = []
    if detour and hil_config.CONFIG is not None:
        freqs = detour_tx_freqs(self, p, check_tx=bool(hil_config.CONFIG.getoption("--allow-rf")))
    if hil_config.CONFIG is not None and hil_config.CONFIG.getoption("--allow-rf"):
        where = keys_tx(cmd, payload)
        if where is not None or detour:
            for mhz in freqs if detour else tx_freqs(self, where):
                if not hil_config.tx_allowed(None, mhz):
                    raise RigError(f"TX refused: this request keys on {mhz:.5f} MHz, not one of the rig's "
                                       f"transmit frequencies (tx_mhz)")
    if cmd in (RADIO, DETOUR):
        self.__dict__.pop("_guard_core", None)      # checked above; the radio may be elsewhere after this
    return _request(self, cmd, payload, *args, **kwargs)


DebugLink.request = _guarded_request



# ── detour plans: many steps for three round trips ────────────────────────────
# A test that keys and plays sounds over the air (the debug link over DMR IP, debuglink.md 7.4) can't afford a round
# trip per step: each is a data burst each way on the channel. A plan records the steps as one DETOUR RUN, which the
# radio runs on its own clock: the guard's read of the TX frequency, the run and one DETOUR STATUS once the plan's time
# is up. The plan's marks give each step's time from the run's reply, for a recording made around it.

class DetourPlan:
    """Steps for one detour: any DebugLink call that makes RADIO or PTT requests (beep, ptt, setting, ...) is recorded
    as an item; wait(ms) adds a pause; mark(name) notes the time (s) the next step starts"""

    def __init__(self):
        from rfoundry_debug import ItemRecorder
        self._rec = ItemRecorder()
        self.ms = 0
        self.marks = {}

    def wait(self, ms):
        self._rec.items.append((0, int(ms)))
        self.ms += int(ms)

    def mark(self, name):
        self.marks[name] = self.ms / 1000

    @property
    def items(self):
        return self._rec.items

    def __getattr__(self, name):
        return getattr(self._rec, name)


def run_detour(link, plan, slack_s=5.0, on_start=None):
    """Runs plan as one detour and waits it out without asking the radio while it runs (over the air the radio can't
    answer while keyed). on_start(t0) is called with the monotonic time the run's reply came back, which the plan's
    marks count from (the radio starts the items as it sends the reply, so they run a little before t0). Returns
    (t0, the detour's status once idle)"""
    from rfoundry_debug import detour_status_until
    seconds = math.ceil(plan.ms / 1000 + slack_s)
    link.detour_run(seconds, plan.items)
    t0 = time.monotonic()
    if on_start is not None:
        on_start(t0)
    time.sleep(plan.ms / 1000)
    end = t0 + seconds + 10
    st = detour_status_until(link, end)
    while st["phase"] != "idle" and time.monotonic() < end:
        time.sleep(0.5)
        st = detour_status_until(link, end)
    return t0, st


# ── skips ───────────────────────────────────────────────────────────────────
# Every HIL skip names its kind (README.md, "Skip kinds"), so a bring-up run can tell a skip it expects (an --allow-*
# flag not given) from a gap (the radio lacks what the feature needs) and fail on the gap. The kind travels as the
# reason's "[kind] " prefix: that survives every path a skip reason takes (skip marks, -rs, the JUnit XML, reports
# from other processes). skip() also sets .kind on the exception, and hil_plugin.py copies the kind to the report
# (report.skip_kind) and to the test's user properties ("skip_kind", in the JUnit XML). skip_kind() reads it back.
# A bare pytest.skip in tests/hil fails tools/check_hil_skips.py (tools/ci.sh).

SKIP_KINDS = {
    "not_built": "the firmware was built without it (a switch off, code not written for the radio, older firmware)",
    "no_hw": "the radio's hardware lacks the capability",
    "state": "a precondition the test could set up itself (a mode, a setting, the codeplug, the channel)",
    "opt_in": "an opt-in option was not given (an --allow-* flag, a frequency, a file, a second radio)",
    "bench": "the radio, the SDR bench or the test host's tools (a program, git history) are missing, unreachable or busy",
    "other_board": "a board-specific test on another board",
    "inconclusive": "the result sits between the pass and fail limits, where the bench receiver's own noise can explain it",
}


TEMP_STEPPED = 0x03        # view temp bits Radio.restore() puts back by stepping: power and squelch (radio.h)


def _temp_bits(text):
    """The view's temp key ("0x81") as an int; 0 when it's missing."""
    return int(text, 0) if text else 0


def skip_reason(kind, reason):
    """The reason text of a skip of this kind: "[kind] reason". ValueError for an unknown kind or an empty reason."""
    if kind not in SKIP_KINDS:
        raise ValueError(f"unknown skip kind {kind!r} (one of {', '.join(SKIP_KINDS)})")
    if not isinstance(reason, str) or not reason.strip():
        raise ValueError("a skip needs a reason")
    return f"[{kind}] {reason}"


# Symbol rate of each air a bench modem sends (bench API signal_modes.tx_air): NXDN at 4800 bit/s only
AIR_BAUD = {"ysf": 4800, "p25": 4800, "nxdn": 2400}
# Each air's frame sync as hex, where a frame starts (NXDN's is 20 bits)
AIR_SYNC = {"ysf": "d471c9634d", "p25": "5575f5ff77ff", "nxdn": "cdf59"}
AIR_FRAME = {"ysf": 120, "nxdn": 48}    # bytes a frame, sync included
P25_FRAME = {0x0: 99, 0x3: 18, 0x5: 216, 0x7: 45, 0xA: 216, 0xF: 54}  # bytes by the NID's DUID: HDU TDU LDU1 TSDU LDU2 TDULC


def air_frames(air, data):
    """The whole frames of hex data, from its first sync: the lead and tail around them dropped (a bench modem sends
    its own). Unchanged when no frame is found"""
    sync, i = AIR_SYNC[air], data.find(AIR_SYNC[air])
    while i > 0 and i % 2:
        i = data.find(sync, i + 1)
    if i < 0:
        return data
    end = i
    while data.startswith(sync, end):
        n = AIR_FRAME.get(air) or P25_FRAME.get(int(data[end + 15], 16) if end + 16 <= len(data) else -1)
        if n is None or end + 2 * n > len(data):
            break
        end += 2 * n
    return data[i:end] if end > i else data


def skip(kind, reason, module=False):
    """Skip the running test (or fixture) as pytest.skip does, with its kind. module=True skips the whole module from
    its top level, as pytest.skip(allow_module_level=True)."""
    __tracebackhide__ = True        # pytest reports the caller's line, not this one
    import pytest
    e = pytest.skip.Exception(skip_reason(kind, reason), allow_module_level=module)  # hil-skip: the helper
    e.kind = kind
    raise e


# The test voice set (tests/data/voice/README.md): synthesized speech as the frames each digital mode carries, AMBE+2
# in 9-byte frames (DMR, NXDN, YSF DN) and full rate in 11-byte frames (P25 Phase 1, YSF VW). A short test transmission (104 frames,
# 2.08 s) and a countdown for longer overs (540 frames, 10.8 s). The voice tests send these unless --ambe / --imbe
# names another file
VOICE_DIR = os.path.join(ROOT, "tests", "data", "voice")
TEST_SPEECH = {(o, long): os.path.join(VOICE_DIR, f"{name}.{o[2:]}") for o in ("--ambe", "--imbe")
               for long, name in ((False, "test_transmission"), (True, "ten_second_countdown"))}


def speech_file(pytestconfig, option, frame_bytes, long=False):
    """The speech file a voice test sends: the --ambe or --imbe option's (or its environment variable's), else the
    test voice set's, the countdown when long. Fails the test when the file is missing or not whole frames of
    frame_bytes."""
    __tracebackhide__ = True
    import pytest
    path = pytestconfig.getoption(option) or TEST_SPEECH[option, long]
    if not os.path.isfile(path) or os.path.getsize(path) == 0 or os.path.getsize(path) % frame_bytes:
        pytest.fail(f"{path}: not a file of {frame_bytes}-byte frames ({option})")
    return path


def need_radio_tx(radio):
    """Skip (not_built) when the radio can't transmit at all: its view's can_tx is 0 (no band may, a transmitter not
    written yet). A test that also checks what the radio received calls this after those checks."""
    __tracebackhide__ = True
    if radio.view(["core"]).get("can_tx") == "0":
        skip("not_built", "the radio can't transmit (can_tx 0: its transmitter isn't written yet)")


def bench_sms(radio, bench, freq_mhz, cc, src=9990301):
    """Have the bench send the radio a HIL text message (HIL_SMS_PREFIX, no ACK asked: the radio doesn't transmit)
    on the DMR test channel (the DMR VFO for the rest of the test, Radio.dmr_vfo), and wait until the inbox has it. Returns the radio's inbox count after. The inbox is RAM,
    so a test that needs a message of ours makes one rather than count on test_sms_rx and no restart since."""
    radio.go_home()
    radio.dmr_vfo(round(freq_mhz * 1e6), cc=cc)
    own = int(radio.view(["dmr"])["dmr.own_id"])
    text = f"{HIL_SMS_PREFIX}{int(time.time()) % 10000}"
    with bench.lease():
        bench.data(freq_mhz, cc, own, tms=text, tms_seq=(int(time.time()) % 31) + 1, tms_ack=False, src=src)
    v = radio.wait_for(lambda x: (radio.link.inbox(0) or {}).get("text") == text, timeout=5.0, sections=("dmr_data",),
                       what="the bench's message in the inbox")
    radio.go_home()
    return as_int(v.get("data.inbox_count"), 0)


def skip_mark(kind, reason):
    """pytest.mark.skip with a kind, for marks added at collection."""
    import pytest
    return pytest.mark.skip(reason=skip_reason(kind, reason))  # hil-skip: the helper


def skip_if(condition, kind, reason):
    """pytest.mark.skipif with a kind."""
    import pytest
    return pytest.mark.skipif(condition, reason=skip_reason(kind, reason))  # hil-skip: the helper


def skip_kind(skipped):
    """The kind of a skip: from a skip exception, a test report or its longrepr, or the reason text. None for a skip
    without one (pytest's own, or a plugin's)."""
    kind = getattr(skipped, "kind", None)
    if kind in SKIP_KINDS:
        return kind
    text = getattr(skipped, "longrepr", skipped)
    if isinstance(text, tuple) and len(text) == 3:         # a skipped report's longrepr: (path, line, reason)
        text = text[2]
    text = str(getattr(text, "msg", text))
    if text.startswith("Skipped: "):
        text = text[len("Skipped: "):]
    if text.startswith("["):
        kind = text[1:text.find("]")]
        if kind in SKIP_KINDS:
            return kind
    return None


# ── boards and their HIL expectations ───────────────────────────────────────
# The one place the HIL tests read board data, all of it from the board registry: the debug link names from
# tools/rfoundry's registry.json (any Python 3), a board's own tables ([hil], [cps]) from tools/boards.py, which
# needs Python 3.11 (tools/rfoundry_python.sh finds one).

# board.toml [hil] keys (tools/boards.py BOARD_SCHEMA; all optional, a check whose key a board lacks skips): display
# (VERSION display=), features (VERSION features the build must have), no_features (ones it must not), flash_jedec
# (accepted data flash JEDEC ids), calibration (true: the diagnostics show the factory calibration), battery_mv
# ([low, high] a sane reading lies in), supply_mv (the same for a radio that measures its DC input instead), codec
# (accepted stock codec versions), limits (a test's pass limit this radio is held to instead of the default, by name,
# with the reason: tools/boards.py HIL_LIMITS)
HIL_KEYS = ("display", "features", "no_features", "flash_jedec", "calibration", "battery_mv", "supply_mv", "codec",
            "limits")
_ENTRIES = {}


def _registry():
    sys.path.insert(0, os.path.join(ROOT, "tools", "rfoundry"))
    from rfoundry import boards
    return boards


def board_names():
    """boards/<id> -> the board names VERSION can report (the registry's debug link names)."""
    return {b.id: set(b.debuglink_names) for b in _registry().BOARDS.values()}


def board_id(name):
    """The boards/<id> a VERSION board name means, or None."""
    b = _registry().from_debuglink_name(name or "")
    return b.id if b else None


def board_entry(board):
    """A board's registry entry (tools/boards.py get BOARD: board.toml and what is derived), {} for no board."""
    if not board:
        return {}
    if board not in _ENTRIES:
        import subprocess
        py = subprocess.run(["sh", os.path.join(ROOT, "tools", "rfoundry_python.sh")], capture_output=True, text=True)
        if py.returncode != 0:
            raise RuntimeError(py.stderr.strip())
        r = subprocess.run([py.stdout.strip(), os.path.join(ROOT, "tools", "boards.py"), "get", board],
                           capture_output=True, text=True, cwd=ROOT)
        if r.returncode != 0:
            raise RuntimeError(f"tools/boards.py get {board}: {r.stderr.strip()}")
        _ENTRIES[board] = json.loads(r.stdout)
    return _ENTRIES[board]


def board_hil(board):
    """A board's HIL expectations (board.toml [hil]), {} for none."""
    return dict(board_entry(board).get("hil", {}))


# ── diagnostics ─────────────────────────────────────────────────────────────

def diag_lines(radio):
    """The radio's diagnostics screen lines (debug link DIAG)."""
    return radio.link.diag()[1]


def find(lines, prefix):
    """The first line that starts with prefix, or None."""
    return next((line for line in lines if line.startswith(prefix)), None)



def power_name_watts(name):
    """A power level's name in watts ("100mW" 0.1, "5W" 5), None for a name without one ("Low")"""
    m = re.fullmatch(r"\s*([0-9.]+)\s*(m?)W\s*", name or "")
    return float(m.group(1)) / (1000 if m.group(2) else 1) if m else None

class Radio:
    """The radio under test, over its debug link."""

    def __init__(self, port=None):
        self.link = DebugLink(port, timeout=1.5)
        self.port = self.link.port
        # A port given by name (--radio-port) is the only one the radio is ever reopened on: on a bench with several
        # radios, any other is someone else's
        self.pinned = port is not None
        self.uid = self._uid(self.link)
        self._version = None
        self._txlim = None      # the firmware has the test TX limit (tx_gate); None: not asked yet
        self._last_shot = 0.0
        self._last_key = 0.0     # when this host last pressed a key (ensure_awake is asked only after a pause)
        self._vfo_found = None   # the VFO settings dmr_vfo found, in memory only (_kept)
        self._bands = None
        self._hil = None         # the HIL zone once set up (hil_zone_ensure)

    @staticmethod
    def _uid(link):
        try:
            return link.chip()["uid"]
        except (DebugLinkError, KeyError, ValueError, struct.error):
            return None

    def reconnect(self, timeout=30.0, what="the restart"):
        """Reopen the debug link after the radio restarted or re-enumerated. Pinned: only on its own port. Otherwise
        also any port found by USB ID whose chip has this radio's UID. A chip with another UID is never taken, on its
        own port name either (a re-enumeration can hand that name to another radio); one that can't say yet (an
        HR_C7000 before its UID is read) only on its own name."""
        self.link.close()       # a second open of the port is refused by a serial hub, and leaked on a tty
        end = time.monotonic() + timeout
        foreign = set()         # asked once per call: a long wait doesn't keep writing to another session's radio
        while time.monotonic() < end:
            ports = [self.port] if self.pinned else [self.port] + [p for p in find_ports() if p != self.port]
            for port in (p for p in ports if p not in foreign):
                link = None
                try:
                    link = DebugLink(port, timeout=1.5)
                    link.ping()
                    uid = self._uid(link) if self.uid is not None else None
                    if uid is not None and uid != self.uid or uid is None and port != self.port:
                        link.close()
                        if uid is not None:
                            foreign.add(port)
                        continue
                    self.link, self.port = link, port
                    # The UI drops keys pressed during its start-up splash (ui.screen reads home already): wait for
                    # its first draw, so a test's first key after a restart counts
                    while as_int(link.view(["link"]).get("ui.draws"), 1) == 0 and time.monotonic() < end + 10:
                        time.sleep(0.2)
                    return
                except (DebugLinkError, OSError):
                    # A serial hub takes one client per port: a link left open would lock out every later try.
                    if link is not None:
                        link.close()
            time.sleep(0.5)
        raise AssertionError(f"the radio did not come back after {what}")

    def serial_back(self, timeout, what="the switch back to the serial port"):
        """After a USB personality switch: True once this radio answers on a serial port again (radio.link reopened,
        as reconnect() does), False after timeout. It doesn't raise, so a test's cleanup can try the network first."""
        try:
            self.reconnect(timeout, what)
            return True
        except AssertionError:
            return False

    def close(self):
        self.link.close()

    def tx_gate(self, may_transmit):
        """Layer 2 of the TX guard (README.md, "Transmit frequencies"): the firmware's test TX limit (RAM only, so a
        restart clears it; the TX inhibit setting, which the radio saves, is left alone). A test that may transmit
        gets the run's transmit frequencies (hil_config.run_tx_mhz), any other test every transmission blocked, so
        what the radio sends by itself (data replies, registration, beacons, roaming probes) can't go out either. The
        firmware sets it before it answers. False: firmware without the limit (no txlim in the core view)."""
        import hil_config
        if self._txlim is None and getattr(self.link, "air", False):
            # Over the air (debuglink.md 7.3) the radio takes reads and detours only: the limit can't be set, so the
            # request check (layer 1) guards each detour's keying alone, and every write a test makes is refused
            print("rfoundry-hil: debug link over the air: the test TX limit can't be set; only the request check "
                  "guards TX")
            self._txlim = False
        if self._txlim is None:
            self._txlim = "txlim" in self.view(["core"])
            if not self._txlim:
                print("rfoundry-hil: firmware without the test TX limit (RADIO op 35): only the request check guards TX")
        if not self._txlim:
            return False
        mhz = hil_config.run_tx_mhz() if may_transmit else []
        self.link.tx_limit(block=not mhz, mhz=mhz)
        return True

    def tx_gate_end(self):
        """The test TX limit off at the end of the run, as a restart leaves it"""
        if self._txlim:
            self.link.tx_limit()

    @contextlib.contextmanager
    def released(self):
        """Close the port for the duration (another tool opens it, e.g. an MMDVM client), then reopen it."""
        self.link.close()
        closed = self.link
        try:
            yield self.port
        finally:
            if self.link is closed:         # else a serial_back() inside already reopened it
                for _ in range(20):
                    try:
                        self.link = DebugLink(self.port, timeout=1.5)
                        break
                    except DebugLinkError:
                        time.sleep(0.25)
                # The port re-enumerated meanwhile and its name is another radio's now: find ours
                if self.link is not closed and self.uid is not None and self._uid(self.link) not in (None, self.uid):
                    self.serial_back(10, "the port's release")

    # ── reading ──
    def ping(self):
        return self.link.ping()

    def version(self, fresh=False):
        if self._version is None or fresh:
            self._version = self.link.version()
        return self._version

    def features(self):
        return set(self.version().get("features", "").split(","))

    def view(self, sections=None):
        return self.link.view(sections)

    def core(self):
        return self.link.view(["core"])

    def screen(self):
        return self.link.view(["link"]).get("ui.screen")

    DMR_CALL_COUNTERS = ("call.rc_", "call.rx_end_", "call.rx_ts_dropped", "call.rx_cc_dropped", "call.rx_lc_taken")

    def counters(self):
        """(firmware ms, flat dict of every counter): the diagnostics lines (modem.*, call.*, voice.*, audio.*), the
        dmr_stats view with full names (call.rx_calls, voice.rx_frames, ...), the call filter and end counters and the
        reverse channel counters (call.rx_ts_dropped, call.rx_end_*, call.rc_*, ...) and the hotspot counters (hs.*)"""
        ms, lines = self.link.diag()
        out = parse_counters(lines)
        for k, v in self.link.view(["dmr_stats", "hotspot"]).items():
            n = as_int(v)
            if n is not None and k != "ms":
                out[k] = n
        # The filter, call end and reverse channel counters sit in dmr_call (dmr_stats fills a reply). Without them a
        # delta of call.rx_ts_dropped read 0 whatever the radio dropped
        for k, v in self.link.view(["dmr_call"]).items():
            n = as_int(v)
            if n is not None and k.startswith(self.DMR_CALL_COUNTERS):
                out[k] = n
        return ms, out

    def reset_counters(self):
        return self.link.reset()

    @contextlib.contextmanager
    def voice_copy(self):
        """Proof of DMR voice for the block, on every radio; yields the counter of the voice frames played. A radio
        whose MCU decodes the voice counts them as they leave the decoder (voice.rx_frames, their loudness in
        voice.rx_peak). One whose modem plays the voice itself counts bursts whether voice comes or not, so its modem
        copies the frames it demodulated (the voice_copy setting, debuglink.md 3.8) into voice.rx_in. A modem that
        decodes none of a call still hands over frames at the full rate, the same one again and again: only the new
        ones, less voice.rx_repeats and voice.rx_bad (past correction), prove voice, and the speech sent must not be a tone or silence. They prove what the
        modem had for its decoder, not what the decoder or the speaker did"""
        v = self.view(["dmr"])
        if v.get("dmr.modem_voice") != "1":
            if v.get("dmr.codec") != "1":
                skip("not_built", "no vocoder merged in this firmware (dmr.codec=0): DMR voice plays nothing")
            yield "voice.rx_frames"
            return
        assert "dmr.voice_copy" in v, "the modem plays the voice, and this firmware has no voice copy to check it with"
        try:
            self._voice_copy_set(True)
            yield "voice.rx_in"
        finally:
            self._voice_copy_set(False)

    def _voice_copy_set(self, on):
        self._req_until(lambda: self.link.setting("voice_copy", int(on)),
                        lambda x: x.get("dmr.voice_copy") == ("1" if on else "0"), "the modem's voice copy " +
                        ("on" if on else "off"), sections=("dmr",))

    def voice_copy_left(self):
        """Turn off a voice copy that a run cut short left on: the radio's own calls carry no speech with it. True
        when there was one"""
        left = self.view(["dmr"]).get("dmr.voice_copy") == "1"
        if left:
            self._voice_copy_set(False)
        return left

    def data_view(self):
        """The dmr_data and dmr_data_stats view sections, numbers as ints (state names stay strings)."""
        out = {}
        for k, v in self.link.view(["dmr_data", "dmr_data_stats"]).items():
            n = as_int(v)
            out[k] = n if n is not None else v
        return out

    def log(self):
        return self.link.log()

    # Every screenshot chunk freezes the UI's redraws for SHOT_HOLD_MS (core/debuglink/debuglink.c), so the capture
    # is one frame. A key pressed within that time after a capture changes the UI state (ui.screen) at once, but the
    # new screen is only drawn when the hold lapses: a second capture taken right away reads the old frame again (and
    # extends the hold). Captures meant to show a new screen wait the hold out first (fresh=True, the default).
    SHOT_HOLD_S = 1.0

    def screenshot(self, tries=4, fresh=True):
        """(info, bytes, stable) of the frame buffer. fresh: wait until the previous capture's redraw hold has lapsed
        and the UI has had a frame to redraw, so the capture shows the current screen."""
        if fresh:
            wait = self._last_shot + self.SHOT_HOLD_S + 0.15 - time.monotonic()
            if wait > 0:
                time.sleep(wait)
        try:
            return self.link.screenshot(tries)
        finally:
            self._last_shot = time.monotonic()

    def shot_until(self, pred, timeout=4.0, what="screen"):
        """Capture until pred(data) is true (and the frame is not blank); returns (info, data). The UI draws a new
        screen up to a frame after its state changed, and a capture can catch a redraw half done, so a single
        capture right after a key is not a reliable picture of the new screen. AssertionError on time-out."""
        end = time.monotonic() + timeout
        while True:
            info, data, stable = self.screenshot()
            if stable and any(data) and pred(data):
                return info, data
            if time.monotonic() > end:
                raise AssertionError(f"timed out after {timeout} s waiting for {what} in the screenshot "
                                     f"(stable {stable}, blank {not any(data)})")

    def save_screenshot(self, path, scale=2, data=None, info=None):
        if data is None:
            info, data, _ = self.screenshot()
        w, h, rows = to_rgb(info, data)
        write_png(path, w, h, rows, scale)
        return path

    def wait_for(self, pred, timeout=3.0, interval=0.1, sections=("core",), what="condition", quiet_s=0.0):
        """Poll the view until pred(view) is true; returns that view. AssertionError with the last view if not.
        quiet_s: while the radio keys up for that long (a CW ID), unanswered requests for up to that many seconds."""
        end = time.monotonic() + timeout
        v = {}
        missed = None   # when the first unanswered request in a row was sent
        while True:
            sent = time.monotonic()
            try:
                v = self.link.view(list(sections))
            except DebugLinkError as e:
                # One unanswered request is no fault: a key-up or burst can disturb a cable line shared with the PTT
                # (docs/spec/gotchas.md 2.13). A second in a row (or quiet_s of them) is a radio that stopped answering
                if e.status is not None or (missed is not None and sent - missed >= quiet_s):
                    raise
                if missed is None:
                    missed = sent
                continue
            missed = None
            if pred(v):
                return v
            if time.monotonic() > end:
                raise AssertionError(f"timed out after {timeout} s waiting for {what}; last view: "
                                     f"{ {k: v[k] for k in list(v)[:40]} }")
            time.sleep(interval)

    # ── keys ──
    def ensure_awake(self):
        """The UI drops the first key after the backlight went off: wake it first when the radio has been idle."""
        idle = as_int(self.link.view(["link"]).get("input.idle_ms"), 0)
        if idle > 20000:
            self.link.wake()
            time.sleep(1.2)

    def press(self, name, gesture=PRESS, value=0, settle=0.15):
        # A pause long enough for the backlight to go off (a screenshot of a large screen takes over 30 s at 115200
        # baud) would let the UI eat this key: ask whether it needs waking, after a pause only, so a sequence stays fast
        if time.monotonic() - self._last_key > 15:
            self.ensure_awake()
        self.link.key(name, gesture, value)
        self.link.wait_keys_idle()
        self._last_key = time.monotonic()
        time.sleep(settle)

    def long_press(self, name):
        self.press(name, LONG)

    def bands(self):
        """The radio's bands, "lo-hi,..." in Hz: board.bands, or the core section's bands before view 7. None: neither"""
        if self._bands is None:     # fixed for the firmware: asked once
            self._bands = self.link.view(["board"]).get("board.bands") or self.core().get("bands") or ""
        return self._bands or None

    def in_band(self, hz):
        """True if hz is inside one of the radio's bands (board view board.bands=, core bands= before view 7).
        Firmware without the key: True."""
        bands = self.bands()
        if bands is None:
            return True
        for r in filter(None, bands.split(",")):
            lo, _, hi = r.partition("-")
            if int(lo) <= hz <= int(hi):
                return True
        return False

    def skip_out_of_band(self, hz, note=""):
        """Skip the test (no_hw) when hz is outside the radio's bands. note: put before the reason"""
        if not self.in_band(hz):
            skip("no_hw", f"{note}{hz / 1e6:.4f} MHz is outside the radio's bands ({self.bands()})")

    def unlock_key(self, v=None):
        """The key held to unlock: "quick", "back" or "none" (a key map with neither; auto lock never locks it). Firmware
        without ui.unlock_key: "quick"."""
        v = v if v is not None else self.link.view(["link"])
        return v.get("ui.unlock_key", "quick")

    def unlock(self):
        """Unlock the keys if they are locked. With no unlock key on the radio a long Back still unlocks: the keys come
        from the debug link, which isn't held to the key map."""
        v = self.link.view(["link"])
        if v.get("ui.locked") != "1":
            return
        self.long_press("quick" if self.unlock_key(v) == "quick" else "back")
        self.wait_for(lambda v: v.get("ui.locked") == "0", sections=("link",), what="keys unlocked")

    def go_home(self):
        self.ensure_awake()
        # auto lock locks the keys while the radio sits idle; a locked radio ignores every other key
        self.unlock()
        # The zone editor's screens go five deep below Home (menu, zones, zone, channel actions, a picker), so a test cut
        # short there leaves more than a few screens; each press is waited on, so a slow one isn't pressed again
        for _ in range(8):
            s = self.screen()
            if s in ("home", "hotspot"):
                return s
            # an emergency call or alarm heard raises this screen; only OK acknowledges and leaves it
            self.press("ok" if s == "emergency" else "back")
            end = time.monotonic() + 1.0
            while self.screen() == s and time.monotonic() < end:
                time.sleep(0.05)
        raise AssertionError(f"could not get to the Home screen (screen {self.screen()})")

    def auto_lock_off(self):
        """Settings > Key lock > Auto lock back to Off (it cycles Off, 30 s, 60 s, 300 s). The session does this before
        the first test: a run cut short inside test_auto_lock leaves it on, and a radio that locks its keys after 30 s
        fails every UI test after it. Returns True when it had to change it."""
        if as_int(self.view(["storage"]).get("settings.auto_lock_s"), 0) == 0:
            return False
        self.go_home()
        for k in ("ok", "7", "9"):
            self.press(k)
        for _ in range(4):
            if self.view(["storage"]).get("settings.auto_lock_s") == "0":
                break
            self.press("ok")
        self.press("back", LONG)
        self.wait_for(lambda v: v.get("settings.auto_lock_s") == "0", sections=("storage",), what="auto lock off")
        self.go_home()
        return True


    @contextlib.contextmanager
    def debuglink_privacy(self):
        """Around a test that loads a privacy key over the debug link (dmr_privacy): the radio core writes the key in
        use back to privacy slot 1, and "off" leaves it in the slot (radio_sm.c, settings write-back), so a slot that
        was empty is emptied again afterwards (Settings > Privacy > Key type steps Motorola, Anytone, Off). Without
        this, test_privacy_key_entry later finds a key it won't overwrite."""
        before = self.view(["storage"]).get("settings.privacy_type")
        try:
            yield
        finally:
            self.link.dmr_privacy("off")
            if before == "0":
                self.privacy_slot_off()

    def privacy_slot_off(self):
        """Privacy slot 1's key type to Off from the menu, which removes its key (each OK on the row steps the type
        once). Returns True when it had to change it."""
        if self.view(["storage"]).get("settings.privacy_type") in (None, "0"):
            return False
        self.go_home()
        for k in ("ok", "7", "4"):
            self.press(k)
        for _ in range(3):
            if self.view(["storage"]).get("settings.privacy_type") == "0":
                break
            self.press("ok")
        self.press("back", LONG)
        self.wait_for(lambda v: v.get("settings.privacy_type") == "0", sections=("storage",), what="privacy slot off")
        self.go_home()
        return True

    def language_english(self):
        """Settings > Display > Language back to English. The tests match the English text the debug link reports
        (screens, toasts, banners), so a radio left in another language fails them as if the firmware were wrong. The
        session does this before the first test. Returns the language it found when it had to change it, else None
        (firmware without languages has no settings.lang)."""
        lang = self.view(["storage"]).get("settings.lang")
        if lang in (None, "en"):
            return None
        self.go_home()
        for k in ("ok", "7", "2", "up", "ok"):  # Language is the Display group's last row
            self.press(k)
        self.wait_for(lambda v: v.get("ui.screen") == "language", sections=("link",), what="the Language screen")
        for _ in range(16):  # English is the list's first row
            if as_int(self.view(["link"]).get("ui.focus"), 0) == 0:
                break
            self.press("up")
        self.press("ok")
        self.wait_for(lambda v: v.get("settings.lang") == "en", sections=("storage",), what="language English")
        self.go_home()
        return lang

    def ptt_for(self, seconds):
        try:
            self.link.ptt_for(seconds)
        except DebugLinkError:          # a key-up can disturb a cable line shared with the PTT and lose the reply: it is
            time.sleep(seconds + 0.5)   # keyed anyway, and asking again would be lost too. The caller checks what went out

    # ── radio state: every test leaves the radio as it found it ──
    def snapshot(self):
        v = self.view(["core", "dmr"])
        return {k: v.get(k) for k in ("vfo", "zone_index", "zone_pos", "rx_hz", "tx_hz", "power", "temp", "squelch",
                                      "monitor", "channel_number", "hotspot", "mode", "dmr.cc", "dmr.ts",
                                      "dmr.target_id", "dmr.target_private")}

    def _req_until(self, action, pred, what, timeout=6.0, sections=("core",)):
        """Send the request until pred holds. Right after a TX or an emergency the radio can take a zone or VFO
        request without acting on it, so one send is not enough. Every request sent here is idempotent."""
        end = time.monotonic() + timeout
        while True:
            action()
            try:
                return self.wait_for(pred, min(1.5, max(0.1, end - time.monotonic())), sections=sections, what=what)
            except AssertionError:
                if time.monotonic() >= end:
                    raise

    def restore(self, snap):
        """Put back what snapshot() saw: monitor, zone, VFO or channel position, temporary changes, power and squelch;
        in the VFO also its mode, and in a DMR VFO its color code, slot and talk target, each only when it differs.
        The VFO's own frequency is not known while on a channel; tests that change it restore it themselves
        (vfo_session)."""
        L = self.link
        cur = self.core()
        if cur.get("monitor") != snap["monitor"]:
            L.monitor(snap["monitor"] == "1")
        if cur.get("hotspot") == "1" and snap["hotspot"] != "1":
            L.hotspot_exit()
            self.wait_for(lambda v: v.get("hostlink") == "idle", 25, sections=("hotspot",), what="hotspot exit")
        if cur.get("zone_index") != snap["zone_index"]:
            self._req_until(lambda: L.zone(int(snap["zone_index"])),
                            lambda v: v.get("zone_index") == snap["zone_index"], "zone restored")
        if snap["vfo"] == "1":
            self._restore_vfo(snap)
        else:
            if self.core().get("vfo") != "0":
                self._req_until(lambda: L.vfo(False), lambda v: v.get("vfo") == "0", "VFO off")
            if self.core().get("zone_pos") != snap["zone_pos"]:
                self._req_until(lambda: L.zone_pos(int(snap["zone_pos"])),
                                lambda v: v.get("zone_pos") == snap["zone_pos"], "channel restored")
        cur = self.core()
        # The power and squelch steps below put those two back as temporary changes, so a snapshot holding only
        # them (a run at the lowest power is temp 0x01) still clears what the test added, such as the mode
        before, now = _temp_bits(snap["temp"]), _temp_bits(cur.get("temp"))
        if now != before and not before & ~TEMP_STEPPED:
            self._req_until(L.clear_temporary, lambda v: v.get("temp") in ("0x00", "0"), "temporary changes undone")
            cur = self.core()
        self._step_to("power", L.power_step, snap["power"], int(cur.get("power_count") or 9), wraps=True)
        self._step_to("squelch", L.squelch_step, snap["squelch"], 10, wraps=False)

    def _restore_vfo(self, snap):
        """The VFO as snapshot() saw it: frequency and mode, and in DMR the color code, slot and talk target (a DMR test
        leaves the VFO in DMR on its test channel). One view read when nothing changed"""
        L = self.link
        dmr = snap.get("mode") == "dmr"
        secs = ("core", "dmr") if dmr else ("core",)
        v = self.view(list(secs))
        if v.get("vfo") != "1":
            v = self._req_until(lambda: L.vfo(True), lambda x: x.get("vfo") == "1", "VFO on", sections=secs)
        want = (snap["rx_hz"], snap.get("tx_hz"))
        if (v.get("rx_hz"), v.get("tx_hz")) != want:
            v = self._req_until(lambda: L.vfo_set(int(want[0]), None if want[1] is None else int(want[1])),
                                lambda x: (x.get("rx_hz"), x.get("tx_hz")) == want, "VFO frequency restored",
                                sections=secs)
        if snap.get("mode") and v.get("mode") != snap["mode"]:
            v = self._req_until(lambda: L.dmr_fields(mode=snap["mode"]), lambda x: x.get("mode") == snap["mode"],
                                "VFO mode restored", sections=secs)
        if not dmr:
            return
        cc, ts = as_int(snap.get("dmr.cc")), as_int(snap.get("dmr.ts"))
        if cc is not None and 0 <= cc <= 15 and ts in (1, 2) and \
                (v.get("dmr.cc"), v.get("dmr.ts")) != (snap["dmr.cc"], snap["dmr.ts"]):
            v = self._req_until(lambda: L.dmr_fields(cc=cc, ts=ts),
                                lambda x: (x.get("dmr.cc"), x.get("dmr.ts")) == (snap["dmr.cc"], snap["dmr.ts"]),
                                "VFO color code and slot restored", sections=secs)
        target = as_int(snap.get("dmr.target_id"))
        want = (snap.get("dmr.target_id"), snap.get("dmr.target_private"))
        if target and (v.get("dmr.target_id"), v.get("dmr.target_private")) != want:
            self._req_until(lambda: L.dmr_target(target, private=want[1] == "1"),
                            lambda x: (x.get("dmr.target_id"), x.get("dmr.target_private")) == want,
                            "VFO talk target restored", sections=("dmr",))

    def _step_to(self, key, step, target, limit, wraps):
        for _ in range(limit + 1):
            cur = self.core().get(key)
            if cur == target or target is None:
                return
            d = 1 if wraps or int(cur) < int(target) else -1
            step(d)
            time.sleep(0.08)
        raise AssertionError(f"could not restore {key} to {target} (now {self.core().get(key)})")

    def bench_tx_level(self):
        """The power level on-air tests key at: 0, the lowest, or with --radio-tx-watts the lowest level whose name
        (the core view's power_names, at the channel's transmit frequency) reads at least that many watts. A radio
        whose names hold no power, or firmware without power_names, stays at the lowest."""
        import hil_config
        want = hil_config.CONFIG.getoption("--radio-tx-watts") if hil_config.CONFIG is not None else None
        names = self.core().get("power_names", "")
        if not want or not names:
            return 0
        names = names.split("/")
        for i, n in enumerate(names):
            w = power_name_watts(n)
            if w is None:
                return 0
            if w >= want * 0.999:
                return i
        return len(names) - 1

    def hotspot_rf_level(self):
        """The MMDVM RF level (SET_FREQ / SET_CONFIG, 0-255) that gives bench_tx_level(): the smallest the radio
        maps to it (radio_sm_hotspot_power spreads 0-254 over the power levels, rounding; 255 keeps the radio's own)"""
        level, n = self.bench_tx_level(), int(self.core().get("power_count") or 1)
        if level == 0 or n < 2:
            return 0
        return max(0, -(-(level * 255 - 127) // (n - 1)))

    def lowest_power(self, absolute=False):
        """Step the power level to bench_tx_level(), the lowest unless --radio-tx-watts asks for more (a temporary
        change; restore() puts it back). absolute: the lowest whatever the option (a ham frequency)."""
        target = 0 if absolute else self.bench_tx_level()
        for _ in range(int(self.core().get("power_count") or 9) + 1):
            cur = int(self.core().get("power") or 0)
            if cur == target:
                return
            self.link.power_step(1 if cur < target else -1)
            time.sleep(0.08)
        raise AssertionError(f"could not reach power level {target} (now {self.core().get('power')})")

    @contextlib.contextmanager
    def vfo_session(self):
        """Enter the FM VFO with no RX or TX tone, yield its frequency, put the VFO's frequency, mode and tones back
        afterwards (restore() does the rest). The VFO's mode and tones are kept settings: a run cut short in a DMR VFO
        test leaves it DMR, and a tone left on it (a run cut short in a tone test, or set by hand) keeps the squelch
        shut on every untoned bench signal."""
        if "VFO" not in self.features():
            skip("not_built", "built without the VFO")     # a radio with no keypad or display (BOARD_UNSUPPORTED)
        # self.link, not a copy: a test inside may reopen the port (PPP, a USB switch) and leave the old link closed
        if self.core().get("vfo") != "1":
            self._req_until(lambda: self.link.vfo(True), lambda v: v.get("vfo") == "1", "VFO on")
        hz = int(self.core()["rx_hz"])
        tx = self.core().get("tx_hz")
        mode = self.core().get("mode")
        if mode != "fm":
            self._req_until(lambda: self.link.dmr_fields(mode="fm"), lambda v: v.get("mode") == "fm", "FM VFO")
        ch = self.view(["channel"])
        tones = {1: ch.get("ch.tx_tone", "none:0"), 2: ch.get("ch.rx_tone", "none:0")}     # 1 TX, 2 RX

        def set_tones(want):
            for which, t in want.items():
                kind, value = t.split(":")
                self.link.tone(which, kind, int(value))
            self.wait_for(lambda v: v.get("ch.tx_tone") == want[1] and v.get("ch.rx_tone") == want[2],
                          sections=("channel",), what=f"VFO tones TX {want[1]}, RX {want[2]}")
        none = {1: "none:0", 2: "none:0"}
        if tones != none:
            set_tones(none)
        try:
            yield hz
        finally:
            # The tones, frequency and mode are the VFO's: back in it first, after a test that left it for a channel
            if self.core().get("vfo") != "1":
                self._req_until(lambda: self.link.vfo(True), lambda v: v.get("vfo") == "1", "VFO on")
            current = self.view(["channel"])
            if any(current.get(key, "none:0") != tones[which]
                   for which, key in ((1, "ch.tx_tone"), (2, "ch.rx_tone"))):
                if self.core().get("mode") != "fm":     # the radio takes a tone only in FM; the mode goes back below
                    self._req_until(lambda: self.link.dmr_fields(mode="fm"), lambda v: v.get("mode") == "fm", "FM VFO")
                set_tones(tones)
            want = (str(hz), tx)
            if (self.core().get("rx_hz"), self.core().get("tx_hz")) != want:
                self._req_until(lambda: self.link.vfo_set(hz, None if tx is None else int(tx)),
                                lambda v: (v.get("rx_hz"), v.get("tx_hz")) == want, "VFO frequency back")
            if self.core().get("mode") != mode:
                self._req_until(lambda: self.link.dmr_fields(mode=mode), lambda v: v.get("mode") == mode, "VFO mode back")

    @contextlib.contextmanager
    def mode_session(self, hz):
        """The radio on hz, simplex, for a test that sets a digital mode itself (link.dmr_fields): the VFO
        (vfo_session), or on a radio without one the HIL zone's DMR channel, where the mode is a temporary change that
        restore() undoes."""
        hz = int(hz)
        if "VFO" not in self.features():
            self._no_vfo_channel(hz)
            yield
            return
        with self.vfo_session():
            self.link.vfo_set(hz)
            self.wait_for(lambda v: v.get("rx_hz") == str(hz), what="VFO tuned")
            yield

    # ── the DMR VFO: a test's DMR channel without a codeplug channel behind it ──
    def vfo_sfr_clear(self, sections=("channel",)):
        """No SFR role on the VFO, which the radio is in. The role is kept with the VFO's settings: one left behind
        outlives a restart and an update, and the VFO then takes no plain DMR call. Sent until it holds: a radio that is
        transmitting (a repeater role after a call) ignores the request, or its answer is lost. Returns the view of
        sections, which "channel" is one of"""
        end = time.monotonic() + 10.0
        while True:
            try:
                self.link.vfo_sfr_byte(0)
                return self.wait_for(lambda x: x.get("ch.sfr") == "0,0", 1.5, sections=sections,
                                     what="no SFR role on the VFO")
            except (AssertionError, DebugLinkError) as e:
                if getattr(e, "status", None) is not None or time.monotonic() >= end:
                    raise
                time.sleep(0.1)

    def _kept(self, state=None, clear=False):
        """The VFO settings the session found (state keeps them, clear drops them), in memory only: HIL tests save
        nothing of the radio's to disk. A run killed before its end leaves the VFO on the DMR test channel"""
        if clear:
            self._vfo_found = None
        elif state is not None:
            self._vfo_found = state
        else:
            return self._vfo_found
        return None

    def _vfo_put(self, s):
        """Put the VFO's settings s back (frequency, mode, color code, slot, talk target, power): the DMR ones in DMR,
        then the frequency, the mode and the power, each only when it differs. Leaves the radio in the VFO."""
        L = self.link
        if self.core().get("hotspot") == "1":          # a hotspot test's radio takes no VFO request
            L.hotspot_exit()
            self.wait_for(lambda v: v.get("hostlink") == "idle", 25, sections=("hotspot",), what="hotspot exit")
        if self.core().get("vfo") != "1":
            self._req_until(lambda: L.vfo(True), lambda v: v.get("vfo") == "1", "VFO on")
        cc = s["cc"] if s["cc"] is not None and 0 <= s["cc"] <= 15 else None
        ts = s["ts"] if s["ts"] in (1, 2) else None
        v = self.view(["core", "dmr"])
        if v.get("mode") != "dmr" or (cc is not None and v.get("dmr.cc") != str(cc)) or \
                (ts is not None and v.get("dmr.ts") != str(ts)):
            v = self._req_until(lambda: L.dmr_fields(mode="dmr", cc=cc, ts=ts),
                                lambda x: x.get("mode") == "dmr" and (cc is None or x.get("dmr.cc") == str(cc))
                                and (ts is None or x.get("dmr.ts") == str(ts)),
                                "the VFO's color code and slot back", sections=("core", "dmr"))
        want = (str(s["target"]), "1" if s["private"] else "0")
        if s["target"] and (v.get("dmr.target_id"), v.get("dmr.target_private")) != want:
            self._req_until(lambda: L.dmr_target(s["target"], private=s["private"]),
                            lambda x: (x.get("dmr.target_id"), x.get("dmr.target_private")) == want,
                            "the VFO's talk target back", sections=("dmr",))
        want = (str(s["rx_hz"]), str(s["rx_hz"] if s["tx_hz"] is None else s["tx_hz"]))
        if (v.get("rx_hz"), v.get("tx_hz")) != want:
            self._req_until(lambda: L.vfo_set(s["rx_hz"], s["tx_hz"]),
                            lambda x: (x.get("rx_hz"), x.get("tx_hz")) == want, "the VFO's frequency back")
        if s["mode"] and s["mode"] != "dmr":
            self._req_until(lambda: L.dmr_fields(mode=s["mode"]), lambda x: x.get("mode") == s["mode"],
                            "the VFO's mode back")
        if s["power"] is not None and as_int(self.core().get("power")) != s["power"]:
            L.power_level(s["power"])

    def dmr_vfo(self, hz=None, cc=None, ts=None, tg=None, private=False, note=""):
        """Put the radio in the DMR VFO on the rig's DMR test channel: hz (default --dmr-freq), color code cc
        (--dmr-cc, else 1), slot ts (1), talk target tg (--dmr-tg, else 9), a group call unless private. Returns
        (cc, tg, private): the call the bench makes to be heard. Nothing comes from the codeplug, so any codeplug
        will do. A radio without DMR skips (not_built); one without the VFO uses the HIL zone's DMR channel (_dmr_hil).
        note goes before every skip's reason (a marker the run's report looks for).

        One view read when the VFO is set already; a request only for what differs. The VFO's frequency, mode, color
        code, slot, talk target and power are its own kept settings: the first call keeps them in memory, and the radio
        fixture puts them back at the end of the session (a run killed before then leaves the DMR test channel).
        restore() puts the VFO back as each test found it (frequency, mode, color code, slot, talk target). An SFR role
        stored on the VFO is cleared for good."""
        import hil_config
        cfg = hil_config.CONFIG
        if hz is None:
            hz = round(hil_config.rig(cfg, "dmr-freq") * 1e6)
        if cc is None and cfg is not None:
            cc = cfg.getoption("--dmr-cc")
        if tg is None and cfg is not None:
            tg = cfg.getoption("--dmr-tg")
        hz, cc, ts = int(hz), 1 if cc is None else int(cc), int(ts or 1)
        tg = DMR_VFO_TG if tg is None else int(tg)
        feats = self.features()
        if "DMR" not in feats:
            skip("not_built", f"{note}built without DMR")
        self.skip_out_of_band(hz, note)
        if "VFO" not in feats:      # a radio with no keypad or display: the HIL zone's DMR channel instead
            return self._dmr_hil(hz, cc, ts, tg, private, note)
        L = self.link
        v = first = self.view(["core", "dmr", "channel"])
        if v.get("vfo") != "1":
            v = self._req_until(lambda: L.vfo(True), lambda x: x.get("vfo") == "1", "VFO on",
                                sections=("core", "dmr", "channel"))
        if self._kept() is None:
            self._kept({"rx_hz": int(v["rx_hz"]), "tx_hz": as_int(v.get("tx_hz")), "mode": v.get("mode"),
                        "cc": as_int(v.get("ch.color_code")),
                        "ts": as_int(v.get("ch.timeslot")), "power": as_int(v.get("power")),
                        "target": as_int(v.get("dmr.target_id")) if v.get("mode") == "dmr" else None,
                        "private": v.get("dmr.target_private") == "1"})
        if v.get("ch.sfr", "0,0") != "0,0":
            try:
                role = v["ch.sfr"]
                v = self.vfo_sfr_clear(("core", "dmr", "channel"))
                warnings.warn(f"the VFO had an SFR role stored (ch.sfr={role}), left by an earlier run or set by hand: "
                              "cleared")
            except DebugLinkError as e:
                if e.status != ST_UNAVAILABLE:      # built without CONFIG_SFR: the role does nothing there
                    raise
        if (v.get("rx_hz"), v.get("tx_hz")) != (str(hz), str(hz)):      # simplex, whatever split the VFO had
            v = self._req_until(lambda: L.vfo_set(hz), lambda x: (x.get("rx_hz"), x.get("tx_hz")) == (str(hz), str(hz)),
                                f"the VFO on {hz / 1e6} MHz, simplex", sections=("core", "dmr"))
        if (v.get("mode"), v.get("dmr.cc"), v.get("dmr.ts")) != ("dmr", str(cc), str(ts)):
            v = self._req_until(lambda: L.dmr_fields(mode="dmr", cc=cc, ts=ts),
                                lambda x: (x.get("mode"), x.get("dmr.cc"), x.get("dmr.ts")) == ("dmr", str(cc), str(ts)),
                                f"DMR VFO, color code {cc}, slot {ts}", sections=("core", "dmr"))
        kept = self._kept()
        if kept["target"] is None:          # the VFO was FM: its talk target shows in DMR only
            kept["target"], kept["private"] = as_int(v.get("dmr.target_id")), v.get("dmr.target_private") == "1"
            self._kept(kept)
        want = (str(tg), "1" if private else "0")
        if (v.get("dmr.target_id"), v.get("dmr.target_private")) != want:
            v = self._req_until(lambda: L.dmr_target(tg, private=private),
                                lambda x: (x.get("dmr.target_id"), x.get("dmr.target_private")) == want,
                                f"talk target {'private ' if private else 'TG '}{tg}", sections=("core", "dmr"))
        if v is not first or v.get("dmr.active") != "1":   # a change restarts the call stack: on air once it runs
            self.wait_for(lambda x: x.get("dmr.active") == "1" and x.get("dmr.state") == "idle", 3.0, sections=("dmr",),
                          what="the DMR call stack running on the VFO")
        return cc, tg, private

    # Counters a received call moves up to its end (dmr_call_ended): not the ones that tick on their own (interrupts)
    CALL_END_KEYS = ("call.rx_calls", "call.rx_calls_played", "call.rx_voice_bursts", "call.rx_lost_frames",
                     "call.rx_late_entries", "voice.rx_in", "voice.rx_frames", "modem.voice", "modem.headers",
                     "modem.terminators", "modem.crc")

    def _no_vfo_channel(self, hz, note=""):
        """A radio without the VFO on hz: the HIL zone's DMR channel selected (set up here when no test of the session
        declared it). Skips when that channel isn't on hz (it is on --dmr-freq), or the HIL zone can't be made"""
        import hil_config
        import hil_zone
        cfg = hil_config.CONFIG
        if cfg is not None and cfg.getoption("--keep-codeplug"):
            skip("opt_in", f"{note}built without the VFO, and --keep-codeplug keeps out the HIL zone's DMR channel")
        spec = hil_zone.specs(cfg.getoption)["dmr"] if cfg is not None else "needs the run's options"
        if not isinstance(spec, tuple):
            skip("opt_in", f"{note}built without the VFO, and HIL channel 'dmr' {spec}")
        if spec[1] != hz:
            skip("not_built", f"{note}built without the VFO, and the HIL DMR channel is on {spec[1] / 1e6} MHz, not "
                              f"{hz / 1e6}")
        if self._hil is None or "dmr" not in self._hil["pos"]:
            wanted = dict(self._hil["specs"]) if self._hil is not None else {}
            wanted["dmr"] = spec
            self.hil_zone_ensure(wanted)
        self.hil_channel("dmr")

    def _dmr_hil(self, hz, cc, ts, tg, private, note):
        """dmr_vfo on a radio without the VFO: the HIL zone's DMR channel, its color code, slot and talk target set as
        temporary changes where they differ, which restore() undoes"""
        self._no_vfo_channel(hz, note)
        L = self.link
        v = first = self.view(["core", "dmr"])
        if (v.get("dmr.cc"), v.get("dmr.ts")) != (str(cc), str(ts)):
            v = self._req_until(lambda: L.dmr_fields(cc=cc, ts=ts),
                                lambda x: (x.get("dmr.cc"), x.get("dmr.ts")) == (str(cc), str(ts)),
                                f"color code {cc}, slot {ts} on the HIL DMR channel", sections=("core", "dmr"))
        want = (str(tg), "1" if private else "0")
        if (v.get("dmr.target_id"), v.get("dmr.target_private")) != want:
            v = self._req_until(lambda: L.dmr_target(tg, private=private),
                                lambda x: (x.get("dmr.target_id"), x.get("dmr.target_private")) == want,
                                f"talk target {'private ' if private else 'TG '}{tg}", sections=("core", "dmr"))
        if v is not first or v.get("dmr.active") != "1":
            self.wait_for(lambda x: x.get("dmr.active") == "1" and x.get("dmr.state") == "idle", 3.0, sections=("dmr",),
                          what="the DMR call stack running on the HIL DMR channel")
        return cc, tg, private

    def dmr_call_ended(self, keys=None, timeout=5.0):
        """Wait until the radio's DMR receiver is idle again after a bench call (terminator, or the fade of a call sent
        without one), then until the call's counters (keys, default CALL_END_KEYS) read the same twice in a row: the
        voice path and the modem count the call's last frames after the stack's state is idle. No fixed wait. Firmware
        without dmr.state: the counters alone. Returns counters() of the last read"""
        end = time.monotonic() + timeout
        if "dmr.state" in self.view(["dmr"]):
            self.wait_for(lambda x: x.get("dmr.state") == "idle", timeout, sections=("dmr",),
                          what="the DMR call ended in the radio")
        keys = self.CALL_END_KEYS if keys is None else keys
        pick = (lambda c: {k: c.get(k) for k in keys})
        _, last = self.counters()
        while True:
            time.sleep(0.05)
            _, now = self.counters()
            if pick(now) == pick(last) or time.monotonic() >= end:
                return now
            last = now

    def dmr_vfo_put_back(self):
        """The VFO's own settings as the session found them (dmr_vfo kept them), put back by the radio fixture at the
        end of the session. Returns True when it had to."""
        s = self._kept()
        if s is None:
            return False
        was_vfo = self.core().get("vfo") == "1"
        self._vfo_put(s)
        if not was_vfo:
            self._req_until(lambda: self.link.vfo(False), lambda v: v.get("vfo") == "0", "VFO off")
        self._kept(clear=True)
        return True

    # ── the HIL zone: stored channels for the tests about channels (hil_zone.py) ──
    def hil_zone_ensure(self, wanted):
        """Make the codeplug's HIL zone hold the channels wanted ({key: spec}, hil_zone.specs): one read of the channel
        and zone records over the fast codeplug protocol, and a write of only the blocks that changed (none when an
        earlier run left them in place). Skips without the protocol or a stored codeplug. Returns the blocks written."""
        import cps_client
        import cps_fast
        import hil_zone
        if "CPS_FAST" not in self.features():
            skip("not_built", "built without CONFIG_CPS_FAST: the HIL zone is written through it")
        src = self.view(["storage"]).get("codeplug.source")
        if src not in (None, "open-firmware"):
            skip("state", f"the radio has no stored codeplug (codeplug.source={src}): no HIL zone to add")
        t = time.monotonic()
        with self.released() as port:
            link = cps_fast.open_link(port=port, timeout=3.0)
            try:
                end = link.info()["end"]
                regions = [(s, min(e, end)) for s, e in sorted(hil_zone.REGIONS + [cps_client.SETTINGS_AREA])
                           if s < end]
                img = link.read_image(regions)
                before = bytes(img)
                gone = hil_zone.leftovers(img)      # a run stopped inside Radio.hil_edit
                if gone:
                    print("rfoundry-hil: removed what a stopped run left: " + ", ".join(gone))
                try:
                    slot, pos = hil_zone.plan(img, wanted, end)
                except hil_zone.PlanError as e:
                    skip("state", f"no HIL zone: {e}")
                blocks = 0
                if bytes(img) != before:
                    if not link.info()["writable"]:
                        skip("state", "the HIL zone needs a write and the codeplug can't be written now (INFO)")
                    blocks, _ = link.write_image(img, regions, cache=bytearray(before))
            finally:
                link.close()
        self._hil = {"index": hil_zone.zone_index(img, slot), "pos": pos, "specs": dict(wanted), "blocks": blocks}
        print(f"rfoundry-hil: HIL zone in slot {slot} (zone {self._hil['index']}), channels "
              f"{', '.join(f'{k}@{p}' for k, p in pos.items())}: {blocks} blocks written, "
              f"{time.monotonic() - t:.1f} s")
        return blocks

    def _fast(self, job):
        """job(link, regions) over the fast codeplug protocol (the debug link released meanwhile); regions: the HIL
        zone's records and the codeplug settings area, inside the codeplug's end"""
        import cps_client
        import cps_fast
        import hil_zone
        if "CPS_FAST" not in self.features():
            skip("not_built", "built without CONFIG_CPS_FAST: the tests' codeplug edits go through it")
        with self.released() as port:
            link = cps_fast.open_link(port=port, timeout=3.0)
            try:
                end = link.info()["end"]
                regions = [(s, min(e, end)) for s, e in sorted(hil_zone.REGIONS + [cps_client.SETTINGS_AREA])
                           if s < end]
                return job(link, regions)
            finally:
                link.close()

    def codeplug_read(self):
        """The channel and zone records and the settings area, read once over the fast codeplug protocol, in memory
        (never saved)"""
        return self._fast(lambda link, regions: link.read_image(regions))

    @contextlib.contextmanager
    def hil_edit(self, edit):
        """A codeplug edit for one test, in the harness's own entries only: edit(image) changes the HIL zone's
        channels, their tags, or scratch channels and zones it adds in free records (hil_zone's harness names), and
        settings area entries it adds. Anything of the user's it would change fails the test before a write
        (hil_zone.check_edit). Written over the fast codeplug protocol (the blocks that differ) and verified; yields
        (before, edited). Afterwards, and after a write that failed or didn't verify, the edit is taken back from what
        the radio holds then (hil_zone.undo). Nothing is saved: the user's entries never need restoring."""
        import hil_zone
        t = time.monotonic()
        state = {}

        def write(link, regions):
            before = link.read_image(regions)
            edited = bytearray(before)
            edit(edited)
            outside = [i for i in range(0, len(edited), 4096) if edited[i:i + 4096] != before[i:i + 4096]
                       and not all(any(s <= j < e for s, e in regions)
                                   for j in range(i, i + 4096) if edited[j] != before[j])]
            assert not outside, f"the edit changes bytes outside the codeplug's records, in the 4 KiB at {outside[0]:#x}"
            problems = hil_zone.check_edit(before, edited)
            assert not problems, "the test's codeplug edit reaches the user's entries: " + "; ".join(problems[:5])
            assert edited != before, "the edit changes nothing"
            # From here on the undo runs, whatever happens: a write cut short leaves part of the edit on the radio
            state.update(before=bytes(before), edited=bytes(edited), regions=regions, blocks=0)
            state["blocks"], _ = link.write_image(edited, regions, cache=bytearray(before))
            bad = link.verify(edited, regions)
            assert not bad, f"the edit didn't take at blocks {[hex(a) for a in bad]}"
        try:
            self._fast(write)
            state["t_write"] = time.monotonic() - t
            yield state["before"], bytearray(state["edited"])
        finally:
            if "edited" in state:           # else refused before any write
                self._hil_edit_back(state)

    def _hil_edit_back(self, state):
        """Radio.hil_edit's undo"""
        import hil_zone

        def back(link, regions):
            now = link.read_image(regions, cache=bytearray(state["edited"]))   # only the blocks that moved
            out = hil_zone.undo(now, state["before"], state["edited"])
            n = 0
            if out != now:
                n, _ = link.write_image(out, regions, cache=bytearray(now))
                bad = link.verify(out, regions)
                assert not bad, f"the edit wasn't taken back at blocks {[hex(a) for a in bad]}"
            return n
        t = time.monotonic()
        n = self._fast(back)
        print(f"rfoundry-hil: codeplug edit in HIL entries: {state['blocks']} blocks written in "
              f"{state.get('t_write', 0):.1f} s, {n} put back in {time.monotonic() - t:.1f} s")

    @contextlib.contextmanager
    def hil_taken_back(self):
        """For a test in which the radio itself adds HIL entries to its codeplug (a zone share import of the HIL zone):
        yields the records read before, in memory. Afterwards everything the radio changed is taken back, after a
        check that only entries named "HIL ..." changed (hil_zone.check_edit). Anything else fails the test and is
        left as the radio wrote it, for the user to see."""
        import hil_zone
        before = self.codeplug_read()
        try:
            yield before
        finally:
            def back(link, regions):
                now = link.read_image(regions, cache=bytearray(before))
                problems = hil_zone.check_edit(before, now)
                if problems:
                    return problems
                if now != before:
                    out = hil_zone.undo(now, before, now)
                    link.write_image(out, regions, cache=now)
                    bad = link.verify(out, regions)
                    assert not bad, f"the HIL entries weren't taken back at blocks {[hex(a) for a in bad]}"
                return []
            problems = self._fast(back)
            assert not problems, "the radio changed entries of the user's codeplug: " + "; ".join(problems[:5])

    def hil_channel(self, key):
        """Select the HIL zone's channel key (a test marked hil_channels(key, ...)) directly, no search. Returns its
        position in the zone (the HIL zone is then the current zone)."""
        hil = getattr(self, "_hil", None)
        if hil is None or key not in hil["pos"]:
            raise AssertionError(f"HIL channel {key!r} not set up: mark the test @pytest.mark.hil_channels({key!r})")
        import hil_zone
        L = self.link
        z, pos = hil["index"], hil["pos"][key]
        v = self.leave_vfo()
        if v.get("zone_index") != str(z):
            v = self._req_until(lambda: L.zone(z), lambda x: x.get("zone_index") == str(z), f"zone {z} (HIL)")
        if v.get("zone_pos") != str(pos):
            v = self._req_until(lambda: L.zone_pos(pos), lambda x: x.get("zone_pos") == str(pos), f"HIL position {pos}")
        name, rx, _, dmr = hil["specs"][key][:4]
        if v.get("zone_name") != hil_zone.ZONE_NAME or v.get("rx_hz") != str(rx) or v.get("mode") != ("dmr" if dmr else "fm"):
            raise AssertionError(f"the HIL zone's position {pos} is {v.get('zone_name')!r} {v.get('channel_name')!r} "
                                 f"{v.get('rx_hz')} Hz {v.get('mode')}, not {name} on {rx} Hz: the codeplug changed "
                                 "during the run, or a channel tag (codeplug key) changes its mode")
        return pos

    def leave_vfo(self):
        """Put the radio on its stored channel when it is in the VFO, and return the core view. restore() puts back the
        state the session found, so a radio left in the VFO comes back to it before each test; a test that works on
        channels leaves the VFO itself instead of skipping."""
        v = self.core()
        if v.get("vfo") == "1":
            L = self.link
            v = self._req_until(lambda: L.vfo(False), lambda x: x.get("vfo") == "0", "VFO off")
        return v

    def dmr_call_target(self, cc=None, tg=None):
        """After find_channel: (cc, dst, private) of a bench call the selected DMR channel plays. The channel's own
        color code; a group call to its group talk target (always listened to), else a private call to the radio's own
        ID, else the rig's tg (all call without one). A talk group outside the channel's receive list is seen
        (call.rx_calls) but never played, so a rig value that differs from the channel is printed, not used."""
        d = self.view(["dmr", "channel"])
        ch_cc, target, own = d.get("ch.color_code"), int(d.get("dmr.target_id") or 0), int(d.get("dmr.own_id") or 0)
        use_cc = int(ch_cc) if ch_cc is not None else cc
        if target and d.get("dmr.target_private") != "1":
            dst, private = target, False
        elif own:
            dst, private = own, True
        else:
            dst, private = (tg if tg is not None else 0xFFFFFF), False
        if (cc is not None and use_cc != cc) or (tg is not None and (private or dst != tg)):
            print(f"the channel ({d.get('ch.name')!r}) plays CC {use_cc} {'private ' if private else 'TG '}{dst}: the "
                  f"bench calls that, not the rig's CC {cc} TG {tg}")
        return use_cc, dst, private

    def find_channel(self, rx_hz, mode=None, duplex=None, simplex=False):
        """Select the first channel receiving on rx_hz (None: any frequency), in mode 'fm' / 'dmr' and, with duplex
        True / False, transmitting on another / the same frequency (simplex=True is duplex=False): the current zone
        first, then the others in order, so a test doesn't depend on the zone the radio was left in (restore() puts the
        zone back). Returns the channel's position in the zone it selected. AssertionError if no zone has one."""
        if simplex:
            duplex = False
        L = self.link
        self.leave_vfo()
        start = int(self.core().get("zone_index") or 0)
        count = int(self.core().get("zone_count") or 1)
        searched = []
        for zone in [start] + [z for z in range(count) if z != start]:
            if self.core().get("zone_index") != str(zone):
                self._req_until(lambda: L.zone(zone), lambda v: v.get("zone_index") == str(zone), f"zone {zone}")
            size = int(self.core().get("zone_size") or 0)
            for pos in range(size):
                v = self._req_until(lambda: L.zone_pos(pos), lambda x: x.get("zone_pos") == str(pos), f"position {pos}")
                if ((rx_hz is None or int(v["rx_hz"]) == int(rx_hz)) and (mode is None or v.get("mode") == mode)
                        and (duplex is None or (v.get("tx_hz") != v.get("rx_hz")) == duplex)):
                    return pos
            searched.append(f"{self.core().get('zone_name')!r} ({size})")
        on = "on any frequency" if rx_hz is None else f"on {rx_hz / 1e6:.5f} MHz"
        kind = "" if duplex is None else " duplex" if duplex else " simplex"
        raise AssertionError(f"no{kind} channel {on}{' ' + mode if mode else ''} in any zone: "
                             f"{', '.join(searched)}")

FM_SQUELCH_DB = 4.0                # a bench board's FM squelch over the channel's floor (a radio on its lowest power
                                   # can arrive only 7-9 dB over it)
FM_BLOCK_S = 0.01                  # its blocks: the keyed segments' resolution


class _LineTx:
    """A bench board's tx or rx op (bench_line Request) as one of SdrBench's background jobs: .started once the board
    keyed (its "started" line) or started receiving (its rx header), .records an rx op's records, .done the done record ({"mode", "freq", "on_air_s", "cut", "dev_hz", "peak_hz", ...}) once it's over."""

    def __init__(self, line, where, req, data=None, on_fault=None):
        self.on_fault = on_fault    # on_fault(tx_fault, what): SdrBench._tx_fault, once the done record came
        self.started = threading.Event()
        self.over = threading.Event()      # the done record came (the stream may stay open after it)
        self.done = None
        self.header = None
        self.records = []
        self.pcm = {}               # an rx op's audio streams: name -> int16 LE bytes
        self.req_op = f"{req.get('op')} {req.get('mode', '')}".strip()                  # an rx op's records ({"block": ...})
        self.req = line.Request(where, req, self._on, data=data)

    def _on(self, d, data):
        # A tx op's header comes before it waits for the modem: only its "started" line says it keyed. An rx op's
        # header comes once the board receives.
        if "tx" in d or "rx" in d:
            self.header = d.get("tx", d.get("rx"))
            if "rx" in d:
                self.started.set()
        elif "rec" in d:
            self.records.append(d["rec"])
        elif data is not None and any(isinstance(d.get(k), dict) for k in ("dibits", "syms", "symbols")):
            # an fsk4 rx op's sliced symbols as a payload after a line that says how many: kept as a record would
            # carry them (hex, packed four a byte)
            k = next(k for k in ("dibits", "syms", "symbols") if isinstance(d.get(k), dict))
            self.records.append({"dibits": bytes(data).hex(), "n": d[k].get("n") or d[k].get("nsyms") or 4 * len(data)})
        elif "pcm" in d and data is not None:
            self.pcm.setdefault(d["pcm"].get("stream"), bytearray()).extend(data)
        elif "started" in d:
            self.started.set()
        elif "done" in d:
            self.done = d["done"]
            self.over.set()

    def wait(self, timeout=None):
        end = time.monotonic() + (timeout if timeout is not None else 1e9)
        while not self.over.wait(0.2) and not self.req.done.is_set() and time.monotonic() < end:
            pass
        if self.req.error is not None:
            SdrBench._api_fail(self.req.error, self.req_op)
        if self.done is None and not self.over.is_set() and not self.req.done.is_set():
            raise subprocess.TimeoutExpired(f"bench board {self.req_op}", timeout)    # the caller's time ran out
        if self.done is None:
            raise RigError(f"bench board {self.req_op}: no done record ({self.req.replies[-3:]})")
        if self.on_fault is not None and not self.req.canceled:     # we ended it: a cut key-up is no fault
            self.on_fault(self.req.tx_fault, self.req_op)
        return self.done

    def poll(self):
        return 0 if self.over.is_set() or self.req.done.is_set() else None

    def terminate(self):
        self.req.cancel()      # closing the connection unkeys the board

    kill = terminate


class _LineJob:
    """A bench board's job (bench_line Request of op run) as one of SdrBench's background jobs: like
    a Popen, with the tool's output lines in .lines (records and log lines, text with newlines; .out the records
    only) and their arrival on time.monotonic() in .stamps. Files the job writes (--ambe-out) land in file_dir."""

    def __init__(self, line, where, req, file_dir=None, on_fault=None):
        self.on_fault = on_fault    # as _LineTx's, once the job ended
        self.lines, self.out, self.stamps = [], [], []
        self.started = threading.Event()
        self.returncode = None
        self.file_dir = file_dir
        self._files = set()
        self._L = line
        self.req = line.Request(where, req, self._on)
        self.reader = self.req.thread
        self._watch = threading.Thread(target=self._ended, daemon=True)
        self._watch.start()

    def _on(self, d, data):
        if "out" in d or "err" in d:
            text = (d.get("out") if "out" in d else d["err"]) + "\n"
            self.stamps.append(time.monotonic())
            self.lines.append(text)
            if "out" in d:
                self.out.append(text)
        elif "started" in d:
            self.lines.append(f"rfoundry-bench: started job {d['started']}\n")
            self.stamps.append(time.monotonic())
            self.started.set()
        elif "file" in d and data is not None and self.file_dir:
            name = os.path.join(self.file_dir, os.path.basename(d["file"]))
            with open(name, "ab" if name in self._files else "wb") as f:
                f.write(data)
            self._files.add(name)
        elif "exit" in d:
            if d.get("killed"):
                self.lines.append(f"rfoundry-bench: {d['killed']}\n")
            self.returncode = d["exit"]

    def _ended(self):
        self.req.wait()
        if self.returncode is None:
            # An error reply, or the stream ended with no exit: the daemon client's exit codes
            if self.req.canceled:
                self.returncode = -9
                self.started.set()
                return
            if self.req.error is None:   # the board closed the stream mid-job: it restarted
                self.req.error = self._L.BenchLineError("the bench board ended the job's stream with no exit", "lost")
            self.returncode = self._L.exit_code(self.req.error)
            self.lines.append(f"rfoundry-bench: {self.req.error}\n")
        self.started.set()

    def poll(self):
        return self.returncode if self.req.done.is_set() and not self._watch.is_alive() else None

    def wait(self, timeout=None):
        if not self.req.wait(timeout):
            raise subprocess.TimeoutExpired("bench board job", timeout)
        self._watch.join(5)
        if self.on_fault is not None and not self.req.canceled:
            self.on_fault(self.req.tx_fault, f"{self.req.req.get('job', {}).get('tool', 'job')}")
        return self.returncode

    def kill(self):
        """Close the job's connection: the board ends it (a transmission unkeys)."""
        if not self.req.done.is_set():
            self.req.cancel()
            self._watch.join(5)
            if self.returncode is None or self.returncode == 1:
                self.returncode = -9

    terminate = kill


INDIVIDUAL_NET = 0x0C000000        # 12.0.0.0/8: the IP gateway's individual range, the radios (default addressing)
PERIPHERAL_NET = 0x0D000000        # 13.0.0.0/8: their peripherals, the host on the radio's link


@contextlib.contextmanager
def usb_network(radio, own_id, timeout=30.0):
    """The radio as this host's USB network adapter for the duration (docs/spec/usb-network.md; the test needs
    --allow-usb-switch): switched to the network personality, then its debug link over UDP at the radio's address once
    the host has its DHCP lease. Yields (udp, host_ip, radio_ip): the DebugLink over UDP and the addresses as strings,
    13.<own_id> for the host and 12.<own_id> for the radio (the default /32 link). Afterwards, also on failure, the radio
    goes back to the serial personality and radio.link is opened again."""
    import ipaddress
    host_ip = ipaddress.IPv4Address(PERIPHERAL_NET | (own_id & 0xFFFFFF))
    radio_ip = str(ipaddress.IPv4Address(INDIVIDUAL_NET | (own_id & 0xFFFFFF)))
    radio.link.usb_network(True)
    radio.link.close()
    udp = None
    try:
        end = time.monotonic() + timeout
        while udp is None and time.monotonic() < end:
            try:
                udp = DebugLink(f"udp:{radio_ip}", timeout=1.0)
                udp.ping()
            except (DebugLinkError, OSError):
                udp = None
                time.sleep(0.5)
        assert udp is not None, f"no debug link over UDP at {radio_ip} (DHCP on the host's adapter?)"
        yield udp, str(host_ip), radio_ip
    finally:
        if udp is not None:
            try:
                udp.usb_network(False)
            except (DebugLinkError, OSError):
                pass
            udp.close()
        if not radio.serial_back(30):
            print("rfoundry-hil: the radio didn't come back as a serial port", file=sys.stderr)


def host_network_kind(radio):
    """The radio's IP link to this host: "usb" (USB_NETWORK, the network adapter), "ppp" (NET_PPP only: PPP on the
    serial host port, docs/spec/ppp.md) or None."""
    feats = radio.features()
    return "usb" if "USB_NETWORK" in feats else "ppp" if "NET_PPP" in feats else None


@contextlib.contextmanager
def ppp_network(radio, own_id, timeout=30.0):
    """PPP on the radio's serial host port for the duration, as usb_network yields (udp, host_ip, radio_ip): pppd on
    radio.port through tools/rfoundry_ppp.sh (root, or passwordless sudo), which adds the routes to 12.0.0.0/8 and
    225.0.0.0/8. Afterwards, also on failure, pppd hangs up (LCP Terminate) and radio.link is opened again. Skips where
    this host can't run it (no pppd, no root, the radio not on a local serial port)."""
    import ipaddress
    import shutil
    port = str(radio.port)
    if not port.startswith("/dev/"):
        skip("bench", f"PPP needs the radio's serial port on this host, not {port}")
    if not (shutil.which("pppd") or os.path.exists("/usr/sbin/pppd")):
        skip("bench", "no pppd on this host")
    sudo = [] if os.geteuid() == 0 else ["sudo", "-n"]
    if sudo and subprocess.run(sudo + ["true"], capture_output=True).returncode != 0:
        skip("bench", "pppd needs root: run as root or with passwordless sudo")
    script = os.path.join(ROOT, "tools", "rfoundry_ppp.sh")
    host_ip = ipaddress.IPv4Address(PERIPHERAL_NET | (own_id & 0xFFFFFF))
    radio_ip = str(ipaddress.IPv4Address(INDIVIDUAL_NET | (own_id & 0xFFFFFF)))
    radio.link.close()
    up, udp = False, None
    try:
        r = subprocess.run(sudo + ["sh", script, port], capture_output=True, text=True, timeout=timeout + 30)
        assert r.returncode == 0, f"pppd didn't bring the link up: {r.stdout}{r.stderr}"
        up = True
        end = time.monotonic() + timeout
        while udp is None and time.monotonic() < end:
            try:
                udp = DebugLink(f"udp:{radio_ip}", timeout=1.0)
                udp.ping()
            except (DebugLinkError, OSError):
                udp = None
                time.sleep(0.5)
        assert udp is not None, f"no debug link over UDP at {radio_ip} over PPP"
        yield udp, str(host_ip), radio_ip
    finally:
        if udp is not None:
            udp.close()
        if up:
            subprocess.run(sudo + ["sh", script, "--stop", port], capture_output=True, timeout=15)
        # pppd waits for the radio's Terminate-Ack before it lets go of the port; the debug link's first frame also
        # takes the port back from PPP (ppp.md 4)
        for _ in range(80):
            try:
                radio.link = DebugLink(radio.port, timeout=1.5)
                radio.link.ping()
                break
            except (DebugLinkError, OSError):
                time.sleep(0.25)


@contextlib.contextmanager
def host_network(radio, own_id, timeout=30.0):
    """The radio's IP link to this host for the duration (the test needs --allow-usb-switch): the USB network adapter,
    or PPP on the serial host port on a radio without one (host_network_kind). Yields as usb_network."""
    kind = host_network_kind(radio)
    if kind is None:
        skip("not_built", "no IP link to the host (neither CONFIG_USB_NETWORK nor CONFIG_NET_PPP)")
    with (usb_network if kind == "usb" else ppp_network)(radio, own_id, timeout) as link:
        yield link


SCAN_CHANCE_S = 1.0     # a scan stop with a call on air this long has time to probe (700 ms) and hear the call
SCAN_CARRIER_DBM = -100 # the scan's carrier gate at the default squelch (radio_sm.h RADIO_DMR_SQL_L1_DBM + 4 steps)


def scan_calls(kind, zone_size, calls=4):
    """How many chances a scan test gives the scan: calls on air while the scan was on the channel. Dual watch has two
    channels, so a few; a zone scan more, one per four channels, since the scan may reach the channel at the end of a
    call and leave before its probe ends."""
    return calls if kind == "dual" else max(calls, zone_size // 4)


def scan_until_held(radio, kind, zone_size, number, section, start, calls=4, timeout=None):
    """Sends bench calls (start() starts one and returns its job) until the scan holds on channel number, or dual
    watch on a radio with a second receiver (dual.both=1) hears the call there (<section>.rx=1 or a new
    <section>.rx_calls; that receiver takes the other channel and the main one hears the call with no hold). A call counts as a
    chance only when the scan stopped on that channel and the radio read the call there (rssi_dbm at or above
    SCAN_CARRIER_DBM) for SCAN_CHANCE_S from the stop's start: a pass over a busy zone (other channels' carriers make
    the scan probe each for 700 ms) can outlast a call, a stop at the call's end has no time to probe, and a source too
    weak for the gate gives no chance at all. Gives up after scan_calls chances, or three times as many calls. Returns
    (the view that held or None, calls sent, chances)."""
    want = scan_calls(kind, zone_size, calls)
    held, sent, chances = None, 0, 0
    calls0 = as_int(radio.link.view([section]).get(section + ".rx_calls"), 0)
    while held is None and chances < want and sent < 3 * want:
        job = start()
        sent += 1
        came = heard = None
        chance = False
        while held is None and not job.req.done.is_set():
            v = radio.link.view(["core", "features", section])
            now = time.monotonic()
            if v.get("channel_number") != str(number):
                came = heard = None
                continue
            came = now if came is None else came
            if (as_int(v.get("rssi_dbm")) or -200) >= SCAN_CARRIER_DBM:
                heard = now
            chance = chance or (heard is not None and heard - came >= SCAN_CHANCE_S)
            if v.get("scan_phase") == "hold" or (v.get("dual.both") == "1" and (
                    v.get(section + ".rx") == "1" or as_int(v.get(section + ".rx_calls"), 0) > calls0)):
                held = v
        job.wait(timeout)
        chances += chance
    return held, sent, chances


@contextlib.contextmanager
def duplex_channel(radio, freq):
    """The HIL zone's duplex DMR channel (receiving --outbound-mhz, transmitting on --split-tx-mhz) selected for the
    duration; the test carries @pytest.mark.hil_channels("dmr_duplex"). freq (MHz) must be its receive frequency."""
    pos = radio.hil_channel("dmr_duplex")
    assert radio.core().get("rx_hz") == str(round(freq * 1e6)), f"the HIL duplex channel doesn't receive {freq} MHz"
    yield pos


def counter_deltas(before, after, keys):
    return {k: after.get(k, 0) - before.get(k, 0) for k in keys}


def jsonl(text):
    """The JSON objects in a job's output lines; other lines are left out"""
    out = []
    for line in (text or "").splitlines():
        line = line.strip()
        if line.startswith("{"):
            try:
                out.append(json.loads(line))
            except ValueError:
                pass
    return out


# ── the SDR bench ───────────────────────────────────────────────────────────

class SdrBench:
    """The SDR bench: a bench board (api="HOST[:PORT]", --bench-api), over the bench line protocol
    (tools/bench/bench_line.py, TCP 7373). transmit() and the calls built on it (voice_call, data, csbk), listen_start(),
    repeater_start() and outbound_start() send bench_tx / bench_repeater jobs the board runs with its own DMR stack,
    under a session held for the lease. bursts_start(), fm_rx_start() and aprs_rx_start() read the receive board
    (api_rx, --bench-api-rx; the same board by default): what it decoded and measured, never I/Q. A job the board can't
    do (a duplex repeater on a half-duplex board) skips, and a test that would wait longer than --bench-wait-max skips.
    Nothing transmits unless the run allowed it (--allow-rf)."""

    def __init__(self, allow_rf=False, lease_max=300, wait_max=None, api=None, api_rx=None, api_level=None,
                 api_tx_port=None, continue_on_bench_error=False):
        self.api = api
        self.continue_on_bench_error = continue_on_bench_error  # a transmit fault warns instead of stopping the run
        self.api_rx = api_rx or api
        self.api_level = api_level      # the board's transmit level 0-255 (None: its own; an SDR ignores it)
        self.api_tx_port = api_tx_port  # the board's transmit port, 1 or 2 (bench-api.md 14.11; None: port 1)
        self.power_dbm = None           # an SDR's level, dBm at its antenna (None: its own); the steps are exact
        self.dev_scale = None           # the DMR deviation, a share of the standard's (0.5-1.5; None: 1)
        self.lease_max = lease_max
        self.wait_max = 900.0 if wait_max is None else float(wait_max)
        self.label = None               # the lease's name on the board
        self._api_session = None
        self._api_tx_reach = None       # (tx_lo, tx_hi) after a tune in this session (_api_reach)
        self._run_dirs = []
        self.allow_rf = allow_rf
        self.leased = False
        self.bg = []

    # ── a bench board, over the line protocol ──
    @staticmethod
    def _line():
        import bench_line
        return bench_line

    def _api_info(self, rx=False):
        """The board's info (cached): window (MHz), channels with their caps, device."""
        key = "_api_info_rx" if rx else "_api_info_tx"
        if getattr(self, key, None) is None:
            L = self._line()
            setattr(self, key, L.request(L.address(self.api_rx if rx else self.api), {"op": "info"}))
        return getattr(self, key)

    def max_key_s(self, default):
        """The TX board's longest single key-up (its info's tx.max_key_s); default when it states none"""
        v = (self._api_info().get("tx") or {}).get("max_key_s")
        return default if v is None else float(v)

    def has(self, feature):
        """Whether the TX board says it can do feature (its info's features, e.g. "dev_scale")"""
        return feature in (self._api_info().get("features") or {})

    def max_key_s(self, want):
        """The longest single key-up the TX board allows (its info's tx.max_key_s), at most want s"""
        limit = (self._api_info().get("tx") or {}).get("max_key_s")
        return float(want) if limit is None else min(float(want), float(limit))

    def fit_speech(self, path, headers=8, terminators=3):
        """A voice call's AMBE file (9-byte frames) cut to the whole superframes that fit one key-up of this bench
        (max_key_s) with the headers and terminators: (file, frames), path itself when the speech fits. The cut copy
        is a temporary file. A call past max_key_s would be cut short on the air"""
        import tempfile
        frames = os.path.getsize(path) // 9
        room = int((self.max_key_s(1e9) - (headers + terminators) * 0.06) / 0.36) * 18
        if frames <= room:
            return path, frames
        out = os.path.join(tempfile.mkdtemp(prefix="hil-speech-"), os.path.basename(path))
        with open(path, "rb") as f, open(out, "wb") as g:
            g.write(f.read(room * 9))
        return out, room

    def hears_while_keyed(self):
        """True when the receive board decodes while the TX board keys: a second board, or one board that runs duplex
        jobs (a half-duplex board says why it can't in info.jobs.bench_repeater)"""
        return self.api_rx != self.api or not (self._api_info().get("jobs") or {}).get("bench_repeater")

    def _port1_only(self, what):
        """A job the board keys on port 1 only (bench-api.md 14.11) skips when the radio is cabled to port 2: it
        would go out where the radio isn't"""
        if self.api_tx_port not in (None, 1):
            skip("bench", f"{what} keys on the bench board's port 1 only; this run sends on port {self.api_tx_port}")

    @staticmethod
    def _api_fail(e, what):
        """A BenchLineError from the board: a request the board can't serve is a skip, no_signal the test's failure
        (the radio may not have sent), anything else (a wait that ran out, the board gone) a RigError."""
        if e.code in ("timeout", "busy", "deadlock"):
            SdrBench._busy(f"{what}: {e}")
        if e.code in ("unsupported", "refused"):
            skip("bench", f"the bench board can't do {what}: {e}")
        if e.code in ("unavailable", "lost"):    # the board is gone: every bench test after this one would fail too
            raise RigError(f"the bench board stopped answering during {what}: {e}")
        if e.code == "no_signal":          # nothing heard: maybe the radio's fault, the test's failure
            raise RuntimeError(f"bench board {what} failed: {e}")
        raise RigError(f"bench board {what} failed: {e}")

    def _tx_fault(self, f, what):
        """A transmit fault the board reported (bench_line.tx_fault_text): the bench sent something other than the
        signal asked for, so the run stops as for any rig fault, unless --continue-on-bench-error"""
        why = self._line().tx_fault_text(f) if isinstance(f, dict) else f
        if why is None:
            return
        msg = f"the bench board's transmitter faulted during {what}: {why}"
        if not self.continue_on_bench_error:
            raise RigError(msg + " (--continue-on-bench-error goes on)")
        import warnings
        warnings.warn(msg + " (going on: --continue-on-bench-error)")

    @staticmethod
    def _tx_check(freq):
        """Refuse to key on a frequency outside the rig's tx_mhz (hil_config.py), in a pytest run"""
        import hil_config
        if hil_config.CONFIG is not None and not hil_config.tx_allowed(None, float(freq)):
            raise RigError(f"{freq} MHz is not one of the rig's transmit frequencies (tx_mhz)")

    def _api_claim(self, freq):
        L = self._line()
        try:
            L.request(L.address(self.api), {"op": "claim", "session": self._api_session, "freqs": [freq],
                                            "wait_max": self.wait_max},
                      timeout=self.wait_max + 30)
        except L.BenchLineError as e:
            self._api_fail(e, f"a claim on {freq} MHz")

    def _api_reach(self, freq):
        """The TX board's window moved to freq for the session when its transmitter can't reach freq from where it is
        tuned (info's tx_lo / tx_hi: a board has one synthesizer; both 0: anywhere). The board puts its own window
        back when the session ends."""
        reach = self._api_tx_reach
        if reach is None:
            w = self._api_info().get("window") or {}
            reach = (w.get("tx_lo") or 0, w.get("tx_hi") or 0)
        if reach == (0, 0) or reach[0] <= freq <= reach[1]:
            return
        L = self._line()
        try:
            r = L.request(L.address(self.api), {"op": "tune", "session": self._api_session, "center": freq})
        except L.BenchLineError as e:
            self._api_fail(e, f"a tune to {freq} MHz")
        w = (r.get("tuned") or {}).get("window") or {}
        self._api_tx_reach = (w.get("tx_lo") or freq, w.get("tx_hi") or freq)

    def _api_job(self, tool, args, expect_s=None, wait_start=True, rx=False, key_s=None):
        """A bench_tx / bench_repeater command line as a job on the TX board (rx: the receive board, for a job that
        only listens), started in the background: returns once the board started it (it may have queued behind
        another session's job). The job's records and log lines are in .lines (text, the tool's output) with their
        arrival in .stamps; wait(), kill(), returncode. The frequency's claim stays on the TX board, the session's.
        key_s: the longest single key-up the job asks for, checked against the board's max_key_s (a repeater's
        or a listen job's length is not one)."""
        L = self._line()
        if tool == "bench_repeater" and not rx:
            self._port1_only("a repeater")
        if self.api_level is not None and tool in ("bench_tx", "bench_repeater"):
            args = f"--power {self.api_level} {args}"
        if self.power_dbm is not None and tool in ("bench_tx", "bench_repeater"):
            args = f"--power-dbm {self.power_dbm:g} {args}"
        if self.dev_scale is not None and tool in ("bench_tx", "bench_repeater"):
            args = f"--dev-scale {self.dev_scale:g} {args}"
        job = L.job_from_args(tool, args)
        for k in ("freq", "tx"):            # bench_tx's frequency, bench_repeater's output
            if job.get(k) is not None:
                self._tx_check(job[k])
                self._api_claim(job[k])
        ambe_dir = None
        if job.get("ambe_out"):             # the board sends the file's bytes back: written where the test asked
            ambe_dir = os.path.dirname(os.path.abspath(os.path.expanduser(job["ambe_out"])))
            os.makedirs(ambe_dir, exist_ok=True)    # a write failing in the reader thread would lose the job's output
            job["ambe_out"] = os.path.basename(job["ambe_out"])
        board = self.api_rx if rx else self.api
        max_key = ((self._api_info(rx).get("tx") or {}).get("max_key_s")) if key_s and not rx else None
        if max_key is not None and float(key_s) > float(max_key):
            # The board refuses a key-up longer than this; a test asking for one needs a shorter job, not a skip
            raise RigError(f"{tool} keys {float(key_s):g} s at once, past this bench's max_key_s {max_key} s "
                               "(info.tx)")
        req = {"op": "run", "job": job, "label": self.label or tool,
               "wait_max": self.wait_max}
        if board == self.api:           # the lease's session is the TX board's; another board has none of ours
            req["session"] = self._api_session
        if tool == "bench_tx" and not rx and self.api_tx_port is not None:
            req["tx_port"] = self.api_tx_port
        if expect_s:
            req["expect_s"] = round(float(expect_s), 1)
        p = _LineJob(L, L.address(board), req, ambe_dir, on_fault=None if rx else self._tx_fault)
        self.bg.append(p)
        # A TX job says started once it has the modem (it may queue behind another session's job); a listen job
        # starts at once and says nothing until it hears something, so only a refusal is waited for
        p.started.wait(self.wait_max + 30 if wait_start else 1.0)
        if p.req.error is not None:
            self._api_fail(p.req.error, f"{tool} {job.get('cmd', '')}".strip())
        if wait_start and not p.started.is_set():
            # Still queued (or the board never said started): a test going on now would judge a radio with nothing sent
            p.kill()
            raise RigError(f"the bench board never started {tool} {job.get('cmd', '')}: {''.join(p.lines)[-400:]}")
        if wait_start and expect_s and p.req.done.wait(0.2) and p.wait(5) not in (None, 0):
            # Said started, then ended at once (a board that checks max_key_s only after starting): nothing is on
            # air, and a test going on would judge the radio against a silent bench
            raise RigError(f"the bench board ended {tool} {job.get('cmd', '')} right after starting it "
                               f"(exit {p.returncode}): {''.join(p.lines)[-400:]}")
        return p

    # ── a bench board's transmitter (the line protocol's tx op, the gateway's bench-api.md 14.6) ──
    def tx_start(self, mode, freq, program, max_s=10.0, audio=None, air=None, **fields):
        """The TX board's signal mode (fm, am: its info's signal_modes) on freq (MHz), started in the background:
        program is a list of segments ({"kind": "tone", "hz": 1000, "s": 2}, "fsk", "dtmf", "sweep", "noise",
        "silence"), fields the mode's others (FM: ctcss, dcs, dev_hz, sub_dev_hz, lead_s, tail_s, repeat; AM: depth
        ...; None left out). audio (FM): (rate, int16 samples) sent as the input, played where the program has a
        {"kind": "pcm"} segment, or as the whole program when program is None. Returns once the board keyed: a _LineTx whose wait() gives the board's done record. Needs
        the lease (tests mark it bench_service and rf). A board without the mode skips. air (fsk4: ysf, p25, nxdn):
        hex is whole frames of that air; a board whose modem sends the air (signal_modes.tx_air) takes them without
        the shape fields, and skips a rate other than the air's standard one."""
        name = mode.upper()
        if not self.allow_rf:
            raise RigError(f"the bench board's {name} transmitter keys up: needs --allow-rf")
        self._tx_check(freq)
        self._need_lease()
        signal = self._api_info().get("signal_modes") or {}
        modes = signal.get("tx", [])
        if mode not in modes:
            skip("bench", f"the bench board {self.api} doesn't transmit {name} (its signal modes: {modes or 'none'})")
        if air is not None and air in (signal.get("tx_air") or []):
            # The board's modem shapes the air's standard signal itself
            if fields.get("baud") not in (None, AIR_BAUD[air]):
                skip("bench", f"the bench board {self.api} sends {air.upper()} at {AIR_BAUD[air]} baud only, "
                              f"not {fields['baud']}")
            for k in ("shape", "baud", "dev_hz", "symbols", "clip_hz"):
                fields.pop(k, None)
            fields["air"] = air
            fields["hex"] = air_frames(air, fields.get("hex") or "")
        L = self._line()
        self._api_reach(freq)
        self._api_claim(freq)
        req = {"op": "tx", "mode": mode, "freq": freq, "session": self._api_session, "max_s": max_s,
               "wait_max": self.wait_max, "label": self.label or mode}
        if program is not None:
            req["program"] = program
        data = None
        if audio is not None:
            rate, samples = audio
            data = bytes(samples) if isinstance(samples, (bytes, bytearray)) else array.array("h", samples).tobytes()
            req["pcm"] = {"rate": int(rate), "samples": len(data) // 2}
        if self.api_level is not None:
            req["power"] = self.api_level
        if self.api_tx_port is not None:
            req["tx_port"] = self.api_tx_port
        if mode == "fsk4":
            # A bench board can lose about the first 30 ms of a keying: lead with carrier so no symbols go there
            fields.setdefault("lead_s", 0.04)
        req.update({k: v for k, v in fields.items() if v is not None})
        t = _LineTx(L, L.address(self.api), req, data, on_fault=self._tx_fault)
        self.bg.append(t)
        end = time.monotonic() + self.wait_max + 30      # it may queue behind another session's job
        while not t.started.wait(0.2) and not t.req.done.is_set() and time.monotonic() < end:
            pass
        e = t.req.error
        if e is not None:
            if "only sends frequency" in str(e):    # a board whose transmitter can't vary its amplitude (AM)
                skip("bench", f"the bench board can't send {name}: {e}")
            self._api_fail(e, f"{name} on {freq} MHz")
        if not t.started.is_set():
            t.terminate()
            raise RigError(f"the bench board never keyed {name} on {freq} MHz: {t.req.replies[-3:]}")
        return t

    def fsk4_carriers_start(self, carriers, max_s):
        """Several 4FSK signals in one keying (bench-api.md 14.6), each of carriers {"freq": MHz, "start_s": from the
        key-up, "hex": its symbols, and its shape, baud, dev_hz, clip_hz}: calls on two channels at once, or one that
        starts later. tx_start's job, each frequency checked and claimed as its own. One signal from the key-up on goes
        out on any board that sends FSK4 symbols; more need one that sends I/Q (skip otherwise)."""
        lasts = max(c.get("start_s", 0) + 2 * len(c["hex"]) / c.get("baud", 4800) for c in carriers)
        if lasts > self.max_key_s(lasts):
            skip("bench", f"the signals last {lasts:.1f} s, and the bench board keys for {self.max_key_s(lasts):.1f} s")
        max_s = self.max_key_s(max_s)
        first = carriers[0]["freq"]
        if len(carriers) == 1 and not carriers[0].get("start_s"):
            c = {k: v for k, v in carriers[0].items() if k not in ("freq", "start_s")}
            return self.tx_start("fsk4", first, None, max_s=max_s, symbols=2 * len(c["hex"]), **c)
        self.need_tx_mode("iq")
        for f in sorted({c["freq"] for c in carriers} - {first}):
            self._tx_check(f)
            self._need_lease()
            self._api_claim(f)
        return self.tx_start("fsk4", first, None, max_s=max_s, carriers=carriers)

    def fm_tx_start(self, freq, program, max_s=10.0, audio=None, **fields):
        """tx_start of FM; audio (rate, int16 samples) as tx_start's"""
        return self.tx_start("fm", freq, program, max_s, audio=audio, **fields)

    def fm_transmit(self, freq, program, max_s=10.0, **fields):
        """fm_tx_start, then its done record once the last sample went out"""
        return self.fm_tx_start(freq, program, max_s, **fields).wait(max_s + 15)

    def dmr_bursts(self, freq, cc, bursts, listen_after=0):
        """DMR bursts built by the test (33 octets each, tools/bench/dmr_burst.py) sent as they are, a burst every
        60 ms in one key-up (a bench_tx raw job), for what the board's own jobs can't build; returns its JSON records.
        Needs the lease and --allow-rf."""
        assert 0 < len(bursts) <= 128, f"{len(bursts)} bursts: a raw job takes 1 to 128"
        a = f"--listen-after {listen_after} " if listen_after else ""
        a += "raw --bursts " + ",".join(bytes(b).hex() for b in bursts)
        return self.transmit(a, freq, cc, expect_s=len(bursts) * 0.06 + listen_after)

    # ── a bench board's confirmed data responder (the line protocol's mssim op, the gateway's bench-api.md 14.2) ──
    def mssim_arm(self, freq, cc, profile, seconds=120):
        """The TX board answers individual confirmed data packets on freq (MHz) as a radio would, per profile (answer,
        slots: the answer's first burst this many 30 ms slots after the end burst's start, end: terminator or block,
        to, from: bench-api.md). It holds the board's transmitter until mssim_disarm() or `seconds`. Needs the lease and
        --allow-rf; a board without the responder skips."""
        self._port1_only("the confirmed data responder")
        if not self.allow_rf:
            raise RigError("the bench board's confirmed data responder keys up: needs --allow-rf")
        self._tx_check(freq)
        self._need_lease()
        L = self._line()
        self._api_claim(freq)
        req = {"op": "mssim", "action": "arm", "session": self._api_session, "freq": freq, "cc": cc,
               "seconds": int(seconds)}
        if self.api_level is not None:
            req["power"] = self.api_level
        req.update(profile)
        try:
            r = L.request(L.address(self.api), req, timeout=60)
        except L.BenchLineError as e:
            self._api_fail(e, f"the confirmed data responder on {freq} MHz")
        self._mssim_since = 0
        return r.get("mssim", r)

    def mssim_log(self):
        """The responder's log entries since the last call: one per confirmed packet it heard (src, dst, ns, heard,
        terminator, answer, sent, failed, turnaround_us, gap_us ...)"""
        L = self._line()
        try:
            r = L.request(L.address(self.api), {"op": "mssim", "action": "status", "session": self._api_session,
                                                "since": getattr(self, "_mssim_since", 0)})
        except L.BenchLineError as e:
            self._api_fail(e, "the confirmed data responder's log")
        m = r.get("mssim", {})
        self._mssim_since = m.get("next", self._mssim_since)
        return m.get("log", [])

    def mssim_disarm(self):
        """Gives the board's transmitter back (errors ignored: the session's end frees it too)"""
        L = self._line()
        try:
            L.request(L.address(self.api), {"op": "mssim", "action": "disarm", "session": self._api_session})
        except L.BenchLineError:
            pass

    # ── a test site the board runs (RadioFoundry Gateway's site op) ──
    def site_start(self, kind, carriers, cc, tier3=None, air_ms=2, air_id=1000001, air_tg=1, ambe=None, seconds=3600,
                   wait_s=120.0):
        """The TX board runs a site in place of its settings until site_stop() or `seconds`: kind "t3", carriers
        [(out, in) MHz] (the first the control channel), the tier3 app's other settings, air_ms simulated radios
        (air_id on, registered to air_tg) whose voice is the AMBE file ambe. The board starts again for it (its
        sessions end), so this comes before any lease. Returns once it runs with every simulated radio registered.
        Needs --allow-rf; a board without the site op skips."""
        if not self.allow_rf:
            raise RigError("the bench board's site transmits: needs --allow-rf")
        for out, _ in carriers:
            self._tx_check(out)
        L = self._line()
        req = {"op": "site", "action": "start", "kind": kind, "cc": int(cc), "seconds": int(seconds),
               "air_ms": int(air_ms), "air_id": int(air_id), "air_tg": int(air_tg),
               "carriers": [{"out": o, "in": i, "chan": k + 1} for k, (o, i) in enumerate(carriers)]}
        if tier3:
            req["tier3"] = tier3
        if ambe:
            with open(ambe, "rb") as f:
                req["air_ambe_hex"] = f.read().hex()
        try:
            try:
                L.request(L.address(self.api), req, timeout=30)
            except L.BenchLineError as e:
                self._api_fail(e, f"a {kind} site on {carriers}")
            st = self._site_wait(lambda s: s.get("running") and not s.get("starting")
                                 and all(m.get("registered") for m in s.get("air") or []), wait_s)
            if st is None:
                raise RigError(f"the bench board's {kind} site isn't running {wait_s:g} s after its start: "
                               f"{self.site_status()}")
        except BaseException:
            self.site_stop()    # a site the board took but that never got ready would key for `seconds`
            raise
        self._api_info_tx = self._api_info_rx = None      # the board started again
        return st

    def _site_wait(self, pred, wait_s):
        end = time.monotonic() + wait_s
        time.sleep(1.0)
        while time.monotonic() < end:
            st = self.site_status()
            if st is not None and pred(st):
                return st
            time.sleep(1.0)
        return None

    def site_status(self):
        """The board's site (running, left_s, carriers, air: each simulated radio's state); None while it restarts"""
        L = self._line()
        try:
            return L.request(L.address(self.api), {"op": "site", "action": "status"}, timeout=10).get("site", {})
        except L.BenchLineError:
            return None

    def site_air(self, line):
        """A line for the site's simulated radios, as RFG tier3.md 9.4 has them ("1000001 group 1 3000")"""
        L = self._line()
        try:
            L.request(L.address(self.api), {"op": "site", "action": "air", "line": line})
        except L.BenchLineError as e:
            raise RigError(f"the bench board's site refused {line!r}: {e}")

    def site_stop(self, wait_s=60.0):
        """The board back to its settings; True once they run"""
        L = self._line()
        try:
            L.request(L.address(self.api), {"op": "site", "action": "stop"})
        except L.BenchLineError:
            return False
        ok = self._site_wait(lambda s: not s.get("running") and not s.get("stopping"), wait_s) is not None
        self._api_info_tx = self._api_info_rx = None
        return ok

    def can_fm_rx(self):
        """True when the receive board demodulates FM itself (the rx op, mode fm): what the FM tests measure the radio
        with"""
        return "fm" in (self._api_info(rx=True).get("signal_modes") or {}).get("rx", [])

    def fm_rx_start(self, freq, seconds, **fields):
        """The receive board's FM measurement on freq (MHz) for `seconds` from now, in the background: a _LineTx whose
        wait() gives the done record, its summary the board's figures (carrier_s, cfo_hz, deviation, tone, sub: the
        CTCSS or DCS it decoded). fields: the mode's others (bw, block_s, streams, dtmf, aprs, nominal_dev_hz,
        deemph_us; None left out). Receives only: no claim on the frequency."""
        if not self.can_fm_rx():
            skip("bench", f"the bench board {self.api_rx} has no FM receive (signal modes)")
        self._need_lease()
        L = self._line()
        req = {"op": "rx", "mode": "fm", "freq": freq, "seconds": float(seconds),
               "label": self.label or "fm rx"}
        if self.api_rx == self.api:     # the lease's session is the TX board's; another board has none of ours
            req["session"] = self._api_session
        req.update({k: v for k, v in fields.items() if v is not None})
        t = _LineTx(L, L.address(self.api_rx), req)
        self.bg.append(t)
        end = time.monotonic() + 15
        while not t.started.wait(0.2) and not t.req.done.is_set() and time.monotonic() < end:
            pass
        if t.req.error is not None:
            self._api_fail(t.req.error, f"FM receive on {freq} MHz")
        return t

    def can_fsk4_symbols(self):
        """The TX board sends any FSK4 symbols (tx_start("fsk4", hex=...)): fsk4 among its transmit signal modes,
        and no tx_air list, which a board names when its modem sends only those airs' own frames"""
        modes = self._api_info().get("signal_modes") or {}
        return "fsk4" in modes.get("tx", []) and not modes.get("tx_air")

    def need_fsk4_symbols(self):
        """Skip (bench) unless can_fsk4_symbols: called before any codeplug work, so a test that can't send its
        signal writes nothing"""
        if not self.can_fsk4_symbols():
            modes = self._api_info().get("signal_modes") or {}
            skip("bench", f"the bench board {self.api} doesn't send arbitrary FSK4 symbols (transmit modes "
                          f"{modes.get('tx') or 'none'}, airs only {modes.get('tx_air') or 'none'})")

    def need_tx_mode(self, mode):
        """Skip (bench) unless the TX board has the signal mode (tx_start's own check, made before any codeplug work)"""
        modes = (self._api_info().get("signal_modes") or {}).get("tx", [])
        if mode not in modes:
            skip("bench", f"the bench board {self.api} doesn't transmit {mode.upper()} (its signal modes: "
                          f"{modes or 'none'})")

    def can_fsk4_rx(self):
        """True when the receive board has a 4-level FSK receiver (the rx op, mode fsk4)"""
        return "fsk4" in (self._api_info(rx=True).get("signal_modes") or {}).get("rx", [])

    def fsk4_rx_start(self, freq, seconds, **fields):
        """The receive board's 4FSK receiver on freq (MHz) for `seconds` from now, in the background (as
        fm_rx_start): its records are the syncs it found and the sliced symbols (fsk4_bench.py rx). fields: sync (hex),
        sync_len (symbols), baud, nominal_dev_hz, shape, max_symbols (None left out). Receives only."""
        if not self.can_fsk4_rx():
            skip("bench", f"the bench board {self.api_rx} has no 4FSK receive (signal modes)")
        self._need_lease()
        L = self._line()
        req = {"op": "rx", "mode": "fsk4", "freq": freq, "seconds": float(seconds), "label": self.label or "fsk4 rx"}
        if self.api_rx == self.api:
            req["session"] = self._api_session
        req.update({k: v for k, v in fields.items() if v is not None})
        t = _LineTx(L, L.address(self.api_rx), req)
        self.bg.append(t)
        end = time.monotonic() + 15
        while not t.started.wait(0.2) and not t.req.done.is_set() and time.monotonic() < end:
            pass
        if t.req.error is not None:
            self._api_fail(t.req.error, f"4FSK receive on {freq} MHz")
        return t

    def fm_over_start(self, freq, seconds, bw_khz=12.5, audio=False, dtmf=False):
        """The receive board measures FM on freq (MHz) for `seconds` from now, in the background, so the radio can key
        next: 10 ms blocks for the keyed segments, with audio the timed tones and the audio stream (voice figures), the DTMF
        digits with dtmf. Finish with fm_over_result(); the board's analyzers, no I/Q."""
        job = self.fm_rx_start(freq, seconds, bw=25000 if bw_khz > 12.5 else 16000, block_s=FM_BLOCK_S,
                               squelch_over_db=FM_SQUELCH_DB, streams="audio" if audio else None,
                               dtmf=True if dtmf else None, tones=True if audio else None)
        job.seconds = float(seconds)
        job.want_audio = audio
        return job

    def fm_over_result(self, job, timeout=None):
        """fm_measure.measure()'s report of an fm_over_start() job, waiting for its end. Samples the board lost break a
        tone or cut a key-up, so that is a bench fault, a skip."""
        import fm_measure
        done = job.wait(timeout if timeout is not None else job.seconds + 20)
        gap = done.get("gap_samples") or 0
        if gap:
            where = [g["gap"] for g in job.req.replies if "gap" in g][:4]
            skip("bench", f"the bench board lost samples during the FM measurement (gap_samples {gap}, sc0 "
                          f"{(job.header or {}).get('sc0')}, {where}); it can't judge the radio")
        pcm = job.pcm.get("audio")
        if job.want_audio and not pcm:
            skip("bench", f"the bench board {self.api_rx} sent no FM audio stream")
        if job.want_audio and "tones" not in (done.get("summary") or {}):
            skip("bench", f"the bench board {self.api_rx} has no tone analyzer: its gateway needs an update")
        return fm_measure.measure(done, job.records, job.header, pcm)

    def reachable(self):
        # Both boards answer, the TX board lists a frequency it transmits on, the receive board's SDR runs
        if not self.api:
            return False
        try:
            tx = self._api_info()
            rx = self._api_info(rx=True)
        except self._line().BenchLineError:
            return False
        return (any({"sdr_tx", "mmdvm_tx"} & set(c.get("caps", [])) for c in tx.get("channels", []))
                and rx.get("sdr") == "shared")

    @contextlib.contextmanager
    def lease(self):
        """A session on the TX board for the duration: its claims keep other sessions' jobs off the test's frequencies, its
        jobs queue in order. Closing the session's connection ends it, and the board unkeys. Background jobs started
        inside end with it."""
        test = os.environ.get("PYTEST_CURRENT_TEST", "").split(" ")[0] or "hil"
        L = self._line()
        self.label = f"{os.environ['RFOUNDRY_HIL_NAME']} {test}" if os.environ.get("RFOUNDRY_HIL_NAME") else test
        try:
            s = L.Request(L.address(self.api), {"op": "session", "label": self.label, "max_s": self.lease_max})
        except L.BenchLineError as e:
            self._api_fail(e, "a session")
        s.first.wait(30)
        if s.error is not None or not s.replies or "session" not in s.replies[0]:
            s.cancel()
            raise RigError(f"the bench board gave no session: {s.error or s.replies}")
        self._api_session = s.replies[0]["session"]
        self._api_tx_reach = None
        self.leased = True
        try:
            try:
                status = L.request(L.address(self.api), {"op": "status"})
            except L.BenchLineError:
                status = None       # no status: the stuck check is unknown here, as on a board without counters
            stuck = L.tx_stuck_text(status)
            if stuck is not None:   # board-wide: maybe another session's key, so a warning; our own keys still stop
                import warnings
                warnings.warn(f"the bench board at the session's start: {stuck}")
        except BaseException:
            s.cancel()
            self._api_session = None
            self.leased = False
            raise
        try:
            yield
        finally:
            for p in self.bg:
                p.kill()
            self.bg = []
            s.cancel()
            self._api_session = None
            self._api_tx_reach = None
            self.leased = False

    def _need_lease(self):
        if not self.leased:
            raise RigError("the bench board needs a session: take the lease first")

    @staticmethod
    def _busy(e):
        raise RigError(f"the bench board stayed busy past --bench-wait-max (another session's jobs?): {e}")

    def upload(self, local, name):
        return os.path.abspath(local)       # a job's input is read here and sent to the board

    def run_dir(self, tag):
        """A local directory: what a job writes lands here"""
        import tempfile
        d = tempfile.mkdtemp(prefix=f"rfoundry-hil-{tag}-")
        self._run_dirs.append(d)
        return d

    def run_path(self, run_dir, name=""):
        """Where a file of run_dir() is, for a job's output path or a message"""
        return os.path.join(run_dir, name)

    def remove_run_dirs(self):
        """Delete the run directories this session made. RFOUNDRY_HIL_KEEP_RUNS=1 keeps them for a look."""
        if os.environ.get("RFOUNDRY_HIL_KEEP_RUNS") or not self._run_dirs:
            return
        import shutil
        for d in self._run_dirs:
            shutil.rmtree(d, ignore_errors=True)
        self._run_dirs = []

    # ── the bench modem ──
    def transmit(self, args, freq, cc, timeout=300, expect_s=None, background=False, key_s=None):
        """A bench_tx job with args (a string) on freq (MHz) / cc, which the board builds and sends (a --listen-after
        listens on its receiver); returns its JSON records. Needs the lease and --allow-rf. expect_s: about how long
        it keys up. No --power: the board's own level, unless --bench-api-level gives one. background: return the
        job once it started (wait() / kill() it; the lease's end kills it too). key_s: the longest single key-up,
        refused here when past the board's max_key_s (the board would cut the transmission short)."""
        if not self.allow_rf:
            raise RigError("the bench transmitter keys up: needs --allow-rf")
        self._tx_check(freq)
        self._need_lease()
        p = self._api_job("bench_tx", f"--freq {freq} --cc {cc} {args}", expect_s, key_s=key_s)
        if background:
            return p
        try:
            p.wait(timeout)
        except subprocess.TimeoutExpired:
            p.kill()
            raise RigError(f"bench_tx {args!r} on the bench board didn't end in {timeout} s")
        if p.req.error is not None:
            self._api_fail(p.req.error, f"bench_tx {args!r}")
        if p.returncode != 0:
            raise RigError(f"bench_tx {args!r} on the bench board failed ({p.returncode}): "
                               f"{''.join(p.lines)[-1500:]}")
        return jsonl("".join(p.out))

    def voice_call(self, freq, cc, dst, superframes=3, calls=1, headers=8, terminators=3, gap_ms=500, ambe=None,
                   private=False, src=None, late=None, talker_alias=None, pi=False, emergency=False,
                   service_options=None, gps=None, offset_hz=0, offset_sweep=None, superframes_per_step=1,
                   family=None, lead_ms=0, background=False):
        """One or more voice calls from the bench (a bench_tx voice job). late=K: no header, the first K bursts left out;
        talker_alias: text in odd superframes; pi: the EMB PI bit on B-F; service_options: hex byte in the LC;
        gps: (lat, lon[, error code]) as an ETSI GPS Info LC in the odd superframes. offset_hz: the carrier that far
        from freq (+-2500 Hz; the lease stays on freq). offset_sweep=(from, to, step) Hz: one call stepping through
        the offsets, superframes_per_step superframes each (superframes ignored), with a "step" record a step.
        family: the bursts' sync ("ms", the default, or "bs": base station sync, still one burst every 60 ms with no
        CACH, as a simplex hotspot may send). lead_ms: a steady carrier that long before each call's first burst, as a
        hotspot keys up. background: the started job, as transmit()'s"""
        if offset_sweep:
            lo, hi, st = offset_sweep
            superframes = (int((hi - lo) / st + 1e-9) + 1) * superframes_per_step
            calls = 1
        a = f"voice --dst {dst} --calls {calls} --gap-ms {gap_ms}"
        if offset_sweep:
            a += f" --offset-sweep {lo:g}:{hi:g}:{st:g} --superframes-per-step {superframes_per_step}"
        else:
            a += f" --superframes {superframes}"
        if offset_hz:
            a += f" --offset-hz {offset_hz:g}"
        if late is None:
            a += f" --headers {headers}"
        else:
            a += f" --late {int(late)}"
        a += f" --terminators {terminators}"
        if ambe:
            a += f" --ambe {shlex.quote(ambe)}"
        if private:
            a += " --private"
        if src:
            a += f" --src {src}"
        if talker_alias:
            a += f" --talker-alias {shlex.quote(talker_alias)}"
        if gps:
            a += " --gps " + ",".join(str(x) for x in gps)
        if pi:
            a += " --pi"
        if emergency:
            a += " --emergency"
        if service_options is not None:
            a += f" --service-options {service_options:02x}"
        if family:
            a += f" --family {family}"
        if lead_ms:
            a += f" --lead-ms {int(lead_ms)} --lead carrier"
        if ambe and not offset_sweep and os.path.isfile(ambe):
            superframes = -(-(os.path.getsize(ambe) // 9) // 18)   # the file's frames, padded to superframes
        bursts = (0 if late is not None else headers) + 6 * superframes + terminators
        key_s = bursts * 0.06 + lead_ms / 1000
        expect_s = calls * key_s + (calls - 1) * gap_ms / 1000
        return self.transmit(a, freq, cc, expect_s=expect_s, background=background, key_s=key_s)

    def csbk(self, freq, cc, dst, opcode=None, fid=0, octet3=0, src=None, count=4, listen_after=0):
        """A preamble CSBK train, then optionally one CSBK (a bench_tx csbk job); listen_after: then listen that many
        seconds (JSON lines of what was heard, CSBKs with their "info" octets)."""
        a = f"--listen-after {listen_after} " if listen_after else ""
        a += f"csbk --dst {dst} --count {count}"
        if opcode is not None:
            a += f" --opcode {opcode:x} --fid {fid:x} --octet3 {octet3:x}"
        if src:
            a += f" --src {src}"
        return self.transmit(a, freq, cc, expect_s=(count + 1) * 0.06 + listen_after)

    def data(self, freq, cc, dst, tms=None, tms_seq=1, tms_ack=True, confirmed=False, octets=40, preambles=2,
             src=None, listen_after=0, etsi=None, etsi_response=True, ip_text=None, udp_port=None, udp_src_port=None,
             udp_payload=None, repeat=1, repeat_gap_ms=0):
        """One data packet (a bench_tx data job): tms text in IPv4 / UDP 4007 user data, etsi text as ETSI defined short
        data (ISO 8859-1), ip_text as ETSI IP text (UTF-16BE on UDP 5016), udp_port a UDP datagram to that port (SAP 4,
        the full IPv4 header) with udp_payload (bytes) or octets of filler as its payload, else octets of filler.
        repeat: that many packets back to back, each with its own preambles and header, in one key-up (repeat_gap_ms
        0) or that far apart; with udp_port the payload's first 2 octets are each packet's index."""
        a = f"--listen-after {listen_after} " if listen_after else ""
        a += f"data --dst {dst} --preambles {preambles}"
        user = octets
        if etsi is not None:
            a += f" --etsi {shlex.quote(etsi)}" + ("" if etsi_response else " --etsi-no-response")
        elif tms is not None:
            a += f" --tms {shlex.quote(tms)} --tms-seq {tms_seq}" + ("" if tms_ack else " --tms-no-ack")
        elif ip_text is not None:
            a += f" --ip-text {shlex.quote(ip_text)}"
        elif udp_port is not None:
            a += f" --udp-port {int(udp_port)}" + (f" --udp-src-port {int(udp_src_port)}" if udp_src_port else "")
            a += f" --udp-payload {bytes(udp_payload).hex()}" if udp_payload is not None else f" --udp-octets {octets}"
            user = 28 + (len(udp_payload) if udp_payload is not None else octets)
        else:
            a += f" --octets {octets}"
        if repeat > 1:
            a += f" --repeat {int(repeat)} --repeat-gap-ms {int(repeat_gap_ms)}"
        if confirmed:
            a += " --confirmed"
        if src:
            a += f" --src {src}"
        # Key-up time: preambles, the header and the rate 1/2 blocks (the CRC-32 included) of each packet, and the
        # gaps between them; confirmed blocks carry 10 octets
        per = 10 if confirmed else 12
        bursts = preambles + 1 + -(-(user + 4) // per)
        n = max(1, int(repeat))
        return self.transmit(a, freq, cc,
                             expect_s=n * bursts * 0.06 + (n - 1) * repeat_gap_ms / 1000 + listen_after)

    def listen_start(self, freq, cc, seconds, ambe_out=None):
        """A bench_tx listen job in the background (receive only): what the receive board's channel hears, at once (no
        modem to wait for). listen_result() collects its JSON lines."""
        self._need_lease()
        extra = f"--ambe-out {ambe_out} " if ambe_out else ""
        return self._api_job("bench_tx", f"--freq {freq} --cc {cc} {extra}listen --json --seconds {seconds}",
                             seconds, wait_start=False, rx=True)

    def listen_result(self, p, timeout=120):
        try:
            p.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            p.kill()
        p.reader.join(5)
        return jsonl("".join(p.lines))

    def repeater_start(self, rx, tx, cc, seconds, extra=""):
        """A bench_repeater job in the background: a duplex repeater with input rx and output tx (MHz);
        repeater_result() collects its JSON events. extra: more of the job's arguments (e.g. --beacon). Needs the lease
        and --allow-rf. A half-duplex bench board refuses the job: a skip."""
        if not self.allow_rf:
            raise RigError("the bench repeater keys up: needs --allow-rf")
        self._tx_check(tx)
        self._need_lease()
        self._api_claim(rx)
        return self._api_job("bench_repeater", f"--rx {rx} --tx {tx} --cc {cc} --seconds {seconds} --json {extra}", seconds)

    repeater_result = listen_result

    def outbound_start(self, freq, cc, seconds, voice=None):
        """A repeater's idle outbound on freq (MHz) for `seconds` in the background: BS-sync idle bursts on both slots
        with the CACH, no repeater behind it (a bench_tx outbound job). A radio on a split channel
        receiving freq locks to it. voice: calls in it, a list of {slot, src, dst, group, start_s, superframes}. Its
        records (start, one per burst with slot, sc, t; summary) are collected as the job's lines; repeater_result()
        waits for them. Needs the lease and --allow-rf."""
        if not self.allow_rf:
            raise RigError("the bench outbound keys up: needs --allow-rf")
        self._need_lease()
        calls = f" --voice {shlex.quote(json.dumps(voice))}" if voice else ""
        return self._api_job("bench_tx", f"--freq {freq} --cc {cc} outbound "
                                         f"--seconds {seconds}{calls}", seconds, key_s=seconds)


    # ── DMR bursts decoded on the receive board: no raw I/Q, only one record per burst ──
    def can_watch(self, freq, bw_hz=12500.0):
        """True when dmr_watch_start() can decode bursts on freq (with bw_hz around it): inside the receive board's
        window. Otherwise dmr_watch_start() skips."""
        w = self._api_info(rx=True).get("window", {})
        return bool(w.get("enabled", True)) and w.get("lo", 0) + bw_hz / 2e6 <= freq <= w.get("hi", 0) - bw_hz / 2e6

    def bursts_start(self, freq, seconds, cc=None, bursts=None, until_end=False, envelope=False, floor_db=None):
        """The receive board's decoded bursts on freq for `seconds` (the line protocol's bursts op), collected by a thread;
        returns once it is watching, and bursts_result() waits. envelope: with the carrier's keyed segments too, keyed
        from floor_db (carrier_floor_db()) when given, else from the channel's measured floor. No
        session: receiving never waits."""
        self._need_lease()
        L = self._line()
        req = {"op": "bursts", "freq": freq, "seconds": seconds, "until_end": bool(until_end)}
        if cc is not None:
            req["cc"] = cc
        if bursts:
            req["max_bursts"] = bursts
        if envelope:
            req["envelope"] = True
            if floor_db is not None:
                req["floor_db"] = floor_db
        try:
            r = L.Request(L.address(self.api_rx), req)
        except L.BenchLineError as e:
            self._api_fail(e, f"bursts on {freq} MHz")
        r.seconds = seconds
        r.first.wait(10)                # ready: the board is watching before the transmitter keys
        if r.error is not None and r.error.code != "no_signal":
            self._api_fail(r.error, f"bursts on {freq} MHz")
        return r

    def bursts_result(self, p, timeout=120):
        """(burst records, summary) of a bursts_start(): waits for the watch to end. No bursts is an empty list."""
        # The board ends the stream at its seconds; 5 s past that it is ended here
        if not p.wait(min(timeout, p.seconds + 5)):
            p.cancel()
        if p.error is not None and p.error.code != "no_signal":
            self._api_fail(p.error, "bursts")
        rows = [d["burst"] for d in p.replies if "burst" in d]
        summary = next((d["done"] for d in p.replies if "done" in d), {"bursts": len(rows)})
        # Times from the sample count: a board steps its stream's UTC when it drifts from NTP or GNSS, which moves
        # `t` by hundreds of ms inside a transmission with no burst missing
        fs = self._api_info(rx=True).get("window", {}).get("fs")
        sc0 = rows[0].get("sc") if rows and fs else None
        if sc0 is not None:
            summary = dict(summary, edges=self.edges_from_segments(
                [d["segment"] for d in p.replies if "segment" in d], sc0, fs))
        t0 = rows[0]["t"] if rows else 0.0
        out = []
        for r in rows:
            r = dict(r)
            t_rel = (r["sc"] - sc0) / fs * 1e3 if sc0 is not None and "sc" in r else (r.get("t", t0) - t0) * 1e3
            r["t_rel_ms"] = round(t_rel, 3)
            slot_ab = "AB"[int(round(t_rel / 30.0)) % 2]
            # A board's own label comes from its `t`: a UTC step inside the call would split the call in two
            r["slot_ab"] = slot_ab if sc0 is not None else r.get("slot_ab", slot_ab)
            r.setdefault("voice", str(r.get("kind", "")).startswith("VOICE") or (r.get("sync") or "").endswith("VOICE"))
            for k in ("cfo_hz", "level_dbfs", "dev_hz"):
                if r.get(k) is None:
                    r[k] = 0.0
            r.setdefault("lc", None)
            r["fec"] = r.get("fec") or {"fec_ok": None}
            r["sync"] = r.get("sync") or "EMB"
            out.append(r)
        return out, summary

    # The envelope's keying threshold: the bench board's default over its floor, and how far under the carrier it may
    # go at most (what the capture analyzer allows a close receiver)
    ENVELOPE_ON_DB = 10.0
    CARRIER_BELOW_DB = 30.0

    @staticmethod
    def edges_from_segments(segments, sc0, fs):
        """A board's envelope segments as the edges check_tx reads, in ms from the sample count sc0 (the first burst's), so on the
        bursts' time base. A segment cut by the watch or by lost samples, or with a ramp the board couldn't measure,
        has no on_ms: check_tx doesn't judge it."""
        edges = []
        for s in segments:
            e = {"up_ms": round((s["up_sc"] - sc0) / fs * 1e3, 2), "ramp_up_ms": s.get("ramp_up_ms"),
                 "level_dbfs": s.get("level_dbfs"), "steps": s.get("steps", [])}
            whole = not (s.get("open_start") or s.get("open_end") or s.get("gap"))
            if whole and None not in (s.get("on_ms"), s.get("ramp_up_ms"), s.get("ramp_down_ms")):
                e.update(down_ms=round(e["up_ms"] + s["on_ms"], 2), ramp_down_ms=s["ramp_down_ms"], on_ms=s["on_ms"])
            edges.append(e)
        return edges

    @staticmethod
    def analysis_from_bursts(records, summary):
        """The records as one dict: bursts (t, t_ms, slot, family, voice, kind, cc, lc, foff_hz, cach_ts, sync_errors,
        and on a board's BS bursts cach, the decoded CACH: dmr_cach's dict; `slot` is the A/B position on the 30 ms
        grid), summary (counts of each kind) and meta. The edges and the power / overlap summary come from a watch
        with the envelope."""
        import dmr_cach
        slots = dmr_cach.CachDecoder()
        bursts = []
        for r in records:
            fam = r["sync"].split("_")[0].lower()
            bursts.append({"t_ms": r["t_rel_ms"], "slot": r.get("slot_ab"), "family": fam, "voice": r["voice"],
                           "kind": r["kind"], "cc": None if r["cc"] == -1 else r["cc"],    # -1: a voice sync burst has none
                           "lc": r["lc"], "foff_hz": round(r["cfo_hz"]),
                           "cach_ts": r["slot"] if fam == "bs" else None, "level_dbfs": r["level_dbfs"],
                           "sc": r.get("sc"),     # the board's sample counter (32 bits): its time without clock steps
                           "dev_hz": r["dev_hz"], "fec_ok": r["fec"]["fec_ok"], "t": r.get("t"),
                           "sync_errors": r.get("sync_errors", 0)})
            if r.get("cach"):
                bursts[-1]["cach"] = slots.push(int(r["cach"], 16))
        env = summary.get("envelope")
        out = {"bursts": bursts, "edges": [], "summary": {"counts": dict(collections.Counter(b["kind"] for b in bursts))},
               "meta": {"clip_pct": (env or summary).get("clip_pct", 0)}, "source": "bursts", "bursts_summary": summary}
        if env:
            spacing = []
            for slot in {b["slot"] for b in bursts}:
                t = [b["t_ms"] for b in bursts if b["slot"] == slot]
                spacing += [y - x for x, y in zip(t, t[1:]) if 55 <= y - x <= 65]      # same-slot spacing
            out["edges"] = summary.get("edges", [])
            out["summary"].update(overlaps=env["overlaps"], power_steps=env["power_steps"],
                                  unexplained_carrier=env["unexplained_carrier"])
            if spacing:
                out["summary"]["same_slot_spacing_ms"] = {
                    "n": len(spacing), "mean": round(statistics.fmean(spacing), 3),
                    "sd": round(statistics.pstdev(spacing), 3)}
        return out

    @staticmethod
    def carrier_floor_db(sdr):
        """The floor to key a transmitter's envelope from, given a watch of it: the channel's, raised to
        CARRIER_BELOW_DB + ENVELOPE_ON_DB under the carrier when the receiver is close. Keyed from a floor far under the
        carrier, an envelope follows the transmitter's skirt and the receiver's own quantization, not its power mask."""
        env = sdr["bursts_summary"]["envelope"]
        levels = [e["level_dbfs"] for e in sdr["edges"] if e.get("level_dbfs") is not None]
        if not levels:
            return env["floor_db"]
        return max(env["floor_db"], max(levels) - SdrBench.CARRIER_BELOW_DB - SdrBench.ENVELOPE_ON_DB)

    def dmr_watch_start(self, rdir, freq, seconds, cc=None, name="cap0", waveform=False, floor_db=None):
        """Watch freq for DMR bursts for `seconds`, started before the transmitter keys up, decoded on the bench: only
        JSON comes back. Skips where the bench can't. Finish with dmr_watch_result(). waveform: the keying edges too
        (need_dmr_waveform() first), the board's envelope, keyed from floor_db when given. rdir and name are unused."""
        if waveform:
            self.need_dmr_waveform(freq)
        elif not self.can_watch(freq):
            skip("bench", f"the bench can't decode bursts on {freq} MHz")
        return {"p": self.bursts_start(freq, seconds, cc=cc, envelope=waveform, floor_db=floor_db), "freq": freq, "cc": cc}

    def dmr_watch_wait(self, w, timeout=120):
        """Nothing to wait for here: a burst watch ends in dmr_watch_result()."""

    def dmr_watch_result(self, w, timeout=120):
        """A dmr_watch_start()'s bursts: analysis_from_bursts()."""
        rows, summary = self.bursts_result(w["p"], timeout)
        if summary.get("complete") is False:    # a burst the receiver lost would read as one the radio didn't send
            skip("bench", f"the bench board lost samples while watching bursts ({summary.get('lost')}); "
                          "it can't judge the radio")
        return self.analysis_from_bursts(rows, summary)

    def need_dmr_waveform(self, freq):
        """Skip now, before the radio keys, when the waveform can't be measured on freq: it needs a bench board with
        the envelope and freq inside its receive window."""
        if not self.api:
            skip("bench", "the keying edges come from a bench board's envelope (--bench-api)")
        if "bursts_envelope" not in self._api_info(rx=True).get("features", []):
            skip("bench", f"the bench board {self.api_rx} has no burst envelope (bursts_envelope)")
        if not self.can_watch(freq):
            skip("bench", f"{freq} MHz is outside the bench board's receive window")

    def need_bursts_cach(self, freq):
        """Skip now, before the radio keys, when bursts on freq won't carry their CACH: a bench board's feature."""
        if not self.api:
            skip("bench", "the CACH comes from a bench board's bursts (--bench-api)")
        if "bursts_cach" not in self._api_info(rx=True).get("features", []):
            skip("bench", f"the bench board {self.api_rx} doesn't report the CACH (bursts_cach)")
        if not self.can_watch(freq):
            skip("bench", f"{freq} MHz is outside the bench board's receive window")

    APRS_RX_BW = 25000.0        # Hz: the board's FM channel filter for an AFSK job

    def aprs_rx_start(self, freq, seconds, bw=APRS_RX_BW):
        """The receive board's own Bell 202 / AX.25 decode (an FM rx job with "aprs": true, the gateway's
        bench-api.md 14.6) on freq (MHz) for `seconds` from now, in the background; returns once the board receives,
        so the radio can key next. No raw I/Q comes back. Finish with aprs_rx_result(). The FM tests' squelch: the
        board's default (10 dB over the floor) shut out a radio on its lowest power."""
        job = self.fm_rx_start(freq, seconds, bw=bw, aprs=True, squelch_over_db=FM_SQUELCH_DB)
        job.seconds = float(seconds)
        return job

    def aprs_rx_result(self, job, timeout=None):
        """The frames and segments of an aprs_rx_start() as aprs_afsk_check.py's JSON: waits for the job's end (its seconds plus 20 s at most)."""
        done = job.wait(timeout if timeout is not None else job.seconds + 20)
        res = self.aprs_from_records(job.records, done)
        if res is None:     # a board that doesn't know the field ignores it: no frames would read as none sent
            skip("bench", f"the bench board {self.api_rx} doesn't decode APRS (its FM rx summary has no aprs)")
        return res

    @staticmethod
    def aprs_from_records(records, done):
        """An FM rx job's records and done record (with "aprs": true) as aprs_afsk_check.py's JSON: None when the
        summary has no `aprs` (the board doesn't decode it). Each frame keeps the board's names and units: deviation
        in Hz (peak_dev_hz the 99.9th percentile of the audio, max_dev_hz, rms_dev_hz, mark_dev_hz, space_dev_hz
        each tone's level), mark_hz / space_hz the measured tone frequencies, twist_db mark over space (dB),
        txdelay_flags / txdelay_ms the flags back to back before it. t_start_s / t_end_s are the board's t0 / t1 (s
        from the stream's start, the first and last bit). The board measures neither the carrier to the first frame
        bit (keyup_to_data_ms) nor the phase at the tone changes (phase_*): those keys are absent. segments: the
        runs of blocks with carrier (start, end, mean carrier offset, median power), floor_dbfs the summary's
        noise_dbfs; fcs_bad: the frames between flags whose FCS failed."""
        done = done or {}
        summary = done.get("summary") or {}
        if not isinstance(summary.get("aprs"), dict):
            return None

        def octet(v):
            if isinstance(v, str):
                return int(v, 0) if v.lower().startswith("0x") else int(v, 16)
            return v

        frames = []
        for rec in records:
            a = rec.get("aprs") if isinstance(rec, dict) else None
            if not a:
                continue
            f = {k: v for k, v in a.items() if k not in ("t0", "t1")}
            digis = a.get("digis") or []
            f["digis"] = [d for d in digis.split(",") if d] if isinstance(digis, str) else list(digis)
            f["control"], f["pid"] = octet(a.get("control")), octet(a.get("pid"))
            f["fcs_ok"] = bool(a.get("fcs_ok", True))     # the board sends only frames with a good FCS
            f["t_start_s"], f["t_end_s"] = a.get("t0"), a.get("t1")
            if f.get("txdelay_ms") is None and a.get("txdelay_flags") is not None:
                f["txdelay_ms"] = round(a["txdelay_flags"] * 8 / 1200 * 1000, 1)
            frames.append(f)

        blocks = [r["block"] for r in records if isinstance(r, dict) and isinstance(r.get("block"), dict)]
        step = min((b2["t"] - b1["t"] for b1, b2 in zip(blocks, blocks[1:]) if b2["t"] > b1["t"]), default=0.1)
        segments, run = [], []
        for b in blocks + [None]:
            if b is not None and b.get("carrier"):
                run.append(b)
                continue
            if run:
                cfo = [x["cfo_hz"] for x in run if x.get("cfo_hz") is not None]
                pw = sorted(x["power_dbfs"] for x in run if x.get("power_dbfs") is not None)
                segments.append({"t_start_s": round(run[0]["t"], 3), "t_end_s": round(run[-1]["t"] + step, 3),
                                 "carrier_hz": round(sum(cfo) / len(cfo)) if cfo else 0,
                                 "level_dbfs": round(pw[len(pw) // 2], 1) if pw else None})
                run = []
        return {"source": "board", "seconds": done.get("seconds"), "frames": frames, "segments": segments,
                "floor_dbfs": summary.get("noise_dbfs"), "fcs_bad": summary["aprs"].get("fcs_bad", 0),
                "decoded": summary["aprs"].get("frames", len(frames))}
