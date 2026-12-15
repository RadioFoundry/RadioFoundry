# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Speaker tests by microphone (README.md, "Speaker tests"): opt-in with --microphone, an ALSA capture device
(arecord -D) whose microphone is at the radio's speaker; every test skips (opt_in) without one. Each plays a known
sequence of tones and silences and checks the recording with audio_check.check_tones: every tone as long as asked
(nothing lost at its start or end), its level flat, each silence silent, and no pop or noise burst around it.

test_speaker_beeps_on_air (radio_tx): a DMR over with the talk permit and three beeps in it, all from one detour, so
it runs over the debug link over DMR IP with the cable out (rfoundry_hil.DetourPlan): each beep heard whole at the
speaker, and on a board with a second speaker output (audio.spk_aux) that output used.

test_speaker_beeps: every beep the debug link can ask for, one recording each, patterns read from core/radio/beep.c.
The first beep finds the amplifier as the radio left it; on a radio that keeps it warm (speaker_hang_s), the next
ones find it warm. A board's [hil.limits] can allow, with its reason, beep_lead_pops pops ahead of each beep's first
tone (an amplifier's own turn-on pop, which the beep's silent lead keeps off the tone) and beep_dropouts tone dropouts
in the run; each one allowed is printed.

test_speaker_beep_modes: beeps in the FM VFO and in the DMR VFO: heard in both, clean (audio_check.harmonics_db) and
alike, harmonics and level. A radio whose RF chip sounds the beeps may route them by mode: one's DMR path stepped them.

test_speaker_beep_cold: on a radio with an amplifier hang (beep.hang_s above 0), waits for the hang to run out,
then the shortest beep (key): the lead-in must cover the amplifier's start.

test_speaker_sweep: the speaker test's sweep, 150 Hz to 3.8 kHz (BEEP_SWEEP): prints the speaker's response along it
and fails when the audio jumps on the way to the speaker. By hand on a radio whose cable mutes the speaker:
`rfoundry_debug.py radio beep sweep 15` starts it 15 s later, so the cable can come out first; record it and run
`audio_check.py FILE.wav sweep`.

test_fm_rx_speaker (rf, bench_service): the bench board's FM transmitter sends a carrier, then tone pulses of exact
lengths at several frequencies (--fm-mhz, no sub-audio tone); the radio's VFO receives them. Besides the tones'
checks, nothing may pop as the squelch opens or closes, and a squelch tail after the carrier may last no longer than
the core's squelch takes to close (one poll to see the carrier gone, then RADIO_SQL_CLOSE_POLLS polls of RADIO_POLL_MS,
core/radio/radio_sm.h). A tail is measured while it stays within 10 dB of its peak (audio_check.burst_ms): the room's
echo after it fades for a time set by the room, the volume and the microphone's place. Squelch tail
elimination is not done (docs/spec/radio-features.md 3.5), so the noise until that close is expected; a longer one
(a board whose noise reading lags the carrier) fails, unless the board's [hil.limits] fm_squelch_tail_ms holds it to a
longer one with its reason."""
import math
import os
import shutil
import subprocess
import time

import pytest

from hil_config import rig
import rfoundry_hil
from rfoundry_hil import skip

try:
    import audio_check as A
except ImportError as e:        # audio_check needs numpy
    skip("bench", f"the speaker analysis needs numpy: {e}", module=True)

RATE = 16000


class Microphone:
    def __init__(self, device, where):
        self.device = device
        self.dir = where
        self.n = 0

    def start(self, seconds):
        """Start a recording of seconds; returns (process, path). The device is opened before this returns, so the
        caller can play its sound right away."""
        self.n += 1
        path = os.path.join(self.dir, f"rec{self.n}.wav")
        p = subprocess.Popen(["arecord", "-q", "-D", self.device, "-f", "S16_LE", "-r", str(RATE), "-c", "1",
                              "-d", str(int(seconds + 0.999)), path], stderr=subprocess.PIPE)
        time.sleep(0.3)     # arecord opens the device
        if p.poll() is not None:     # it couldn't open it: unplugged, renamed or busy, the rig's and not the radio's
            skip("bench", f"the microphone isn't usable: arecord -D {self.device}: "
                          f"{p.stderr.read().decode(errors='replace').strip()}")
        return p, path

    def finish(self, p, path):
        p.wait(timeout=30)
        if p.returncode != 0:
            raise RuntimeError(f"arecord -D {self.device}: {p.stderr.read().decode(errors='replace').strip()}")
        return path


@pytest.fixture(scope="module")
def microphone(pytestconfig, tmp_path_factory):
    """The recordings stay in pytest's temporary directory (its last few runs are kept) for a look by hand
    (python3 tests/hil/audio_check.py FILE.wav BEEP)"""
    dev = rig(pytestconfig, "microphone", "the speaker tests need")
    if not shutil.which("arecord"):
        skip("no_hw", "arecord (alsa-utils) isn't installed")
    m = Microphone(dev, str(tmp_path_factory.mktemp("speaker")))
    m.processed = bool(pytestconfig.getoption("--mic-processed"))
    if m.processed:
        print("--mic-processed: tone starts only; lengths and silences are not measured by microphone")
    return m


def _judge(mic, path, segs, **kw):
    """The recording's check: the starts alone when the microphone's processing spoils the rest (--mic-processed)"""
    return A.check_wav_onsets(path, segs) if mic.processed else A.check_wav(path, segs, **kw)


def _check(r, what, path):
    print(f"{what} ({path}):\n{r.report()}")
    return [f"{what}: {p}" for p in r.problems]


def _quiet(what):
    skip("state", f"{what}: the microphone hears too little of the speaker (volume, beep level, placement)")


def _beep_ready(radio):
    f = radio.view(["features"])
    if f.get("beep.built") != "1":
        skip("not_built", "built without CONFIG_BEEP")
    if int(f.get("set.beep_level") or 0) == 0:
        skip("state", "beep level 0")
    if not getattr(radio.link, "air", False):     # over the air keys are refused: the radio stays where it is
        radio.go_home()
    if radio.screen() == "hotspot":
        skip("state", "the radio is in hotspot mode")
    _channel_quiet(radio, 15)


def _channel_quiet(radio, wait_s=0):
    """Skip while the radio receives (traffic on its channel, an open squelch): the speaker plays that too, and the
    recording judges the beep against it. Waits up to wait_s for the channel to go quiet first"""
    end = time.monotonic() + wait_s
    while True:
        state = radio.view(["core"]).get("state")
        if state != "rx":
            return
        if time.monotonic() > end:
            skip("state", f"the radio is receiving (state {state}): traffic on its channel or an open squelch")
        time.sleep(1)


def _patterns(radio):
    """beep.c's patterns as the radio plays them: a radio whose tones take a silent lead (beep.lead_ms) stretches a
    shorter gap before a tone to the lead (beep.h beep_init_tone)"""
    pats = A.beep_patterns()
    lead = int(_audio(radio).get("beep.lead_ms", "0"))
    if not lead:
        return pats
    out = {}
    for name, segs in pats.items():
        out[name] = [(h, max(m, lead) if h == 0 and k + 1 < len(segs) and segs[k + 1][0] else m)
                     for k, (h, m) in enumerate(segs)]
    return out


def _audio(radio):
    """The beep keys of every view section the firmware has (beep.warm is missing on one without an amplifier
    hang): the whole view, as this checkout's section list may be older than the radio's"""
    return {k: v for k, v in radio.view(None).items() if k.startswith("beep.")}


def _stream(radio):
    """The PCM stream's late and dropped blocks and the blocks it played (audio.late, audio.dropped, audio.blocks), or
    None on firmware that doesn't count them"""
    a = radio.view(["audio"])
    if "audio.late" not in a:
        return None
    return int(a["audio.late"]), int(a.get("audio.dropped") or 0), int(a.get("audio.blocks") or 0)


def _block_ms():
    """AUDIO_BLOCK_MS, read from the source so the test copies no number"""
    import re
    src = open(os.path.join(A.ROOT, "hal", "hal_audio.h")).read()
    return int(re.search(r"#define\s+AUDIO_BLOCK_MS\s+(\d+)", src).group(1))


def _play(radio, mic, name, segs):
    """The recording's check, with the stream's own fault added when it played a block late or dropped one: the
    radio's, whatever the microphone made of it"""
    length = sum(ms for _, ms in segs) / 1000
    s0 = _stream(radio)
    p, path = mic.start(length + 1.2)
    radio.link.beep(name)
    r = _judge(mic, mic.finish(p, path), segs)
    _channel_quiet(radio)      # a reception that started during the recording spoils it
    s1 = _stream(radio)
    if s0 is not None and s1 is not None:
        if s1[:2] != s0[:2]:
            r.problems.append(f"the audio stream played {s1[0] - s0[0]} block(s) late and dropped {s1[1] - s0[1]} "
                              f"(audio.late, audio.dropped)")
        # the pattern's length, where the microphone can't say: the stream ran at least that long
        need = math.ceil(length * 1000 / _block_ms())
        if mic.processed and s1[2] - s0[2] < need:
            r.problems.append(f"the audio stream played {s1[2] - s0[2]} blocks, the pattern needs at least {need} "
                              f"(audio.blocks)")
    elif mic.processed:
        print(f"{name}: this firmware has no stream counters: its length and silences are unchecked")
    return r, path


class _Allowances:
    """A board's [hil.limits] beep_lead_pops (per beep) and beep_dropouts (per run), each one used printed"""
    def __init__(self, radio):
        limits = rfoundry_hil.board_hil(rfoundry_hil.board_id(radio.version().get("board"))).get("limits", {})
        self.lead_pops, self.dropouts = (limits.get(k) or {"value": 0, "reason": None}
                                         for k in ("beep_lead_pops", "beep_dropouts"))
        self.dropped = 0

    def apply(self, name, r, mine):
        """mine (_check's problems for r) less what the board allows"""
        first = r.tones[0].start_s if r.tones and r.tones[0].start_s is not None else None
        ahead = [p for p in r.pops if first is not None and p[0] + p[2] / 1000 <= first + 0.005]
        for t0, over, ms in ahead[:int(self.lead_pops["value"])]:
            mine = [p for p in mine if f"a pop or noise burst at {t0:.3f} s" not in p]
            print(f"{name}: the pop {over:.0f} dB over the floor ahead of the first tone allowed (the board's "
                  f"[hil.limits] beep_lead_pops: {self.lead_pops['reason']})")
        for p in [p for p in mine if ": a dropout:" in p]:
            if self.dropped < int(self.dropouts["value"]):
                self.dropped += 1
                mine.remove(p)
                print(f"{p}: allowed (the board's [hil.limits] beep_dropouts: {self.dropouts['reason']})")
        return mine


@pytest.mark.feature("beep")
def test_speaker_beeps(radio, microphone):
    _beep_ready(radio)
    from rfoundry_debug import BEEPS
    pats = _patterns(radio)
    names = [n for n in BEEPS if n in pats]
    assert names, "no beep both in the debug link and in beep.c"
    allow = _Allowances(radio)
    problems, heard = [], 0
    for name in names:
        r, path = _play(radio, microphone, name, pats[name])
        problems += allow.apply(name, r, _check(r, name, path))
        heard += not r.quiet
        radio.wait_for(lambda v: v.get("beep.busy") == "0", 3, sections=("features",), what="the beep finished")
    if not heard:
        _quiet("every beep")
    assert not problems, "\n".join(problems)    # one beep not heard among others is a fault, not the room


# test_speaker_beep_modes
HARM_MIN_HZ = 800       # tones this high and up have their harmonics checked: under it a small speaker's own response
                        # raises the second harmonic (a clean 400 Hz beep about -4 dB on a radio)
HARM_MAX_DB = -3.0      # their harmonics against the tone: clean beeps -6 to -19 dB on a radio (its 1200 Hz tone the
                        # highest, the same in FM and DMR), a stepped one near 0
MODE_HARM_DB = 4.0      # a tone in DMR at most this much more distorted than the same tone in FM (within 0.5 dB on a
                        # radio; its stepped DMR key beep 12 dB more)
MODE_LEVEL_DB = 5.0     # ... and as loud within this (3 dB apart on a radio)
MODE_BEEPS = ("key", "tot_warn", "call_end")


@pytest.mark.feature("beep")
def test_speaker_beep_modes(radio, microphone):
    """Beeps in the FM VFO and in the DMR VFO (same frequency): each checked as in test_speaker_beeps, heard in both
    modes (a DMR channel with no signal holds no beep back), its tones of HARM_MIN_HZ and up clean (harmonics_db
    under HARM_MAX_DB), and each tone in DMR within MODE_HARM_DB of its harmonics and MODE_LEVEL_DB of its level in
    FM. A radio whose RF chip sounds the beeps can route them differently by mode: on one the DMR path stepped them"""
    _beep_ready(radio)
    feats = radio.features()
    if not {"VFO", "FM"} <= feats:
        skip("not_built", "built without the FM VFO")
    pats = _patterns(radio)
    names = [n for n in MODE_BEEPS if n in pats]
    allow = _Allowances(radio)
    modes = ["fm"] + (["dmr"] if {"VFO", "DMR"} <= feats else [])
    if len(modes) == 1:
        print("built without the DMR VFO: FM only")
    problems, got = [], {}      # got[(mode, name, i)] = (plateau dB, harmonics dB)
    with radio.vfo_session():
        L = radio.link
        for mode in modes:
            if radio.core().get("mode") != mode:
                L.dmr_fields(mode=mode)
                radio.wait_for(lambda v: v.get("mode") == mode, what=f"the {mode.upper()} VFO")
            time.sleep(1.0)     # the receive set-up and the modem's start settle
            for name in names:
                r, path = _play(radio, microphone, name, pats[name])
                what = f"{name}, {mode.upper()}"
                problems += allow.apply(what, r, _check(r, what, path))
                if r.quiet:
                    problems.append(f"{what}: not heard" + (" (a radio holds its beeps back while it hears a DMR signal: is "
                                                            "another station on the frequency?)" if mode == "dmr" else ""))
                for i, t in enumerate(r.tones):
                    h = A.harmonics_db(*A.load_wav(path), t.hz, t.start_s, t.end_s)
                    got[(mode, name, i)] = (t.plateau_db, h)
                    print(f"{what}: {t.hz} Hz, level {t.plateau_db if t.plateau_db is None else round(t.plateau_db, 1)}"
                          f" dB, harmonics {'?' if h is None else f'{h:.1f}'} dB")
                    if h is not None and t.hz >= HARM_MIN_HZ and h > HARM_MAX_DB:
                        problems.append(f"{what}: the {t.hz} Hz tone's harmonics are {h:.1f} dB under it, want "
                                        f"{-HARM_MAX_DB:.0f} or more (a stepped or clipped tone)")
                radio.wait_for(lambda v: v.get("beep.busy") == "0", 3, sections=("features",),
                               what="the beep finished")
    if all(v[0] is None for v in got.values()):
        _quiet("every beep")
    for (mode, name, i), (lv, h) in got.items():
        fm = got.get(("fm", name, i))
        if mode == "fm" or fm is None:
            continue
        hz = pats[name][[k for k, (f, _) in enumerate(pats[name]) if f][i]][0]
        if h is not None and fm[1] is not None and h - fm[1] > MODE_HARM_DB:
            problems.append(f"{name}, {hz} Hz: harmonics {h:.1f} dB in {mode.upper()}, {fm[1]:.1f} in FM (at most "
                            f"{MODE_HARM_DB:.0f} dB apart)")
        if lv is not None and fm[0] is not None and abs(lv - fm[0]) > MODE_LEVEL_DB:
            problems.append(f"{name}, {hz} Hz: {lv:.1f} dB in {mode.upper()}, {fm[0]:.1f} in FM (at most "
                            f"{MODE_LEVEL_DB:.0f} dB apart)")
    assert not problems, "\n".join(problems)


@pytest.mark.feature("beep", optional=True)    # only a board with an amplifier hang has one to check
def test_speaker_beep_cold(radio, microphone):
    _beep_ready(radio)
    a = _audio(radio)
    if "beep.warm" not in a:
        skip("no_hw", "no amplifier hang on this radio (no beep.warm view key)")
    if a["beep.warm"] != "0":
        end = time.monotonic() + 90
        print("waiting for the amplifier hang to run out")
        while _audio(radio).get("beep.warm") != "0":
            if time.monotonic() > end:
                skip("state", "the amplifier stayed warm for 90 s (something keeps the radio busy)")
            time.sleep(1)
    pats = A.beep_patterns()
    r, path = _play(radio, microphone, "key", pats["key"])
    problems = _check(r, "key, amplifier cold", path)
    if r.quiet:
        _quiet("key")
    assert _audio(radio).get("beep.warm") == "1", "the beep didn't warm the amplifier"
    assert not problems, "\n".join(problems)


@pytest.mark.feature("beep", optional=True)    # a radio whose beeps are its own tones (beep.tone 1) has no sweep
def test_speaker_sweep(radio, microphone):
    """The speaker test's sweep (BEEP_SWEEP, a tone rising through the band): the speaker's response along it, printed
    for the radio's records, and the sweep whole: audio that jumps (samples lost, repeated or out of order on the way
    to the speaker) spreads energy across the band, which a tone check at a few pitches can miss"""
    _beep_ready(radio)
    if _audio(radio).get("beep.tone") == "1":
        skip("no_hw", "the beeps are the radio's own tones (beep.tone 1): it plays fixed pitches, no sweep")
    from rfoundry_debug import DebugLinkError
    lo, hi, ms = A.sweep_spec()
    length = sum(m for _, m in A.beep_patterns()["sweep"]) / 1000
    p, path = microphone.start(length + 1.5)
    try:
        radio.link.beep("sweep")
    except DebugLinkError as e:
        microphone.finish(p, path)
        skip("not_built", f"no sweep in this firmware ({e})")
    x, fs = A.load_wav(microphone.finish(p, path))
    r = A.check_sweep(x, fs, lo, hi, ms)
    print(f"sweep ({path}):\n{r.report()}")
    if r.quiet:
        _quiet("the sweep")
    assert not r.problems, "\n".join(r.problems)


# Beeps played during a DMR over (test_speaker_beeps_on_air): their order and the pause before each (ms)
ON_AIR_BEEPS = [("tot_warn", 1500), ("battery_low", 1200), ("call_end", 1200)]
ON_AIR_TAIL_MS = 1500


# The run's reply reaches the host up to this long after the radio starts the items (over the air: the reply's data
# burst, the gateway, the radio's wait for it to leave), so the recording starts before the run and the beeps are
# timed from the permit the microphone hears at the key-up
ON_AIR_REPLY_S = 15.0


@pytest.mark.feature("beep")
@pytest.mark.radio_tx
def test_speaker_beeps_on_air(radio, microphone):
    """The talk permit and other beeps while the radio is on air in DMR, heard at the speaker: on a board whose
    stream can't reach the speaker then, through its second output (audio.spk_aux). Over the debug link over DMR IP
    (--radio-port dmrip:ID, debuglink.md 7) on a radio whose cable mutes the speaker; the whole over is one detour
    (rfoundry_hil.DetourPlan), so the link makes three round trips for it, none while keyed. Whether a beep reaches the
    air is not checked here: the mic gate's host test (test_dmr_mic_gate_board) and a decoded copy of the over"""
    _beep_ready(radio)
    core = radio.core()
    if core.get("mode") != "dmr":
        skip("state", "the radio isn't on a DMR channel")
    if radio.view(["dmrip"]).get("dmrip.built") != "1":
        skip("not_built", "built without the debug link over DMR IP (dmrip.built=0): no DETOUR to run the over")
    a0 = radio.view(["audio"])
    pats = A.beep_patterns()
    plan = rfoundry_hil.DetourPlan()
    plan.mark("key")
    length_ms = sum(ms for _, ms in ON_AIR_BEEPS) + ON_AIR_TAIL_MS
    plan.ptt(True, min(length_ms + 2000, 10000))
    for name, before in ON_AIR_BEEPS:
        plan.wait(before)
        plan.mark(name)
        plan.beep(name)
    plan.wait(ON_AIR_TAIL_MS)
    plan.ptt(False, 0)
    rfoundry_hil.tx_freqs(radio.link, "channel")     # the guard's read now, not inside the recording
    p, path = microphone.start(plan.ms / 1000 + ON_AIR_REPLY_S + 4.0)
    t_rec = time.monotonic()
    t0, st = rfoundry_hil.run_detour(radio.link, plan)
    microphone.finish(p, path)
    assert st["failed_item"] == 0 and st["result"] == 0, f"the detour stopped: {st}"
    last = st.get("last") or {}
    assert last.get("tx_count", 1) and not last.get("tx_denied"), f"the radio didn't transmit: {st}"
    x, fs = A.load_wav(path)
    end_s = min(t0 - t_rec + 1.0, len(x) / fs)
    problems, heard = [], 0
    # The permit: the long one as the voice goes on air, or the short one before the key-up (CAP_BEEP_NOT_ON_AIR),
    # between the run's request and its reply
    best = None
    for name in ("tx_permit", "tx_permit_short"):
        r = A.check_tones(x, fs, pats[name], search=(0.0, end_s))
        if not r.quiet and all(t.start_s is not None for t in r.tones):
            best = (name, r)
            break
    if best is None:
        problems.append("the talk permit wasn't heard")
    else:
        print(f"{best[0]} ({path}):\n{best[1].report()}")
        problems += [f"{best[0]}: {q}" for q in best[1].problems]
        heard += 1
        key_s = best[1].tones[0].start_s
        for name, _ in ON_AIR_BEEPS:
            at = key_s + plan.marks[name]
            r = A.check_tones(x, fs, pats[name], search=(at - 0.3, min(at + 1.2, len(x) / fs)))
            problems += _check(r, f"{name} on air", path)
            heard += not r.quiet
    a1 = radio.view(["audio"])
    if a1.get("audio.spk_aux") == "1":
        n = int(a1["audio.spk_aux_sounds"]) - int(a0.get("audio.spk_aux_sounds") or 0)
        print(f"second output: {n} sound(s) in the over")
        if n < 1:
            problems.append("the second output played nothing (audio.spk_aux_sounds)")
    if not heard:
        _quiet("every beep on air")
    assert not problems, "\n".join(problems)


# the bench's FM program: a carrier first (the squelch opens on it), then pulses of exact lengths
FM_LEAD_S = 0.5


def squelch_close_ms():
    """The longest the core's squelch stays open after the carrier: up to one poll before a poll sees the carrier gone,
    then the close polls (read from the core's headers so the test copies no number), plus one pop analysis frame for
    where the burst's edges fall."""
    import re
    src = "".join(open(os.path.join(A.ROOT, "core", "radio", f)).read() for f in ("radio_sm.h", "radio_squelch.h"))
    get = lambda name: int(re.search(rf"#define\s+{name}\s+(\d+)", src).group(1))  # noqa: E731
    return (get("RADIO_SQL_CLOSE_POLLS") + 1) * get("RADIO_POLL_MS") + A.POP_WIN_MS
FM_PROGRAM = [{"kind": "silence", "s": FM_LEAD_S},
              {"kind": "tone", "hz": 1000, "s": 0.30, "level": 0.6},
              {"kind": "silence", "s": 0.20},
              {"kind": "tone", "hz": 600, "s": 0.15, "level": 0.6},
              {"kind": "silence", "s": 0.20},
              {"kind": "tone", "hz": 1500, "s": 0.08, "level": 0.6},
              {"kind": "silence", "s": 0.30},
              {"kind": "tone", "hz": 1000, "s": 0.50, "level": 0.6}]


@pytest.mark.feature("fm")
@pytest.mark.rf
@pytest.mark.bench_service
def test_fm_rx_speaker(radio, sdr_bench, microphone, pytestconfig):
    if not {"VFO", "FM"} <= radio.features():
        skip("not_built", "built without the FM VFO")
    radio.go_home()
    if radio.screen() == "hotspot":
        skip("state", "the radio is in hotspot mode")
    mhz = rig(pytestconfig, "fm-mhz")
    hz = round(mhz * 1e6)
    L = radio.link
    segs = A.program_segs(FM_PROGRAM)[1:]           # the tones from the first one on
    length = sum(p["s"] for p in FM_PROGRAM)
    with radio.vfo_session():
        L.vfo_set(hz)
        radio.wait_for(lambda v: v.get("rx_hz") == str(hz) and v.get("mode") == "fm", what="VFO tuned")
        tone0 = radio.view(["channel"])["ch.rx_tone"]
        try:
            if tone0 != "none:0":
                L.tone(2, "none", 0)
            time.sleep(0.5)
            with sdr_bench.lease():
                p, path = microphone.start(length + 3.0)
                done = sdr_bench.fm_tx_start(mhz, FM_PROGRAM).wait(length + 15)
                microphone.finish(p, path)
        finally:
            if tone0 != "none:0":
                k, v = tone0.split(":")
                L.tone(2, k, int(v))
    _fm_judge(radio, microphone, path, segs, done, f"FM {mhz} MHz")


def _fm_judge(radio, microphone, path, segs, done, label, slack_ms=0):
    """test_fm_rx_speaker's checks of a recording of FM_PROGRAM: the tones, no pop, and a squelch tail no longer than
    the squelch's close time (plus slack_ms, the route to the speaker from a second receiver)"""
    print(f"bench {done}")
    assert not done.get("cut"), f"the bench cut its transmission: {done}"
    # the squelch's opening is in the guard before the first tone, its closing (and any tail) in the one after
    r = _judge(microphone, path, segs, guard_ms=(FM_LEAD_S * 1000 - 50, 900))
    problems = _check(r, label, path)
    if r.quiet:
        _quiet(label)
    end = r.tones[-1].end_s      # the program ends with its last tone: the carrier goes with it
    if end is not None:
        # a tail's own length, without the room's echo after it (audio_check.burst_ms): how long the squelch took
        x, fs = A.load_wav(path)
        freqs = [h for h, _ in segs if h]
        tails = [(t0, over, A.burst_ms(x, fs, freqs, t0, ms), ms) for t0, over, ms in r.pops if t0 > end + 0.02]
        allowed, why = squelch_close_ms() + slack_ms, None
        o = rfoundry_hil.board_hil(rfoundry_hil.board_id(radio.version().get("board"))).get("limits", {}).get(
            "fm_squelch_tail_ms")
        if o:
            allowed, why = o["value"] + slack_ms, o["reason"]
            print(f"squelch tail limit {allowed:.0f} ms from the board's [hil.limits]: {why}")
        if not tails:
            print(f"{label}: no squelch tail")
        for i, (t0, over, ms, echo_ms) in enumerate(tails):
            problems = [p for p in problems if f"at {t0:.3f} s" not in p]     # named below instead
            what = (f"{ms:.0f} ms of noise {over:.0f} dB over the floor ({echo_ms:.0f} ms with the room's echo), "
                    f"{(t0 - end) * 1000:.0f} ms after the last tone")
            if i == 0 and ms <= allowed:
                print(f"squelch tail: {what} (within {allowed:.0f} ms{f': {why}' if why else ', the squelch close time'}"
                      ": expected)")
            else:
                problems.append(f"{label}: a squelch tail: {what}" +
                                (f" (more than {allowed:.0f} ms{f': {why}' if why else ', the squelch close time'})"
                                 if i == 0 else ""))
    assert not problems, "\n".join(problems)


# The second receiver's squelch is its own, by the core's rule (radio_squelch.h); its audio reaches the speaker through
# the main receiver's board, which hears of the squelch closing by the second receiver's next status report
RX2_ROUTE_MS = 60


@pytest.mark.feature("dual_watch")
@pytest.mark.rf
@pytest.mark.bench_service
def test_fm_rx_speaker_second_receiver(radio, sdr_bench, microphone, pytestconfig, backup_dir):
    """test_fm_rx_speaker through a second receiver (hal_rx2.h): dual watch puts it on a stored FM channel on --fm-mhz
    while the main receiver stays on another channel of the zone. Silent before the carrier (its squelch shut), the
    tones whole, and a tail no longer than the core's squelch close time plus RX2_ROUTE_MS. Without such a channel,
    and with --allow-codeplug-write, an FM channel of the current zone is moved to --fm-mhz for the test (backed up
    and restored, test_cps.codeplug_edited)."""
    from test_radio_features import features, need_scan
    need_scan(radio)
    if features(radio).get("dual.receivers") != "2":
        skip("other_board", "no second receiver (board.rx2)")
    radio.go_home()
    if radio.screen() == "hotspot":
        skip("state", "the radio is in hotspot mode")
    mhz = rig(pytestconfig, "fm-mhz")
    hz = round(mhz * 1e6)
    radio.leave_vfo()           # test_fm_rx_speaker leaves it in the VFO
    start = radio.core()        # find_channel leaves the radio in another zone when it finds none
    try:
        pos = radio.find_channel(hz, "fm")
    except AssertionError as e:
        if not pytestconfig.getoption("--allow-codeplug-write"):
            skip("opt_in", f"no stored FM channel on --fm-mhz ({e}); --allow-codeplug-write moves one there")
        _rx2_on_moved_channel(radio, sdr_bench, microphone, mhz, hz, backup_dir, start)
        return
    _rx2_speaker(radio, sdr_bench, microphone, mhz, hz, pos)


def _rx2_on_moved_channel(radio, sdr_bench, microphone, mhz, hz, backup_dir, core):
    """An FM channel of the zone the radio was on (core: its view then), moved to hz (RX and TX) for the test, then the
    codeplug restored"""
    import cps_client
    from test_cps import codeplug_edited, read_backup
    image, _ = read_backup(radio, backup_dir, "rx2probe")
    here = rfoundry_hil.as_int(core.get("channel_number"), 0)
    if core.get("vfo") == "1" or here == 0:
        skip("state", "the radio isn't on a stored channel: no zone to put the FM channel in")
    zone = next((m for _, _, m in cps_client.zones(image) if here in m), None)
    if zone is None:
        skip("state", f"channel {here} is in no zone")
    fm = [n for n in zone if n != here and cps_client.decode_channel(image, n) and
          not cps_client.channel_dmr(image, n)[0]]
    if not fm:
        skip("state", "the zone has no other FM channel to move to --fm-mhz")
    number = fm[0]

    def edit(img):
        cps_client.set_channel_rx(img, number, hz)
        cps_client.set_channel_tx(img, number, hz)
    with codeplug_edited(radio, backup_dir, edit, "rx2fm"):
        radio.go_home()
        pos = radio.find_channel(hz, "fm")
        print(f"channel {number} moved to {mhz} MHz for the test")
        _rx2_speaker(radio, sdr_bench, microphone, mhz, hz, pos)


def _rx2_speaker(radio, sdr_bench, microphone, mhz, hz, pos):
    from test_radio_features import scan_off, settings, wait_features
    other = None
    for p in range(rfoundry_hil.as_int(radio.core().get("zone_size"), 0)):
        if p == pos:
            continue
        radio.link.zone_pos(p)
        radio.wait_for(lambda v: v.get("zone_pos") == str(p), what="another channel of the zone")
        if radio.core().get("rx_hz") != str(hz):
            other = p
            break
    if other is None:
        skip("state", "no other channel of the FM test channel's zone is on another frequency")
    segs = A.program_segs(FM_PROGRAM)[1:]
    length = sum(p["s"] for p in FM_PROGRAM)
    with settings(radio, scan_resume=1):
        radio.link.scan("dual", pos)
        try:
            wait_features(radio, lambda v: v.get("dual.both") == "1", 12.0, "the second receiver on the FM channel")
            time.sleep(0.5)
            with sdr_bench.lease():
                p, path = microphone.start(length + 3.0)
                tx = sdr_bench.fm_tx_start(mhz, FM_PROGRAM)
                seen = set()
                while tx.poll() is None:
                    v = radio.view(["core", "channel"])
                    seen.add((v.get("state"), v.get("rx2.active")))
                    time.sleep(0.05)
                done = tx.wait(15)
                microphone.finish(p, path)
        finally:
            scan_off(radio)
    print(f"(main state, rx2.active) seen: {sorted(seen, key=str)}")
    assert ("idle", "1") in seen, f"the second receiver never opened alone: {sorted(seen, key=str)}"
    _fm_judge(radio, microphone, path, segs, done, f"FM {mhz} MHz, second receiver", slack_ms=RX2_ROUTE_MS)


AM_LEAD_S = 0.5
AM_PROGRAM = [{"kind": "tone", "hz": 1000, "s": 3.0, "level": 1.0}]


@pytest.mark.feature("am_rx")
@pytest.mark.rf
@pytest.mark.bench_service
def test_am_rx_speaker(radio, sdr_bench, microphone, pytestconfig):
    """The bench board's AM (1 kHz at depth 0.3, --am-mhz) received in AM by the VFO: the speaker plays a steady
    1 kHz tone for the carrier's length, with nothing before or after it."""
    from test_am_rx import am_tx_start, am_vfo_ready, tune_am
    mhz, hz = am_vfo_ready(radio, pytestconfig)
    segs = A.program_segs(AM_PROGRAM)
    length = AM_PROGRAM[0]["s"] + 2 * AM_LEAD_S
    with radio.vfo_session():
        tune_am(radio, hz)
        time.sleep(0.5)
        with sdr_bench.lease():
            p, path = microphone.start(length + 3.0)
            done = am_tx_start(sdr_bench, mhz, AM_PROGRAM, depth=0.3, lead_s=AM_LEAD_S, tail_s=AM_LEAD_S).wait(length + 15)
            microphone.finish(p, path)
    print(f"bench {done}")
    assert not done.get("cut"), f"the bench cut its transmission: {done}"
    r = _judge(microphone, path, segs, guard_ms=(AM_LEAD_S * 1000 - 50, 900))
    problems = _check(r, f"AM {mhz} MHz", path)
    if r.quiet:
        _quiet(f"AM {mhz} MHz")
    assert not problems, "\n".join(problems)
