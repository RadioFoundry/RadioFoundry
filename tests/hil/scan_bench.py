# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The scan against the SDR bench, shared by the HIL tests (test_radio_features.py, test_scan_speed.py) and the sweep
tool (tools/bench/scan_tune.py): the radio's squelch for a bench run, test zones written over CPS, the scan watched on
the radio's own clock, the bench's call for each channel mode, and a trial (a call keyed while the scan runs: caught or
not, and how long after the key-up). docs/spec/radio-features.md 2.

Needs a bench build (CONFIG_SCAN_BENCH, docs/dev/scan-timing.md): the view keys scan.steps, scan.bench, scan.timing and
bench.rx_ms (channel section), and the debug link's SCAN timing command, which sets a stop's times live (RAM only, 0 =
the board's own).
"""

import contextlib
import itertools
import json
import os
import random
import statistics
import sys
import threading
import time

import rfoundry_hil  # noqa: F401  (tools/ on the path)
import cps_client
import hil_zone
from hil_run import RigError
from rfoundry_debug import as_int


class SetupError(Exception):
    """The radio or its codeplug can't take the test as asked (no free channels, no free zone, a missing key): a
    test skips on it, the tool stops"""


class BenchCallError(RigError):
    """The bench didn't send a call (a refused or failed job): the call is sent again, not counted"""


# ── the squelch: test_radio_features.py's, wrapped ───────────────────────

# The loosest level that stays shut on the radio's noise (with test_radio_features' margin), and the radio's own
# squelch set for a block (in the VFO, so a scan's stops keep it)
from test_radio_features import _quiet_squelch as quiet_squelch, squelch_at  # noqa: E402,F401
from test_radio_features import SQL_OPEN_L1, SQL_PER_LEVEL, SQL_LEVELS  # noqa: E402
from test_radio_features import settings  # noqa: E402


def scan_settings(radio):
    """The user's scan settings out of the way for a block: resume after the carrier (resume "stop" ends the scan on
    the first call), no priority channel (its extra visits change the round)"""
    return settings(radio, scan_resume=1, scan_priority=0)


def open_below(level):
    """The noise reading under which squelch level opens (radio_sm_squelch_open_below)"""
    return 255 if level == 0 else SQL_OPEN_L1 - SQL_PER_LEVEL * (min(level, SQL_LEVELS) - 1)


# ── test zones in the codeplug image ────────────────────────────────────

def free_channels(img, n):
    """The n highest free channel numbers, every bank searched from the top down, none that a zone of the user's lists"""
    listed = hil_zone._listed_by_user(img)
    free = [k for k in range(1, hil_zone.CHANNELS + 1) if not hil_zone._used(img, k) and k not in listed]
    if len(free) < n:
        raise SetupError(f"the codeplug has {len(free)} free channels, the zone needs {n}")
    return free[-n:] if n else []


def put_channel(img, n, record, name=None):
    """Channel n's record (cps_client._channel_record), marked in use"""
    bitmap, a = cps_client.channel_addr(n)
    img[a:a + cps_client.CHANNEL_SIZE] = record
    if name is not None:
        cps_client.set_channel_name(img, n, name)
    i = (n - 1) % cps_client.CHANNELS_PER_BANK
    img[bitmap + i // 8] |= 1 << (i % 8)


def add_zone(img, name, numbers):
    """A zone called name holding the channel numbers in order, in the slot after the last zone in use (the user's
    zones keep their index). Returns the slot"""
    per, size = (80, 0xB0) if img[0x806F] <= 4 else (16, 0x30)	# the 80- or 16-channel layout (cps_client.zones)
    numbers = list(numbers)
    if len(numbers) > per:
        raise SetupError(f"the codeplug's zones hold {per} channels, {len(numbers)} wanted")
    slot = max((z for z in range(hil_zone.ZONE_SLOTS) if hil_zone._zone_used(img, z)), default=-1) + 1
    if slot >= hil_zone.ZONE_SLOTS:
        raise SetupError("the codeplug has no free zone after its last one")
    base = cps_client.ZONE_DATA + slot * size
    zone = name.encode("ascii").ljust(16, b"\xff") + b"".join(n.to_bytes(2, "little") for n in numbers)
    img[base:base + size] = zone.ljust(size, b"\0")
    img[cps_client.ZONE_BITMAP + slot // 8] |= 1 << (slot % 8)
    return slot


def go_to_zone(radio, name):
    """Select the zone called name and its first channel; returns its size"""
    count = as_int(radio.core().get("zone_count"), 0)
    radio.leave_vfo()
    for i in reversed(range(count)):        # add_zone puts it last
        v = radio._req_until(lambda: radio.link.zone(i), lambda x: x.get("zone_index") == str(i), f"zone {i}")
        if v.get("zone_name") == name:
            radio.link.zone_pos(0)
            return as_int(v.get("zone_size"), 0)
    raise SetupError(f"the radio shows no zone named {name!r} after the write")


# ── the bench zone: channels across a band, the modes in turn ───────────

ZONE_NAME = "HIL scan bench"        # a harness name (hil_zone.SCRATCH_ZONES): Radio.hil_edit takes it back
# The modes a bench zone can hold: FM with no tone, FM with a CTCSS RX tone, DMR simplex, DMR on a duplex (repeater)
# channel, P25, NXDN (4800 bit/s). The channels alternate between the band's halves so every step is a long retune
MODES = ("fm", "ctcss", "dmr", "dmr_rpt", "p25", "nxdn")
# ("ysf" too, only when asked for by name: its calls carry a callsign, Signals.callsign)
STORED = {"p25": "P25", "nxdn": "NXDN", "ysf": "YSF"}     # the modes a stored channel's tag carries: their feature, and the
                                            # codeplug settings area must be valid so the restore takes the tag back
CTCSS_HZ = 100.0                    # the tone channel's RX tone; the bench sends it
DMR_CC = 1
IDLE = bytes.fromhex("FF83DF1732094ED1E7CD8A91")      # an idle burst's 96 bits (TS 102 361-1 D.2), data type 9
DMR_TG = 9                          # what a DMR channel with no contact talks to: the bench calls it
P25_NAC = 0x2A5                     # test_p25.py STORED_NAC
P25_TG, P25_SRC = 4001, 1234567
P25_PAIRS_MAX = 4                   # LDU pairs a request holds, header and terminator included (test_p25.RX_PAIRS)
NXDN_SRC = 1001                     # the bench's unit; the channel (test_nxdn.make_nxdn) has its RAN, group 1
NXDN_SYMS_MAX = 8192                # symbols a bench board takes in the request (test_nxdn.FSK4_HEX_MAX)


def sendable(bench, modes):
    """modes without the 4FSK ones (P25, NXDN, YSF) the bench board can't send: SdrBench.tx_start skips the whole test on
    one, the other modes with it. A board whose modem sends only some airs names them (signal_modes.tx_air)"""
    signal = bench._api_info().get("signal_modes") or {}
    airs = (signal.get("tx_air") or STORED) if "fsk4" in signal.get("tx", []) else ()
    return [m for m in modes if m not in STORED or m in airs]


def bcd_tone(hz):
    """A CTCSS tone as the channel record's RX tone word (BCD tenths of Hz)"""
    return int(f"{round(hz * 10):04d}", 16)


def repeater_input(hz, lo_hz, hi_hz):
    """A duplex channel's TX: 5 MHz from its RX, toward the band's other half"""
    return hz + 5_000_000 if hz < (lo_hz + hi_hz) / 2 else hz - 5_000_000


def bench_plan(img, hzs, modes):
    """[(channel number, mode, hz)]: the modes in turn over the frequencies, on free channels"""
    numbers = free_channels(img, len(hzs))
    return [(numbers[i], modes[i % len(modes)], hz) for i, hz in enumerate(hzs)]


def make_bench_zone(img, plan):
    """Edit img: the plan's channels and the zone ZONE_NAME holding them in that order (harness names:
    Radio.hil_edit writes it and takes it back)"""
    lo, hi = min(hz for _, _, hz in plan), max(hz for _, _, hz in plan)
    for k, (number, mode, hz) in enumerate(plan, 1):
        dmr = mode in ("dmr", "dmr_rpt", "p25", "nxdn", "ysf")
        tx = repeater_input(hz, lo, hi) if mode == "dmr_rpt" else hz
        rec = cps_client._channel_record(f"HIL bench {k}", hz, tx, dmr, DMR_CC, 1)
        put_channel(img, number, rec)
        _, a = cps_client.channel_addr(number)
        if mode == "ctcss":
            img[a + cps_client.CH_RX_TONE:a + cps_client.CH_RX_TONE + 2] = bcd_tone(CTCSS_HZ).to_bytes(2, "little")
        if mode == "p25":
            import test_p25
            test_p25.make_p25(img, number, hz)
        if mode == "nxdn":
            import test_nxdn
            test_nxdn.make_nxdn(img, number, hz)
        if mode == "ysf":
            import test_ysf
            test_ysf.make_ysf(img, number, hz)
    return add_zone(img, ZONE_NAME, (n for n, _, _ in plan))


# ── the scan, watched ───────────────────────────────────────────────────

LEVERS = ("settle", "dwell", "fm_probe", "dmr_probe", "air_probe")     # scan_time_t (core/radio/scan.h)
SCAN_PHASES = ("listen", "probe", "hold", "resume", "paused")   # scan.h scan_phase_t, scan.bench's third word


def has_bench_view(radio):
    """A bench build: the scan's bench keys (scan.bench, scan.timing, bench.rx_ms)"""
    return radio.link.view(["channel"]).get("scan.timing") is not None


def set_levers(radio, values):
    """The live levers (ms; a lever left out, or 0, is the board's own)"""
    if not any(values.values()) and not has_bench_view(radio):
        return                      # a default build runs on the board's own
    radio.link.scan_timing(None)
    for k, name in enumerate(LEVERS):
        if values.get(name):
            radio.link.scan_timing(k, values[name])


def scan_start(radio):
    radio.link.scan("zone")
    radio.wait_for(lambda x: x.get("scan") == "zone", 2.0, sections=("features",), what="scan=zone")


def scan_stop(radio):
    radio.link.scan("cancel")
    radio.wait_for(lambda x: x.get("scan") == "off", 3.0, sections=("features",), what="scan off")


def unseen_stops(prev, v, size):
    """The stops the scan made between two polls (Watcher.latest) of a zone of size channels, as listen events: a stop
    shorter than a poll shows only in the count of steps, or in the positions passed over (a default build). Without
    them a call passed by on such a stop would count as held on its first visit. Their times are spread evenly between
    the polls"""
    if not size:
        return []
    k = v[4] - prev[4]
    if (prev[0] + k - v[0]) % size:     # the count and the position from two moments, or no count (a default build)
        k = (v[0] - prev[0]) % size
    return [((prev[0] + j) % size, "listen", round(prev[3] + (v[2] - prev[3]) * j / k), v[3]) for j in range(1, k)]


class Watcher(threading.Thread):
    """Watches the scan from a thread: polls the channel section as fast as the link answers and keeps every change of
    stop or phase as an event (zone position, phase, the phase's start and the poll's time, radio ms). The only reader
    of the link while it runs. size: the zone's channels, for the stops too short for a poll (unseen_stops)"""

    def __init__(self, radio, size=None):
        super().__init__(daemon=True)
        self.radio, self.size = radio, size
        # A default build (no bench keys): the scan's position and phase from the view, timed on the host's clock (to a
        # poll), stops counted as the positions seen change (some missed at short dwells: a lower bound)
        self.default_build = not has_bench_view(radio)
        self._seen, self._since, self._steps, self._holds = None, 0, 0, 0
        self.events = []            # (pos, phase, since_ms, seen_ms)
        self.latest = None          # (pos, phase, since_ms, now_ms, steps, holds)
        self.rx_starts = []         # bench.rx_ms, each value seen: when the radio began to hear a signal (its clock)
        self.pairs = []             # (round trip s, host monotonic at the poll's middle, radio ms)
        self.polls = 0
        self.error = None
        self.stopping = threading.Event()
        self.lock = threading.Lock()

    def read(self):
        if self.default_build:
            return self._read_default_build()
        x = self.radio.link.view(["channel"])
        rx = as_int(x.get("bench.rx_ms"), 0)
        if rx and self.rx_starts[-1:] != [rx]:
            self.rx_starts.append(rx)
        b = [as_int(v, 0) for v in (x.get("scan.bench") or "0,0,0,0,0,0").split(",")]
        phase = SCAN_PHASES[b[2]] if b[2] < len(SCAN_PHASES) else str(b[2])
        return b[5], phase, b[3], b[4], as_int(x.get("scan.steps"), 0), b[0]

    def _read_default_build(self):
        # A request each, the phase first: a hold stays on its position, so the position read after it is the hold's.
        # The other way round a step between the two gives the last stop the next one's hold (a wrong stop)
        x = self.radio.link.view(["features", "core"])     # scan_phase; zone_pos
        now = round(time.monotonic() * 1000)
        pos, phase = as_int(x.get("zone_pos"), 0), x.get("scan_phase") or "listen"
        if (pos, phase) != self._seen:
            if self._seen is not None and pos != self._seen[0]:
                self._steps += 1
            if phase == "hold":
                self._holds += 1
            self._seen, self._since = (pos, phase), now
        return pos, phase, self._since, now, self._steps, self._holds

    def run(self):
        last = prev = None
        try:
            while not self.stopping.is_set():
                a = time.monotonic()
                v = self.read()
                b = time.monotonic()
                with self.lock:
                    self.latest = v
                    self.polls += 1
                    self.pairs = (self.pairs + [(b - a, (a + b) / 2, v[3])])[-40:]
                    if (v[0], v[1], v[2]) != last:
                        if prev is not None:
                            self.events += unseen_stops(prev, v, self.size)
                        self.events.append((v[0], v[1], v[2], v[3]))
                        last = (v[0], v[1], v[2])
                    prev = v
        except Exception as e:      # the link failed: the trials stop on it
            self.error = e

    def stop(self):
        self.stopping.set()
        self.join(5)

    def radio_ms(self, host_t):
        """The radio's clock (ms) at host monotonic time host_t, from the recent poll with the shortest round trip
        (its reading lies within half that of the poll's middle)"""
        with self.lock:
            if self.error:
                raise RuntimeError(f"the scan watch lost the radio: {self.error}")
            rtt, mid, ms = min(self.pairs)
        return ms + (host_t - mid) * 1000.0

    def since(self, ms):
        """Events whose phase started at or after radio time ms"""
        with self.lock:
            return [e for e in self.events if e[2] >= ms]

    def wait(self, pred, timeout, what):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            with self.lock:
                v = self.latest
            if self.error:
                raise RuntimeError(f"the scan watch lost the radio: {self.error}")
            if v is not None and pred(v):
                return v
            time.sleep(0.02)
        raise RuntimeError(f"timed out waiting for {what}")


def idle_watch(watch, seconds):
    """Stops per second, the holds (false stops: the bench is silent) and the probes per zone position over seconds.
    A position that probes with the bench silent hears something there (noise over the squelch, a spur, another
    user): each probe slows the round"""
    with watch.lock:
        _, _, _, t0, s0, _ = watch.latest
    time.sleep(seconds)
    with watch.lock:
        _, _, _, t1, s1, _ = watch.latest
    events = watch.since(t0)
    holds = [e for e in events if e[1] == "hold"]
    probes = {}
    for e in events:
        if e[1] == "probe":
            probes[e[0]] = probes.get(e[0], 0) + 1
    return (s1 - s0) * 1000.0 / max(t1 - t0, 1), [{"pos": e[0], "at_ms": e[2]} for e in holds], probes


# ── the bench's calls ───────────────────────────────────────────────────

SPEECH = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "data", "voice", "test_transmission.pcm")


def speech(seconds, level=1.0):
    """The synthesized test speech (tests/data/voice, 8 kHz) from its first word, seconds of it (looped), its peaks at level of
    full scale (the deviation's peak): (rate, int16 samples) for the bench's FM audio"""
    import array
    a = array.array("h")
    with open(SPEECH, "rb") as f:
        a.frombytes(f.read())
    if sys.byteorder != "little":
        a.byteswap()
    peak = max(abs(x) for x in a) or 1
    first = next((i for i, x in enumerate(a) if abs(x) > peak // 10), 0)
    a = a[first:]
    a = (a * (int(seconds * 8000) // len(a) + 1))[:int(seconds * 8000)]     # again from the top: one call, no gap
    k = level * 32767 / peak
    return 8000, array.array("h", (max(-32767, min(32767, int(x * k))) for x in a))


class Signals:
    """The bench's call for each mode, keyed in the background. FM's program: fm_signal "speech" (the default: the
    test speech, its peaks at fm_level of the 2.5 kHz deviation, as a talker), "tone" (a steady 1 kHz tone at fm_level:
    full deviation all the time, harder on a noise squelch than any talker) or "carrier" (unmodulated)"""

    def __init__(self, bench, call_s, tmp, fm_signal="speech", fm_level=1.0):
        self.bench, self.call_s, self.tmp = bench, call_s, tmp
        self.fm_audio = speech(call_s, fm_level) if fm_signal == "speech" else None
        self.fm_program = ({"kind": "pcm"} if fm_signal == "speech" else
                           {"kind": "tone", "hz": 1000, "level": fm_level} if fm_signal == "tone" else
                           {"kind": "silence"})
        self.p25 = self.nxdn = self.ysf = None
        self.callsign = None        # the caller in YSF calls
        self.onset = {}             # mode: from key_time's key-up to the carrier at the radio, s (Bench.onsets)

    def key(self, mode, mhz):
        """Key the bench; returns (job, host monotonic time of its started reply, the bench's own started t)"""
        job = self._key(mode, mhz)
        req = job.req
        for r, st in zip(list(req.replies), list(req.stamps)):
            if isinstance(r, dict) and "started" in r:
                return job, st, r.get("t")
        return job, time.monotonic(), None

    def ended(self, mode, mhz):
        """After each call. A gateway's modem keeps the duplex role of a repeater call and refuses FM and 4FSK in it
        until its next simplex DMR transmission: one idle burst on the call's channel, still held there"""
        if mode == "dmr_rpt":
            import dmr_burst
            self.bench.dmr_bursts(mhz, DMR_CC, [dmr_burst.burst(IDLE, 9, DMR_CC)])

    def _key(self, mode, mhz):
        s, dbm = self.call_s, self.bench.power_dbm
        if mode in ("fm", "ctcss"):
            seg = self.fm_program if self.fm_audio is not None else dict(self.fm_program, s=s)
            return self.bench.fm_tx_start(mhz, [seg], max_s=s + 2, audio=self.fm_audio,
                                          ctcss=CTCSS_HZ if mode == "ctcss" else None, power_dbm=dbm)
        if mode == "dmr":
            return self.bench.voice_call(mhz, DMR_CC, DMR_TG, superframes=max(1, round(s / 0.36)), background=True)
        if mode == "dmr_rpt":
            # A repeater keying up with a call on TS1: BS sync on both slots with the CACH, the call 200 ms in
            sf = max(1, round((s - 0.6) / 0.36))
            call = [{"slot": 1, "src": 9990301, "dst": DMR_TG, "group": True, "start_s": 0.2, "superframes": sf}]
            span = round(0.2 + 6 * 0.06 + sf * 0.36 + 0.3, 1)     # headers and terminators 3 x 60 ms each, a margin
            return self.bench._api_job("bench_tx", f"--freq {mhz} --cc {DMR_CC} outbound --seconds {span:g} "
                                                   f"--voice '{json.dumps(call, separators=(',', ':'))}'", span,
                                       key_s=span)
        if mode == "p25":       # as many LDU pairs as the request holds, repeated for the call's length (test_p25's scan)
            if self.p25 is None:
                import p25tool
                path, exp = os.path.join(self.tmp, "p25.dibits"), os.path.join(self.tmp, "p25.json")
                p25tool.run(["gen", path, exp, "--nac", f"{P25_NAC:x}", "--tg", P25_TG, "--src", P25_SRC,
                             "--pairs", max(1, min(round(s / 0.36), P25_PAIRS_MAX)), "--lead", 96, "--tail", 48])
                with open(exp) as f:
                    n = json.load(f)["total_syms"]
                with open(path, "rb") as f:
                    self.p25 = (n, f.read())
            n, data = self.p25
            reps = max(1, round(s * 4800 / n))
            return self.bench.tx_start("fsk4", mhz, None, air="p25", max_s=reps * n / 4800 + 2, symbols=n,
                                       hex=data.hex(), shape="c4fm", clip_hz=4064, repeat=reps, power_dbm=dbm)
        if mode == "nxdn":      # 4800 bit/s: 2400 symbols/s, 20 ms voice frames, as long as the request holds
            import test_nxdn
            baud, dev = test_nxdn.RATES["4800"]
            if self.nxdn is None:
                import nxdntool
                path, exp = os.path.join(self.tmp, "nxdn.dibits"), os.path.join(self.tmp, "nxdn.json")
                frames = round(s / 0.02)
                while True:         # shortened until it fits the request
                    nxdntool.run(["gen", path, exp, "--ran", test_nxdn.STORED_RAN, "--group", 1, "--src", NXDN_SRC,
                                  "--voice-frames", frames, "--lead", baud // 4])
                    with open(path, "rb") as f:
                        data = f.read()
                    if len(data) * 4 <= NXDN_SYMS_MAX or frames <= 20:
                        break
                    frames = frames * NXDN_SYMS_MAX // (len(data) * 4) - 1
                self.nxdn = (len(data) * 4, data)
            n, data = self.nxdn
            return self.bench.tx_start("fsk4", mhz, None, air="nxdn", max_s=n / baud + 2, symbols=n,
                                       hex=data.hex(), shape=test_nxdn.SHAPE, baud=baud, dev_hz=dev, clip_hz=4064,
                                       power_dbm=dbm)
        if mode == "ysf":       # the call repeats for the call's length (test_ysf_scan_from_bench)
            import test_ysf
            if not self.callsign:
                raise SetupError("ysf calls need a callsign (--callsign)")
            if self.ysf is None:
                import ysftool
                path = os.path.join(self.tmp, "ysf.dibits")
                ysftool.gen(path, self.callsign, test_ysf.STORED_RX_DGID, test_ysf.RX_POS_FRAMES, "dn", None,
                            ysftool.SPEECH)
                with open(path, "rb") as f:
                    self.ysf = f.read()
            n = len(self.ysf) * 4
            reps = max(1, round(s * test_ysf.BAUD / n))
            return self.bench.tx_start("fsk4", mhz, None, air="ysf", max_s=reps * n / test_ysf.BAUD + 2, symbols=n,
                                       hex=self.ysf.hex(), shape="rrc", baud=test_ysf.BAUD, dev_hz=test_ysf.DEV_HZ,
                                       clip_hz=4064, repeat=reps, power_dbm=dbm)
        raise ValueError(mode)


def key_time(job, t_started, bench_t, rx):
    """The key-up on the host's monotonic clock and how it was found: a tx op's on-air start (its done reply's
    arrival less on_air_s: the bench's own count, past the queue and the retune), else the RF onset the bench's
    receiver saw when its clock is the started reply's, else the started reply"""
    req = job.req
    for r, st in zip(list(req.replies), list(req.stamps)):
        d = r.get("done") if isinstance(r, dict) else None
        if isinstance(d, dict) and d.get("on_air_s"):
            return st - float(d["on_air_s"]), "on_air"
    if rx is not None and bench_t is not None:
        on = next((r["block"]["t"] for r in rx.records if "block" in r and r["block"].get("carrier")), None)
        if on is not None and abs(on - bench_t) < 30:         # the same clock: a UTC t from both
            return t_started + (on - bench_t), "rf"
    return t_started, "started"


def _done(job):
    req = getattr(job, "req", None)
    return req.done.is_set() if req is not None else job.poll() is not None


def finish(job, timeout):
    """Wait for a call's job to end. A tx op's wait raises when it failed; a bench_tx job's only returns its exit code"""
    job.wait(timeout)
    code = getattr(job, "returncode", None)
    if code:
        raise RigError(f"the bench's job failed ({code}): {''.join(job.lines)[-400:]}")


def carrier_key(signals, mode, job, t_started, bench_t, rx):
    """key_time moved to the carrier the radio hears (signals.onset, Bench.onsets): the board's count starts at the
    job, some 100 ms before its RF"""
    t, how = key_time(job, t_started, bench_t, rx)
    return (t, how) if how == "rf" else (t + signals.onset.get(mode, 0.0), how)


def trial(watch, signals, pos, mode, hz, call_s, hear=None):
    """Key the bench on the channel at zone position pos for a call while the watch follows the scan. hear: the bench,
    when it has a receive channel there, to time the key-up's RF and check the call went out. Returns a dict: ms (from
    the key-up to the hold on pos, None for a miss), wrong (positions held on first), key_ms (the key-up after the
    request), key_from, trace (what the scan did on pos after the key-up: l listen, p probe, h hold, - left; ms)"""
    rx = None
    if hear is not None:
        with contextlib.suppress(Exception):
            rx = hear.fm_rx_start(hz / 1e6, call_s + 3.0, block_s=0.01)
    t_req = time.monotonic()
    try:
        job, t_started, bench_t = signals.key(mode, hz / 1e6)
    except SetupError:
        raise
    except Exception as e:      # refused, or it never started
        if rx is not None:
            rx.kill()
        raise BenchCallError(f"{mode} call on {hz / 1e6:.4f}: {e}") from e
    floor_ms = watch.radio_ms(t_req)        # holds from the request on count
    while not _done(job) and time.monotonic() - t_req < call_s + 15:
        if any(e[1] == "hold" and e[0] == pos for e in watch.since(floor_ms)):
            break
        time.sleep(0.02)
    try:
        finish(job, call_s + 30)
        signals.ended(mode, hz / 1e6)
    except Exception as e:      # the call didn't go out as asked: no result, never a miss of the radio's
        watch.wait(lambda v: v[1] in ("listen", "probe"), 20.0, "the scan moving on")
        raise BenchCallError(f"{mode} call on {hz / 1e6:.4f}: {e}") from e
    if rx is not None:
        with contextlib.suppress(Exception):
            rx.wait(call_s + 15)
    t_key, how = carrier_key(signals, mode, job, t_started, bench_t, rx)
    key_ms = watch.radio_ms(t_key)
    if rx is not None:      # what the bench's own receiver heard of the call: did the signal go out on the channel
        bl = [r["block"] for r in rx.records if "block" in r]
        how += f", bench heard {sum(1 for x in bl if x.get('carrier'))}/{len(bl)} blocks"
    held, wrong = None, set()
    for at, phase, since, _ in watch.since(floor_ms):
        if phase != "hold":
            continue
        if at == pos and held is None:
            held = round(since - key_ms)
        elif at != pos and held is None:
            wrong.add(at)
    trace, here = [], False
    for at, phase, since, _ in watch.since(floor_ms):
        if at == pos:
            trace.append((phase[:1], round(since - key_ms)))
            here = True
        elif here:
            trace.append(("-", round(since - key_ms)))
            here = False
        if at == pos and phase == "hold":
            break
    # the hold ends and the scan moves on before the next call (the resume delay)
    watch.wait(lambda v: v[1] in ("listen", "probe"), 20.0, "the scan moving on")
    return {"ms": held, "wrong": sorted(wrong), "key_ms": round((t_key - t_req) * 1000), "key_from": how,
            "trace": trace}


# ── runs over a bench zone ──────────────────────────────────────────────

CALL_TRIES = 3          # times a call the bench failed to send is tried before the run stops
TRIAL_S = 10            # a trial's time beside its call: the wait before it, the key-up, the scan's resume delay, a retry


@contextlib.contextmanager
def lease_for(bench, seconds):
    """The bench's lease, long enough for seconds of calls: a set's length goes with the zone's channels and the calls
    on each, and the board ends a session at its limit (SdrBench.lease_max, 300 s in a HIL run), mid-set"""
    was = bench.lease_max
    bench.lease_max = max(was, round(seconds))
    try:
        with bench.lease():
            yield
    finally:
        bench.lease_max = was


class Bench:
    """One radio on its bench zone (plan: [(number, mode, hz)] in zone order) and the bench: parked decode times and
    timing sets. say: where progress lines go (print, or nothing); log: a file for results.jsonl lines, or None"""

    def __init__(self, radio, bench, signals, plan, call_s=4.0, idle_s=8.0, hear=False, say=print, log=None):
        self.radio, self.bench, self.signals, self.plan = radio, bench, signals, plan
        self.call_s, self.idle_s, self.hear, self.say, self.log = call_s, idle_s, hear, say, log
        self.rows = []

    def _write(self, obj):
        if self.log is not None:
            self.log.write(json.dumps(obj) + "\n")
            self.log.flush()

    def onsets(self, modes, sql, reps=3):
        """signals.onset for each of modes: the radio in the VFO in FM on the zone's first frequency, a call of the mode
        keyed there, and the time to its noise reading falling under the squelch line of level sql (any carrier quiets
        it; read on the host's clock, to a poll). Without it a stop that ended before the RF began counts as a call the
        scan passed by, one in four on a small zone"""
        radio, hz = self.radio, self.plan[0][2]
        radio.link.vfo(True)
        time.sleep(0.5)
        v = radio.core()
        hz0, tx0, mode0 = as_int(v.get("rx_hz"), 0), as_int(v.get("tx_hz"), 0), v.get("mode")
        try:
            radio.link.vfo_set(hz)
            radio.link.dmr_fields(mode="fm")
            time.sleep(0.6)
            for m in modes:
                got = []
                for _ in range(reps):
                    heard = None
                    with self.bench.lease():
                        job, t_started, bench_t = self.signals.key(m, hz / 1e6)
                        while heard is None and not _done(job):
                            if as_int(radio.core().get("noise"), 255) < open_below(sql):
                                heard = time.monotonic()
                        finish(job, self.call_s + 30)
                        self.signals.ended(m, hz / 1e6)
                    if heard is None:
                        raise SetupError(f"the radio, parked in FM, hears no carrier of a {m} call on {hz / 1e6:.4f}")
                    got.append(heard - key_time(job, t_started, bench_t, None)[0])
                    time.sleep(0.6)
                self.signals.onset[m] = max(0.0, statistics.median(got))
                self.say(f"  onset {m:7}: the carrier {self.signals.onset[m] * 1000:.0f} ms after the key-up "
                         f"({min(got) * 1000:.0f}-{max(got) * 1000:.0f})")
                self._write({"onset": {"mode": m, "ms": [round(g * 1000) for g in got]}})
        finally:
            if hz0:
                radio.link.vfo_set(hz0, tx0 or None)    # without the TX frequency a split VFO comes back simplex
            if mode0:
                radio.link.dmr_fields(mode=mode0)
            radio.leave_vfo()

    def timing(self, label, modes, reps, levers=None, trace=False):
        """Trials of the plan's channels of modes, reps calls each, with the levers (ms; none: the board's own); a row
        per mode: rate (stops/s with the bench silent), false (holds then), trials"""
        radio = self.radio
        set_levers(radio, levers or {})
        scan_start(radio)
        watch = Watcher(radio, len(self.plan))
        watch.start()
        by_mode = {m: [] for m in modes}
        try:
            watch.wait(lambda v: True, 5.0, "the first scan poll")
            rate, false, probes = idle_watch(watch, self.idle_s)
            noisy = ", ".join(f"{self.plan[p][2] / 1e6:.4f} x{n}" for p, n in sorted(probes.items())
                              if p < len(self.plan))
            self.say(f"{label}: {rate:.1f} stops/s, {len(false)} false stops" +
                     (f", probes with the bench silent: {noisy}" if noisy else ""))
            order = [(pos, m, hz) for pos, (_, m, hz) in enumerate(self.plan) if m in modes] * reps
            random.shuffle(order)
            with lease_for(self.bench, len(order) * (self.call_s + TRIAL_S)):
                for pos, m, hz in order:
                    time.sleep(random.uniform(0.1, 1.0))      # a random point of the scan's round
                    for again in range(CALL_TRIES):
                        try:
                            t = trial(watch, self.signals, pos, m, hz, self.call_s, self.bench if self.hear else None)
                            break
                        except BenchCallError as e:
                            self.say(f"  the bench failed, not counted: {e}")
                            self._write({"bench_error": str(e)})
                            if again == CALL_TRIES - 1:
                                raise
                    t.update(pos=pos, mhz=hz / 1e6)
                    by_mode[m].append(t)
                    self.say(f"  {m:7} {hz / 1e6:.4f} " +
                             (f"tripped {trip(t)} ms after the scan reached it" +
                              ("" if first_visit(t) else ", a later visit") if t["ms"] is not None else "MISSED") +
                             (f", held first on {t['wrong']}" if t["wrong"] else "") +
                             ("  [" + " ".join(f"{p}{v}" for p, v in t["trace"]) + "]" if trace else ""))
        finally:
            watch.stop()
            scan_stop(radio)
            set_levers(radio, {})
        rows = []
        for m in dict.fromkeys(modes):      # once each: a mode can be named more than once in the zone
            row = {"mode": m, "label": label, "levers": levers or {}, "rate": rate, "false": false,
                   "idle_probes": {str(k): v for k, v in probes.items()}, "trials": by_mode[m]}
            rows.append(row)
            self._write(row)
        self.rows += rows
        return rows

    def gate(self, modes, sql, reps=1, open_share=0.5):
        """Each channel of modes, parked (no scan), checked for a clean signal before any timing: FM and CTCSS a call
        whose noise reading's median sits under the squelch line of level sql and whose squelch is open open_share of
        the call (a CTCSS channel's squelch can drop out within a call while the noise reading stays clean: the RF is
        what this checks); DMR a call heard (parked). A channel failing it has an RF problem there (a weak spot of the bench, a
        spur), which would read as a scan miss. Returns {hz: why} for the channels that failed"""
        radio, bad = self.radio, {}
        line = open_below(sql)
        dig = [m for m in modes if m not in ("fm", "ctcss")]
        if dig:
            for r in self.parked(dig, reps):
                if r["heard_ms"] is None:
                    bad[round(r["mhz"] * 1e6)] = f"{r['mode']} call not heard parked"
        for pos, (_, m, hz) in enumerate(self.plan):
            if m not in ("fm", "ctcss") or m not in modes:
                continue
            radio.link.zone_pos(pos)
            radio.wait_for(lambda x: x.get("zone_pos") == str(pos), 3.0, what=f"zone position {pos}")
            time.sleep(0.8)
            for _ in range(reps):
                reads = []
                with self.bench.lease():
                    job, _, _ = self.signals.key(m, hz / 1e6)
                    t0 = time.monotonic()
                    while not _done(job) and time.monotonic() - t0 < self.call_s + 5:
                        if 0.5 < time.monotonic() - t0 < self.call_s - 0.2:     # the call itself, not its tail
                            x = radio.core()
                            reads.append((as_int(x.get("noise"), 255), x.get("state") == "rx"))
                        time.sleep(0.05)
                    finish(job, self.call_s + 30)
                    self.signals.ended(m, hz / 1e6)
                if not reads:
                    bad[hz] = f"{m}: no readings"
                    self.say(f"  gate {m:7} {hz / 1e6:.4f}: no readings  FAILED")
                    continue
                med = statistics.median(n for n, _ in reads)
                opened = sum(o for _, o in reads) / len(reads)
                ok = med < line and opened >= open_share
                self.say(f"  gate {m:7} {hz / 1e6:.4f}: noise median {med:.0f} (line {line}), open "
                         f"{opened:.0%}" + ("" if ok else "  FAILED"))
                self._write({"gate": {"mode": m, "mhz": hz / 1e6, "noise_med": med, "open": opened, "ok": ok}})
                if not ok:
                    bad[hz] = f"{m}: noise median {med:.0f} over the line {line} or open {opened:.0%}"
                time.sleep(0.8)
        return bad

    def parked(self, modes, reps):
        """No scan: the radio parked on each of the modes' channels in turn, the bench keys a call; the time from the
        key-up to the radio beginning to hear it (bench.rx_ms, its own clock: FM the receiver open with its tone, DMR
        a call playing). The floor any scan's latency sits on. Returns rows: mode, pos, mhz, heard_ms (None: not
        heard)"""
        radio, out = self.radio, []
        for pos, (_, m, hz) in enumerate(self.plan):
            if m not in modes:
                continue
            radio.link.zone_pos(pos)
            radio.wait_for(lambda x: x.get("zone_pos") == str(pos), 3.0, what=f"zone position {pos}")
            time.sleep(1.0)
            for _ in range(reps):
                watch = Watcher(radio)
                watch.start()
                rx = None
                try:
                    watch.wait(lambda v: True, 5.0, "the first poll")
                    with self.bench.lease():
                        if self.hear:
                            with contextlib.suppress(Exception):
                                rx = self.bench.fm_rx_start(hz / 1e6, self.call_s + 3.0, block_s=0.01)
                        time.sleep(0.3)
                        t_req = time.monotonic()
                        floor_ms = watch.radio_ms(t_req)
                        job, t_started, bench_t = self.signals.key(m, hz / 1e6)
                        finish(job, self.call_s + 30)
                        self.signals.ended(m, hz / 1e6)
                        if rx is not None:
                            with contextlib.suppress(Exception):
                                rx.wait(self.call_s + 15)
                    t_key, how = carrier_key(self.signals, m, job, t_started, bench_t, rx)
                    key_ms = watch.radio_ms(t_key)
                    # The first of the call: a squelch that drops out within it begins to hear it again
                    got = next((ms for ms in watch.rx_starts if ms >= floor_ms), None)
                finally:
                    watch.stop()
                ms = round(got - key_ms) if got is not None else None
                row = {"mode": m, "pos": pos, "mhz": hz / 1e6, "heard_ms": ms,
                       "key_ms": round((t_key - t_req) * 1000), "key_from": how}
                out.append(row)
                self._write({"parked": row})
                self.say(f"  parked {m:7} {hz / 1e6:.4f}: " +
                         (f"heard {ms} ms after the key-up" if ms is not None else "NOT HEARD"))
                time.sleep(1.0)
        return out


FIRST_VISIT = 0.75      # clean(): the share of calls held on the scan's first visit after the key-up


def first_visit(t):
    """The call held on the scan's first visit to its channel that began with the carrier up: it left no such visit
    without holding. A visit already under way when the carrier came says nothing about the stop's times"""
    if t["ms"] is None:
        return False
    start = None
    for p, at in t["trace"]:
        if p == "-":
            if start is not None and start >= 0:
                return False
            start = None
        elif start is None:
            start = at
    return True


def trip(t):
    """The trip: from the scan arriving on the call's channel (on the visit that held, or the key-up if it was there
    already) to the hold, ms; None for a miss. What the receiver and the stop's times decide: the wait for the scan to
    come round is the zone's length and where the scan was, not the radio's"""
    if t["ms"] is None:
        return None
    start = None
    for p, at in t["trace"]:
        if p == "-":
            start = None
        elif start is None:
            start = at
        if p == "h":
            return max(0, at - max(start, 0))
    return None


def clean(rows, first=None):
    """Every call caught on its own channel, no false stop, and first of them held on the first visit after the
    key-up: a stop too short to hear the call (a tone not decoded yet) still catches it a round later, but late"""
    first = FIRST_VISIT if first is None else first
    trials = [t for r in rows for t in r["trials"]]
    return all(t["ms"] is not None and not t["wrong"] for t in trials) and not any(r["false"] for r in rows) and \
        sum(first_visit(t) for t in trials) >= first * len(trials)


def summary(rows):
    """Per row: (mode, label, caught, calls, held on the first visit, median trip ms, worst trip ms, stops/s, false,
    wrong). The trip (trip()) leaves out the wait for the scan to reach the channel; a call missed on a visit shows in
    the first-visit count"""
    out = []
    for r in rows:
        caught = sum(1 for t in r["trials"] if t["ms"] is not None)
        trips = [x for x in (trip(t) for t in r["trials"]) if x is not None]
        out.append((r["mode"], r["label"], caught, len(r["trials"]), sum(first_visit(t) for t in r["trials"]),
                    statistics.median(trips) if trips else None, max(trips) if trips else None, r["rate"],
                    len(r["false"]), sum(len(t["wrong"]) for t in r["trials"])))
    return out


def table(rows):
    lines = [f"{'mode':7} {'timing':40} {'caught':>7} {'first':>6} {'trip ms':>8} {'max ms':>7} {'stops/s':>8} "
             f"{'false':>5} {'wrong':>5}"]
    for mode, label, n, of, first, med, top, rate, false, wrong in summary(rows):
        med, top = ("-" if x is None else str(round(x)) for x in (med, top))
        lines.append(f"{mode:7} {label:40} {f'{n}/{of}':>7} {f'{first}/{of}':>6} {med:>8} {top:>7} {rate:8.1f} "
                     f"{false:5} {wrong:5}")
    return "\n".join(lines)


def bench_span(radio, bench):
    """(lo, hi) MHz where the bench transmits and the radio receives: the bench's window (info: tx_lo/tx_hi, else
    lo/hi) against the radio's bands (Radio.bands), the widest overlap, all of it: the rig's transmit list says where
    in it the zone goes. None when they share nothing"""
    w = bench._api_info().get("window") or {}
    blo, bhi = w.get("tx_lo") or w.get("lo"), w.get("tx_hi") or w.get("hi")     # tx_*: 0 while the TX is idle
    if not blo or not bhi:
        return None
    best = None
    for r in filter(None, (radio.bands() or "").split(",")):
        lo, _, hi = r.partition("-")
        a, b = max(blo, int(lo) / 1e6), min(bhi, int(hi) / 1e6)
        if b - a > 0 and (best is None or b - a > best[1] - best[0]):
            best = (a, b)
    return best


def alternate(mhz):
    """Frequencies (MHz) as Hz, alternating between the low and the high half of their spread (every step a long
    retune), duplicates dropped"""
    f = sorted(set(round(m * 1e6) for m in mhz))
    half = (len(f) + 1) // 2
    return [x for pair in itertools.zip_longest(f[:half], f[half:]) for x in pair if x is not None]


# ── clear frequencies ───────────────────────────────────────────────────

BUSY_DB = 5             # a frequency whose strength with the bench silent is this far over the others' is in use


def quiet_levels(radio, hzs, reads=15):
    """{hz: median strength (dBm)} with the bench silent, read in the VFO in FM; the VFO's frequency and mode put back
    after"""
    out = {}
    radio.link.vfo(True)
    time.sleep(0.5)
    v = radio.core()
    hz0, tx0, mode0 = as_int(v.get("rx_hz"), 0), as_int(v.get("tx_hz"), 0), v.get("mode")
    try:
        for hz in hzs:
            radio.link.vfo_set(hz)
            radio.link.dmr_fields(mode="fm")
            time.sleep(0.4)
            r = []
            for _ in range(reads):
                r.append(as_int(radio.core().get("rssi_dbm"), -999))
                time.sleep(0.05)
            out[hz] = statistics.median(r)
    finally:
        if hz0:
            radio.link.vfo_set(hz0, tx0 or None)    # without the TX frequency a split VFO comes back simplex
        if mode0:
            radio.link.dmr_fields(mode=mode0)
        radio.link.vfo(False)
    return out


def _clear_alt(radio, hz, used, allowed, floor):
    """The nearest of allowed to hz, not in used, the radio hears nothing on (no stronger than floor + BUSY_DB with the
    bench silent); None when there is none"""
    tries = (a for a in sorted(allowed, key=lambda a: abs(a - hz)) if a not in used)
    return next((a for a in tries if quiet_levels(radio, [a])[a] <= floor + BUSY_DB), None)


def move_frequencies(radio, hzs, bad, allowed, avoid=(), say=print):
    """hzs with each one in bad moved to the nearest clear one of allowed (a rig's transmit list: the bench silent, no
    stronger than the median of hzs), never to one in avoid; none clear: dropped"""
    floor = statistics.median(quiet_levels(radio, hzs).values())
    used, out = set(hzs) | set(avoid), []
    for hz in hzs:
        if hz not in bad:
            out.append(hz)
            continue
        alt = _clear_alt(radio, hz, used, allowed, floor)
        say(f"  {hz / 1e6:.4f} -> " + (f"{alt / 1e6:.4f}" if alt else "no clear frequency near it, left out"))
        if alt:
            out.append(alt)
            used.add(alt)
    return out


def clear_frequencies(radio, hzs, allowed, say=print):
    """hzs with each one the radio hears something on (a spur, another user: its strength BUSY_DB over the median of
    them all, the bench silent) moved to the nearest clear one of allowed (a rig's transmit list); none there: dropped.
    Returns (the frequencies, {hz: what became of it})"""
    levels = quiet_levels(radio, hzs)
    floor = statistics.median(levels.values())
    out, report, used = [], {}, set(hzs)
    for hz in hzs:
        if levels[hz] <= floor + BUSY_DB:
            out.append(hz)
            continue
        moved = _clear_alt(radio, hz, used, allowed, floor)
        report[hz] = {"dbm": levels[hz], "floor": floor, "moved_to": moved}
        say(f"  {hz / 1e6:.4f}: {levels[hz]:.0f} dBm with the bench silent (floor {floor:.0f}): " +
            (f"moved to {moved / 1e6:.4f}" if moved else "no clear frequency near it, left out"))
        if moved:
            out.append(moved)
            used.add(moved)
    return out, report


# ── one run per radio ───────────────────────────────────────────────────

@contextlib.contextmanager
def port_lock(port):
    """Only one scan bench run on a radio's port at a time: a second (another sweep, the HIL test) would take the
    first's replies. port: the one the radio is on (rfoundry_debug.pick_port), by any of its names. Raises SetupError
    when one holds it"""
    import fcntl
    port = str(port)
    name = os.path.basename(os.path.realpath(port) if port.startswith("/") else port)
    path = os.path.join(os.environ.get("XDG_RUNTIME_DIR") or "/tmp", f"rfoundry-scan-bench-{name}.lock")
    f = open(path, "w")
    try:
        try:
            fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            raise SetupError(f"another scan bench run holds {port} ({path})")
        f.write(f"{os.getpid()}\n")
        f.flush()
        yield
    finally:
        f.close()
