# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""D-STAR DV on the radio (docs/spec/dstar.md 5), through the debug link's dstar and dstar_rx view sections and its
D-STAR command (docs/spec/debuglink.md 3.7, 3.34).

test_dstar_feature_listed: `features=` names DSTAR exactly where the build has D-STAR and the board's air interface
carries it (`dstar.fit`). Nothing is sent.

test_dstar_view_keys: both sections are whole (not cut) and have every key the other tests read.

test_dstar_mode_switch: the channel on view becomes D-STAR by a temporary mode change (op 31); the dstar section must
show the engine running (`dstar.on=1`, no new `begin_fails`). Undoing the change brings the channel's own mode back
with the engine stopped. Nothing is sent.

test_dstar_ur: on a channel in D-STAR for now, UR set through the D-STAR command shows in what PTT sends
(`dstar.tx_ur`, `dstar.ur_mode`): CQ; a link as typed in several ways, a short reflector number filled out
(`REF1C` sends `REF001CL`); unlink, echo and information as one letter in the eighth place; a text that names no
reflector changes nothing; RPT1 and RPT2 set for now show as what PTT sends (`dstar.tx_rpt1`, `dstar.tx_rpt2`,
`dstar.tx_repeater`, `dstar.route_temp`); reply sends the last caller when one was heard; clear temporary brings the
channel's own UR and routing back (and, on a stored channel held in D-STAR for now, the channel's own mode: the test
enters D-STAR again), `channel` the channel's own UR. Nothing is sent.

test_dstar_ur_dual_watch: in a dual watch of that channel and the zone's next one, an echo command chosen through
the D-STAR command is still what PTT sends each time the watch is back on the channel, two rounds at least. Needs a
zone of two channels. Nothing is sent.

test_dstar_station (opt-in: --allow-codeplug-write --callsign CALL): MY (--callsign), a suffix and a message written
to the codeplug's D-STAR record (the CPKV command) show as what PTT sends, without a restart; the record is put back
as it was. Nothing is sent.

test_dstar_tx_refused_no_callsign (opt-in: --allow-rf --allow-codeplug-write --dstar-mhz MHz): with the D-STAR record
taken away (and put back afterwards) the radio shows `dstar.no_call=1`; PTT held 2 s on the VFO must never key, say
why (`tx_deny=no_callsign`) and count no transmission. A regression would key: only on the run's D-STAR frequency, at
the lowest power.

test_dstar_rx_from_bench[header|late|inverted] (opt-in: --allow-rf --allow-service-stop --dstar-mhz MHz --callsign
CALL; the bench transmits, the radio only receives): the VFO on --dstar-mhz in D-STAR while the bench plays one
transmission tools/bench/dstartool.py builds: MY --callsign, suffix RX_SUFFIX, UR CQCQCQ, the message RX_MSG,
RX_FRAMES voice frames (the standard's silence frame). [header] as a radio sends it, [late] without the frame sync
and the coded header (the header comes from the slow data), [inverted] with every bit flipped. Pass criteria: one
transmission counted and shown while heard; its MY, suffix, UR and message; `dstar.late` only for [late]; the
polarity found (-1 for [inverted]); the voice frames less RX_LATE; ended by the end pattern; no lost transmission,
no gap, no missed resync pattern, no voice frame dropped. The bench board sends the bits as two-level FSK at 4800
symbols a second, +-1200 Hz (a 1 positive), without a Gaussian filter: a board that takes no arbitrary symbols
skips.

test_dstar_tx_off_air[cq|echo] (opt-in: --allow-rf --allow-service-stop --dstar-mhz MHz; the radio transmits at the
lowest power, the bench only receives): the VFO on --dstar-mhz in D-STAR keys for PTT_S through the debug link while
the bench records its FM discriminator; dstartool.py decodes it. [echo] sets UR to the echo test for one transmission
first. Pass criteria: one transmission with a coded header whose MY, suffix, UR, RPT1 and RPT2 are what the view
said PTT sends ([echo]: UR seven spaces and E, and the view back on the channel's UR afterwards); the message when
the record has one; about as many voice frames as the transmission is long; no missed resync pattern; the end
pattern; bits not inverted (a 1 is the positive deviation); the deviation of a run of equal bits within DEV_PCT of
1200 Hz; on the radio one transmission counted, the air never dry, no encoded frame dropped. Skipped without a
callsign (`dstar.no_call=1`) or without memory for the voice codec (`dstar.no_voice=1`): PTT is refused.
"""
import array
import contextlib
import time

import pytest

from rfoundry_hil import as_int, skip
from hil_config import rig
from rfoundry_debug import DebugLinkError, ST_UNAVAILABLE

AIR_FIT_RX, AIR_FIT_TX = 0x1, 0x2
BAUD, DEV_HZ = 4800, 1200
BENCH_SHAPE = "nrz"         # the bench board's pulse: it has no Gaussian one, so the bits go out unfiltered (MSK)
PTT_S = 3.0
FRAME_MS = 20.0
MISSING_FRAMES = 15         # the preamble and header take 275 ms of the key-up, the bench's capture edges the rest
DEV_PCT = (80, 120)         # % of 1200 Hz: the bench board's discriminator scale is not calibrated
RX_FRAMES = 63              # three superframes: the message in the first, the header again in the second
RX_PREAMBLE_LATE = 64
RX_SUPERFRAME = 21          # voice frames from one resync pattern to the next
RX_LATE = 4                 # voice frames a receiver may miss at the start of a late entry
RX_SUFFIX = "HIL"
RX_MSG = "RadioFoundry HIL rx"
FSK4_HEX_MAX = 8192         # symbols the bench takes in the request itself (fsk4_bench.py)
STATION_SUFFIX = "HIL"
STATION_MSG = "RadioFoundry HIL"
VIEW_KEYS = ("on", "rx", "played", "late", "no_call", "data", "heard", "no_voice", "tx", "deny", "fit", "my", "suffix",
             "ur", "rpt1", "rpt2", "msg", "repeater", "own", "tx_my", "tx_suffix", "tx_ur", "tx_rpt1", "tx_rpt2", "route_temp",
             "ur_mode", "tx_repeater", "begins", "begin_fails", "rx_calls", "tx_calls", "tx_filler", "rx_chunks",
             "tx_underruns", "tx_syms", "tx_failed")
RX_VIEW_KEYS = ("headers", "headers_bad", "slow_headers", "frames", "syncs", "sync_misses", "late_entries", "ends",
                "losts", "gaps", "polarity", "hdr_corrected", "voice_in", "voice_frames", "voice_bad",
                "voice_concealed", "voice_underruns", "voice_overflows", "voice_bit_errors", "voice_peak",
                "voice_tx_frames", "voice_tx_encoded", "voice_tx_dropped", "voice_mic_peak", "voice_tx_skipped",
                "late_held", "late_dropped")
COUNTERS = ("rx_calls", "tx_calls", "tx_underruns", "tx_failed", "tx_filler", "headers", "headers_bad", "slow_headers",
            "frames", "syncs", "sync_misses", "late_entries", "ends", "losts", "gaps", "voice_in", "voice_bad",
            "voice_overflows", "voice_underruns", "voice_tx_frames", "voice_tx_encoded", "voice_tx_dropped", "voice_tx_skipped", "tx_syms")
SECTIONS = ("core", "dstar", "dstar_rx")


def dstar_view(radio):
    """The dstar section of a radio that runs D-STAR; skips where the build or the board doesn't"""
    radio.go_home()
    if radio.core().get("hotspot") == "1":
        skip("state", "the radio is in hotspot mode")
    v = radio.view(["dstar"])
    if v.get("dstar.built") != "1":
        skip("not_built", "built without CONFIG_DSTAR")
    if (as_int(v.get("dstar.fit")) or 0) & (AIR_FIT_RX | AIR_FIT_TX) == 0:
        skip("no_hw", "the radio's air interface doesn't carry D-STAR")
    return v


def grew(v0, v1):
    return {k: (as_int(v1.get(f"dstar.{k}")) or 0) - (as_int(v0.get(f"dstar.{k}")) or 0) for k in COUNTERS}


def tx_syms_whole(d):
    """The symbols of one whole transmission (dstar.md 3.3) with the voice frames the counters d say went into it:
    preamble, frame sync, header, the frames (the last one's data place holds the end pattern's start), the end
    pattern and the bits after it. Fewer queued (dstar.tx_syms) means the end did not go to the air interface."""
    n = d["voice_tx_frames"] + d["tx_filler"]
    return 640 + 15 + 660 + (n * 96 - 24 if n else 0) + 48 + 48


@contextlib.contextmanager
def dstar_for_now(radio):
    """The channel on view in D-STAR by a temporary mode change (the VFO: its own mode, put back); yields the view
    (core, dstar) once the engine runs. Every UR chosen inside is dropped with the change"""
    snap = radio.snapshot()
    mode0 = radio.core().get("mode")
    try:
        if mode0 != "dstar":
            radio.link.dmr_fields(mode="dstar")
        try:
            v = radio.wait_for(lambda x: x.get("mode") == "dstar" and x.get("dstar.on") == "1", 3.0,
                               sections=("core", "dstar"), what="D-STAR running on the channel")
        except AssertionError:
            v = radio.view(["core", "dstar"])
            if v.get("mode") != "dstar":
                skip("state", f"the radio kept mode {v.get('mode')} (a listen-only band, or the VFO without the mode)")
            raise
        yield v
    finally:
        radio.link.clear_temporary()
        if snap["vfo"] == "1" and mode0 != "dstar":     # the VFO's mode is its own: restore() only drops a channel's
            radio.link.dmr_fields(mode=mode0)
        radio.restore(snap)


@contextlib.contextmanager
def dstar_on_vfo(radio, hz):
    """The VFO on hz in D-STAR; yields the view (core, dstar, dstar_rx) once that runs"""
    with radio.vfo_session():
        L = radio.link
        try:
            L.vfo_set(hz)
            radio.wait_for(lambda x: x.get("rx_hz") == str(hz), what="VFO tuned")
            if radio.core().get("mode") != "dstar":
                L.dmr_fields(mode="dstar")
            yield radio.wait_for(lambda x: x.get("mode") == "dstar" and x.get("dstar.on") == "1", 3.0,
                                 sections=SECTIONS, what="D-STAR on the VFO")
        finally:
            L.clear_temporary()


@contextlib.contextmanager
def station_kept(radio):
    """The codeplug's D-STAR record put back as it was afterwards; yields it as stored (None: no record)"""
    L = radio.link
    raw = L.dstar_station_raw()
    try:
        yield raw
    finally:
        try:
            L.dstar_station_put(raw)
        except DebugLinkError as e:
            if e.status != ST_UNAVAILABLE:      # a build without the CPKV command wrote nothing either
                raise


def cpkv_or_skip(action):
    try:
        return action()
    except DebugLinkError as e:
        if e.status == ST_UNAVAILABLE:
            skip("not_built", "the firmware has no CPKV command to write the D-STAR record with (debuglink.md 3.27)")
        raise


@pytest.mark.feature("dstar")
def test_dstar_feature_listed(radio):
    v = radio.view(["dstar"])
    listed = "DSTAR" in radio.features()
    if v.get("dstar.built") != "1":
        assert not listed, "features= names DSTAR, but the dstar section says the build has none"
        skip("not_built", "built without CONFIG_DSTAR")
    fits = (as_int(v.get("dstar.fit")) or 0) & (AIR_FIT_RX | AIR_FIT_TX) != 0
    assert listed == fits, f"features= {'names' if listed else 'lacks'} DSTAR with dstar.fit={v.get('dstar.fit')}"
    if not fits:
        skip("no_hw", "the radio's air interface doesn't carry D-STAR")


@pytest.mark.feature("dstar")
def test_dstar_view_keys(radio):
    dstar_view(radio)
    v = radio.view(["dstar"])
    assert "truncated" not in v, "the dstar section was cut"
    missing = [k for k in VIEW_KEYS if f"dstar.{k}" not in v]
    assert not missing, f"the dstar section lacks {missing}"
    v = radio.view(["dstar_rx"])
    assert "truncated" not in v, "the dstar_rx section was cut"
    missing = [k for k in RX_VIEW_KEYS if f"dstar.{k}" not in v]
    assert not missing, f"the dstar_rx section lacks {missing}"


@pytest.mark.feature("dstar")
def test_dstar_mode_switch(radio):
    v = dstar_view(radio)
    mode0 = radio.core().get("mode")
    if mode0 == "dstar":
        skip("state", "the channel is D-STAR already")
    fails0 = as_int(v.get("dstar.begin_fails")) or 0
    with dstar_for_now(radio) as v:
        assert (as_int(v.get("dstar.begin_fails")) or 0) == fails0, "the engine did not start (begin_fails)"
        print(f"\ndstar: fit {v.get('dstar.fit')} MY {v.get('dstar.tx_my') or '-'} UR {v.get('dstar.tx_ur')} "
              f"no_call {v.get('dstar.no_call')} no_voice {v.get('dstar.no_voice')} state {v.get('state')}")
        assert v.get("dstar.tx_ur"), "nothing shown as the UR PTT sends"
        assert radio.core().get("state") in ("idle", "rx")
    radio.wait_for(lambda x: x.get("mode") == mode0 and x.get("dstar.on") == "0", 3.0, sections=("core", "dstar"),
                   what=f"mode {mode0} back, D-STAR stopped")
    if mode0 == "dmr" and "DMR" in radio.features():
        radio.wait_for(lambda x: x.get("dmr.active") == "1", 3.0, sections=("dmr",), what="the DMR stack back")


@pytest.mark.feature("dstar")
def test_dstar_ur(radio):
    dstar_view(radio)
    L = radio.link

    def want(ur, mode, what):
        return radio.wait_for(lambda x: x.get("dstar.tx_ur") == ur and x.get("dstar.ur_mode") == mode, 2.0,
                              sections=("dstar",), what=what)

    mode0 = radio.core().get("mode")
    with dstar_for_now(radio) as v0:
        L.dstar_ur("channel")
        own = radio.wait_for(lambda x: x.get("dstar.ur_mode") == "channel", 2.0, sections=("dstar",),
                             what="the channel's own UR").get("dstar.tx_ur")
        # (a routing set for now, as a bench session leaves one, goes with clear temporary: the channel's own is
        # then not known here)
        rv = radio.view(["dstar"])
        rpt1_own = rv.get("dstar.tx_rpt1") if rv.get("dstar.route_temp") == "0" else None
        L.dstar_ur("cq")
        want("CQCQCQ", "cq", "UR CQCQCQ for now")
        # A link: the name padded to six, the module seventh, L eighth; a short number filled out with zeros
        for typed, ur in (("REF030C", "REF030CL"), ("REF1C", "REF001CL"), ("ref30c", "REF030CL"),
                          ("REF030CL", "REF030CL"), ("XRF757A", "XRF757AL")):
            L.dstar_ur("link", typed)
            want(ur, "link", f"link {typed!r} sent as {ur!r}")
        # A gateway's commands: one letter in the eighth place
        for mode, letter in (("unlink", "U"), ("echo", "E"), ("info", "I")):
            L.dstar_ur(mode)
            want(" " * 7 + letter, mode, f"{mode} as {letter} in the eighth place")
        # Not a reflector and a module: nothing changes
        L.dstar_ur("link", "7")
        time.sleep(0.5)
        v = radio.view(["dstar"])
        assert v.get("dstar.tx_ur") == " " * 7 + "I" and v.get("dstar.ur_mode") == "info", \
            f"a link text that names nothing changed UR to {v.get('dstar.tx_ur')!r} ({v.get('dstar.ur_mode')})"
        # RPT1 and RPT2 for now in place of the channel's: the module letter goes to the eighth place, flag 1 follows
        # RPT1; "DIRECT" is direct again, still for now. The UR chosen stays
        L.dstar_route("Q1RP B", "Q1RP G")
        v = radio.wait_for(lambda x: x.get("dstar.route_temp") == "1" and x.get("dstar.tx_rpt2") == "Q1RP   G", 2.0,
                           sections=("dstar",), what="RPT1 and RPT2 for now")
        assert v.get("dstar.tx_rpt1") == "Q1RP   B" and v.get("dstar.tx_repeater") == "1" and \
            v.get("dstar.ur_mode") == "info", v
        L.dstar_route("")
        v = radio.wait_for(lambda x: x.get("dstar.tx_rpt1") == "DIRECT" and x.get("dstar.tx_rpt2") == "DIRECT", 2.0,
                           sections=("dstar",), what="direct for now")
        assert v.get("dstar.tx_repeater") == "0" and v.get("dstar.route_temp") == "1", v
        L.dstar_route("Q1RP B", "Q1RP G")
        radio.wait_for(lambda x: x.get("dstar.tx_repeater") == "1", 2.0, sections=("dstar",), what="the route again")
        # BACK on Home drops every choice. On a stored channel held in D-STAR for now that includes the mode: the
        # engine stops, what PTT sends is blank and a UR is not taken until the mode is D-STAR again. The VFO's mode
        # is its own and stays
        L.clear_temporary()
        v = radio.wait_for(lambda x: x.get("dstar.ur_mode") == "channel", 2.0, sections=("core", "dstar"),
                           what="the UR choice dropped by clear temporary")
        if v0.get("vfo") != "1" and mode0 != "dstar":
            radio.wait_for(lambda x: x.get("mode") == mode0 and x.get("dstar.on") == "0", 3.0,
                           sections=("core", "dstar"), what=f"mode {mode0} back after clear temporary")
            L.dstar_ur("echo")
            time.sleep(0.5)
            v = radio.view(["dstar"])
            assert v.get("dstar.ur_mode") == "channel" and not v.get("dstar.tx_ur"), \
                f"a UR was taken off D-STAR: {v.get('dstar.tx_ur')!r} ({v.get('dstar.ur_mode')})"
            L.dmr_fields(mode="dstar")
            radio.wait_for(lambda x: x.get("mode") == "dstar" and x.get("dstar.on") == "1", 3.0,
                           sections=("core", "dstar"), what="D-STAR running on the channel again")
        v = want(own, "channel", "the channel's UR after clear temporary")
        assert v.get("dstar.route_temp") == "0" and rpt1_own in (None, v.get("dstar.tx_rpt1")), \
            f"clear temporary left RPT1 {v.get('dstar.tx_rpt1')!r} (route_temp {v.get('dstar.route_temp')})"
        L.dstar_ur("echo")
        want(" " * 7 + "E", "echo", "echo again")
        L.dstar_ur("channel")
        want(own, "channel", "the channel's UR after UR channel")
        # Reply: the last caller, when one was heard since the radio started; else nothing changes
        L.dstar_ur("reply")
        time.sleep(0.5)
        v = radio.view(["dstar"])
        if v.get("dstar.ur_mode") == "reply":
            assert v.get("dstar.tx_ur"), "reply chosen with an empty UR"
            if v0.get("dstar.heard") == "1" and v0.get("dstar.my"):
                assert v.get("dstar.tx_ur") == v0.get("dstar.my"), \
                    f"reply sends {v.get('dstar.tx_ur')!r}, the last caller was {v0.get('dstar.my')!r}"
            print(f"\nreply: UR {v.get('dstar.tx_ur')!r}")
        else:
            assert v.get("dstar.tx_ur") == own and v.get("dstar.ur_mode") == "channel", \
                f"reply with no caller changed UR to {v.get('dstar.tx_ur')!r} ({v.get('dstar.ur_mode')})"
            assert v0.get("dstar.heard") != "1" or not v0.get("dstar.my"), \
                f"a caller was heard ({v0.get('dstar.my')!r}) but reply was not taken"
    v = radio.view(["dstar"])
    assert v.get("dstar.ur_mode") == "channel", f"UR {v.get('dstar.ur_mode')} left behind"


@pytest.mark.feature("dstar")
def test_dstar_ur_dual_watch(radio):
    """A gateway command chosen in dual watch stays with its channel: the watch's hops to the other channel and back
    don't drop it (the load of a channel drops every change for now; the watch keeps each channel's)."""
    dstar_view(radio)
    f = radio.link.view(["features"])
    if f.get("scan.built") != "1" or f.get("dual.built") != "1":
        skip("not_built", "built without CONFIG_SCAN or CONFIG_DUAL_WATCH")
    core = radio.core()
    if core.get("vfo") == "1":
        skip("state", "the watch pairs two channels of a zone: the radio is on the VFO")
    size = as_int(core.get("zone_size")) or 0
    if size < 2:
        skip("state", "the zone needs two channels for a watch")
    a = as_int(core["zone_pos"], 0)
    b = (a + 1) % size
    L = radio.link
    with dstar_for_now(radio):
        L.scan("dual", b)
        try:
            radio.wait_for(lambda v: v.get("scan") == "dual", 2.0, sections=("features",), what="scan=dual")
            # The UI takes the watch over from the debug link, which starts it again: choose after that
            if "ui.dual" in L.view(["link"]):
                radio.wait_for(lambda v: v.get("ui.dual") == "1", 2.0, sections=("link",), what="the UI's watch")
            else:
                time.sleep(1.0)
            L.dstar_ur("echo")
            radio.wait_for(lambda v: v.get("dstar.ur_mode") == "echo", 3.0, sections=("dstar",),
                           what="the command taken on the selected channel")
            # Two rounds of the watch at least: on the other channel, then the command again on this one, twice
            away = back = 0
            seen_b, end = False, time.monotonic() + 12.0
            while time.monotonic() < end and back < 2:
                v = radio.view(["core", "dstar"])
                pos = as_int(v.get("zone_pos"), -1)
                # (the view shows what the engine sends once it runs on the channel again)
                if pos == a and v.get("mode") == "dstar" and v.get("dstar.on") == "1":
                    # (dstar.tx_ur is read from another task while the engine's block loads: empty then, never
                    # another UR)
                    ur = v.get("dstar.tx_ur") or ""
                    assert v.get("dstar.ur_mode") == "echo" and ur in ("", " " * 7 + "E"), \
                        f"the command was dropped after {away} hops away: {v.get('dstar.ur_mode')!r}, UR {ur!r}"
                    if seen_b and ur:
                        back += 1
                        seen_b = False
                elif pos == b and not seen_b:
                    seen_b = True
                    away += 1
                time.sleep(0.05)
            assert back >= 2, f"the watch didn't go round twice in 12 s (away {away}, back {back})"
        finally:
            if radio.link.view(["features"]).get("scan") != "off":
                L.scan("cancel")
                radio.wait_for(lambda v: v.get("scan") == "off", 3.0, sections=("features",), what="scan off")


@pytest.mark.feature("dstar")
@pytest.mark.codeplug_write
def test_dstar_station(radio, pytestconfig):
    call = rig(pytestconfig, "callsign").upper()
    dstar_view(radio)
    L = radio.link
    with station_kept(radio) as raw, dstar_for_now(radio) as v0:
        cpkv_or_skip(lambda: L.dstar_station(my=call, suffix=STATION_SUFFIX, msg=STATION_MSG))
        v = radio.wait_for(lambda x: x.get("dstar.tx_my") == call and x.get("dstar.tx_suffix") == STATION_SUFFIX, 5.0,
                           sections=("dstar",), what=f"MY {call}/{STATION_SUFFIX} as what PTT sends")
        assert v.get("dstar.no_call") == "0", "a callsign is set, but the radio says it has none"
        assert v.get("dstar.tx_ur") == v0.get("dstar.tx_ur"), "the station changed UR"
        got = L.dstar_station_raw()
        assert got is not None and got[12:32].decode("ascii").rstrip() == STATION_MSG, f"the record read back: {got!r}"
        # MY alone changed: the suffix and the message stay
        L.dstar_station(suffix="")
        radio.wait_for(lambda x: x.get("dstar.tx_my") == call and x.get("dstar.tx_suffix") == "", 5.0,
                       sections=("dstar",), what="the suffix cleared, MY kept")
    was = (raw or b"").ljust(8)[:8].decode("ascii", "replace").rstrip()
    with dstar_for_now(radio):
        radio.wait_for(lambda x: x.get("dstar.tx_my") == was, 5.0, sections=("dstar",),
                       what=f"the record put back (MY {was!r})")


@pytest.mark.feature("dstar")
@pytest.mark.radio_tx
@pytest.mark.codeplug_write
@pytest.mark.needs_switch("VFO")
def test_dstar_tx_refused_no_callsign(radio, pytestconfig):
    mhz = rig(pytestconfig, "dstar-mhz")
    hz = round(mhz * 1e6)
    v = dstar_view(radio)
    if (as_int(v.get("dstar.fit")) or 0) & AIR_FIT_TX == 0:
        skip("no_hw", "the radio's air interface can't transmit D-STAR")
    L = radio.link
    with station_kept(radio) as raw, dstar_on_vfo(radio, hz) as v0:
        if raw is not None:
            cpkv_or_skip(lambda: L.dstar_station_put(None))
        elif v0.get("dstar.no_call") != "1":
            pytest.fail(f"no D-STAR record, yet the radio sends MY {v0.get('dstar.tx_my')!r}")
        v0 = radio.wait_for(lambda x: x.get("dstar.no_call") == "1" and x.get("dstar.tx_my") == "", 5.0,
                            sections=SECTIONS, what="no MY callsign (dstar.no_call)")
        assert v0.get("tx_hz") == str(hz), f"the VFO transmits on {v0.get('tx_hz')}, not {hz}"
        radio.lowest_power()
        calls0 = as_int(v0.get("dstar.tx_calls")) or 0
        deny = None
        L.ptt(True, 3000)
        try:
            end = time.monotonic() + 2.0
            while time.monotonic() < end:
                c = radio.core()
                assert str(c.get("state", "")).lower() != "tx", "PTT keyed D-STAR without a callsign"
                deny = c.get("tx_deny") or deny
                time.sleep(0.1)
        finally:
            L.ptt(False)
        assert deny == "no_callsign", f"tx_deny {deny!r}, not no_callsign"
        assert (as_int(radio.view(["dstar"]).get("dstar.tx_calls")) or 0) == calls0, "a transmission was counted"


# --- Receive, from the bench ---

RX_KINDS = {"header": {}, "late": {"late": True, "preamble": RX_PREAMBLE_LATE}, "inverted": {"invert": True}}


@pytest.mark.feature("dstar")
@pytest.mark.rf
@pytest.mark.bench_service
@pytest.mark.bench_modem
@pytest.mark.needs_switch("VFO")
@pytest.mark.parametrize("variant", list(RX_KINDS))
def test_dstar_rx_from_bench(radio, sdr_bench, pytestconfig, variant):
    import dstartool
    mhz = rig(pytestconfig, "dstar-mhz")
    hz = round(mhz * 1e6)
    call = rig(pytestconfig, "callsign").upper()
    v = dstar_view(radio)
    if (as_int(v.get("dstar.fit")) or 0) & AIR_FIT_RX == 0:
        skip("no_hw", "the radio's air interface can't receive D-STAR")
    sdr_bench.need_fsk4_symbols()
    bits = dstartool.gen_bits(call, RX_SUFFIX, msg=RX_MSG, frames=RX_FRAMES, **RX_KINDS[variant])
    n = len(bits)
    assert n <= FSK4_HEX_MAX, f"the transmission holds {n} symbols, past {FSK4_HEX_MAX}"
    data = dstartool.pack_dibits(bits).hex()
    with dstar_on_vfo(radio, hz):
        radio.reset_counters()
        v0 = radio.view(SECTIONS)
        with sdr_bench.lease():
            tx = sdr_bench.tx_start("fsk4", mhz, None, max_s=n / BAUD + 2, symbols=n, hex=data, shape=BENCH_SHAPE,
                                    baud=BAUD, dev_hz=DEV_HZ)
            # The flags of a transmission show while it is heard only: the last view during it. The dstar section
            # alone holds them, so each poll is one quick request
            heard = {}
            end = time.monotonic() + n / BAUD + 1.0
            while time.monotonic() < end and not tx.over.is_set():
                x = radio.view(["dstar"])
                if x.get("dstar.rx") == "1":
                    heard = x
                time.sleep(0.1)
            tx.wait(n / BAUD + 30)
        time.sleep(0.6)
        v1 = radio.view(SECTIONS)
    d = grew(v0, v1)
    print(f"\ndstar {variant} from the bench: " + ", ".join(f"{k} +{x}" for k, x in d.items() if x) +
          f"; MY {v1.get('dstar.my')}/{v1.get('dstar.suffix')} UR {v1.get('dstar.ur')} msg {v1.get('dstar.msg')!r} "
          f"late {v1.get('dstar.late')} polarity {v1.get('dstar.polarity')} hdr_corrected "
          f"{v1.get('dstar.hdr_corrected')}; during: played {heard.get('dstar.played')}")
    assert d["rx_calls"] == 1, f"{d['rx_calls']} transmissions received, sent one"
    assert heard, "the radio never showed the transmission as heard (dstar.rx) while the bench sent it"
    assert v1.get("dstar.heard") == "1" and v1.get("dstar.my") == call, f"MY {v1.get('dstar.my')!r}, sent {call}"
    assert v1.get("dstar.suffix") == RX_SUFFIX and v1.get("dstar.ur") == "CQCQCQ", \
        f"suffix {v1.get('dstar.suffix')!r} UR {v1.get('dstar.ur')!r}"
    assert v1.get("dstar.rpt1") == "DIRECT" and v1.get("dstar.rpt2") == "DIRECT" and v1.get("dstar.repeater") == "0", v1
    assert v1.get("dstar.msg") == RX_MSG, f"message {v1.get('dstar.msg')!r}, sent {RX_MSG!r}"
    assert v1.get("dstar.data") == "0", "a voice transmission shown as data"
    if variant == "late":
        assert v1.get("dstar.late") == "1" and d["headers"] == 0 and d["slow_headers"] >= 1 and \
            d["late_entries"] == 1, f"not taken as a late entry: late {v1.get('dstar.late')}, {d}"
    else:
        assert v1.get("dstar.late") == "0" and d["headers"] == 1 and d["headers_bad"] == 0, \
            f"the coded header: late {v1.get('dstar.late')}, {d}"
    assert v1.get("dstar.polarity") == ("-1" if variant == "inverted" else "1"), \
        f"polarity {v1.get('dstar.polarity')}"
    # (a late entry hands frames on from its second resync pattern: a superframe after the first)
    want = RX_FRAMES - RX_LATE - (RX_SUPERFRAME if variant == "late" else 0)
    assert d["frames"] >= want, f"{d['frames']} voice frames, sent {RX_FRAMES}, {want} wanted"
    assert d["ends"] == 1 and d["losts"] == 0 and d["gaps"] == 0, f"the transmission's end: {d}"
    assert d["sync_misses"] == 0 and d["syncs"] >= RX_FRAMES // 21 - 1, f"resync patterns: {d}"
    if heard.get("dstar.no_voice") == "1":
        print("no memory for the voice codec: shown, not played")
    else:
        assert heard.get("dstar.played") == "1", "the transmission wasn't played"
        assert d["voice_in"] >= want, f"{d['voice_in']} frames into the voice path, sent {RX_FRAMES}, {want} wanted"
        assert d["voice_overflows"] == 0, f"voice frames dropped: {d}"


# --- Transmit, decoded off air ---

def disc_decode(job):
    """dstartool's result for an rx job's disc stream, averaged down to at most 10 samples a bit"""
    import dstartool
    pcm = job.pcm.get("disc")
    if not pcm:
        skip("bench", "the bench board sent no discriminator stream (the rx op's disc)")
    srate, full = None, None
    for st in (job.header or {}).get("streams", []):
        if st.get("name") == "disc":
            srate, full = st.get("rate", (job.header or {}).get("rate")), st.get("full")
    if not srate or not full:
        skip("bench", f"the bench board gave no rate or full scale for its disc stream: {job.header}")
    srate = float(srate)
    a = array.array("h")
    a.frombytes(bytes(pcm[:len(pcm) // 2 * 2]))
    k = int(srate // (BAUD * 10))
    if k > 1:
        a = array.array("h", (sum(a[i:i + k]) // k for i in range(0, len(a) - k + 1, k)))
        srate /= k
    return dstartool.decode_disc(a, srate, full)


@pytest.mark.feature("dstar")
@pytest.mark.radio_tx
@pytest.mark.bench_service
@pytest.mark.sdr_rx
@pytest.mark.needs_switch("VFO")
@pytest.mark.parametrize("ur", ["cq", "echo"])
def test_dstar_tx_off_air(radio, sdr_bench, pytestconfig, ur):
    import dstartool
    mhz = rig(pytestconfig, "dstar-mhz")
    hz = round(mhz * 1e6)
    v = dstar_view(radio)
    if (as_int(v.get("dstar.fit")) or 0) & AIR_FIT_TX == 0:
        skip("no_hw", "the radio's air interface can't transmit D-STAR")
    if not sdr_bench.can_fm_rx():
        skip("bench", f"the bench board {sdr_bench.api_rx} has no FM receive")
    L = radio.link
    with dstar_on_vfo(radio, hz) as v0:
        if v0.get("dstar.no_call") == "1":
            skip("state", "the radio has no D-STAR callsign: PTT is refused (dstar.md 5.2; test_dstar_station sets "
                          "one for its own run only)")
        if v0.get("dstar.no_voice") == "1":
            skip("no_hw", "the radio has no memory for the D-STAR voice codec here: PTT is refused")
        assert v0.get("tx_hz") == str(hz), f"the VFO transmits on {v0.get('tx_hz')}, not {hz}"
        radio.lowest_power()
        L.dstar_ur(ur)
        want_ur = "CQCQCQ" if ur == "cq" else " " * 7 + "E"
        if ur == "echo":
            # A gateway's command goes through a repeater: routing for now, named after the radio's own MY (the
            # only callsign this run may put on air), modules B and G
            my = v0.get("dstar.tx_my")[:7]
            L.dstar_route(f"{my:<7}B", f"{my:<7}G")
            radio.wait_for(lambda x: x.get("dstar.tx_rpt1") == f"{my:<7}B" and x.get("dstar.tx_rpt2") == f"{my:<7}G"
                           and x.get("dstar.tx_repeater") == "1" and x.get("dstar.route_temp") == "1", 2.0,
                           sections=SECTIONS, what="RPT1 and RPT2 for now, via a repeater")
        v0 = radio.wait_for(lambda x: x.get("dstar.tx_ur") == want_ur and x.get("dstar.ur_mode") == ur, 2.0,
                            sections=SECTIONS, what=f"UR {want_ur!r} as what PTT sends")
        raw = L.dstar_station_raw()
        msg = (raw or b"")[12:32].decode("ascii", "replace").rstrip()
        with sdr_bench.lease():
            job = sdr_bench.fm_rx_start(mhz, PTT_S + 4, bw=16000, streams="disc")
            time.sleep(0.5)
            radio.ptt_for(PTT_S)
            radio.wait_for(lambda x: x.get("state") != "tx", timeout=3, what="TX ended")
            done = job.wait(PTT_S + 20)
        if done.get("gap_samples"):
            skip("bench", f"the bench board lost samples (gap_samples {done['gap_samples']})")
        v1 = radio.view(SECTIONS)
    d = grew(v0, v1)
    res = disc_decode(job)
    txs = res["transmissions"]
    print(f"\ndstar tx [{ur}]: radio " + ", ".join(f"{k} +{x}" for k, x in d.items() if x) +
          f"; off air: polarity {res['polarity']}, deviation {res.get('dev_hz')} Hz, carrier offset "
          f"{res.get('cfo_hz')} Hz, keyed {res.get('keyed_s')} s, {res['bits']} bits; {txs}")
    if not txs and not res.get("keyed_s"):
        what = done.get("summary")
        if what and what.get("carrier") is False:
            pytest.fail(f"the bench board heard no carrier while the radio keyed: {what}")
    assert len(txs) == 1, f"{len(txs)} transmissions decoded off air, the radio sent one"
    t = txs[0]
    h = t["header"]
    assert h is not None and not t["late"], "the coded header didn't decode (only the slow data's, or none)"
    assert h["my"] == v0.get("dstar.tx_my") and h["suffix"] == v0.get("dstar.tx_suffix"), \
        f"MY {h['my']}/{h['suffix']} on air, the view said {v0.get('dstar.tx_my')}/{v0.get('dstar.tx_suffix')}"
    assert h["ur_raw"].rstrip() == want_ur, f"UR {h['ur_raw']!r} on air, not {want_ur!r}"
    assert h["rpt1"] == v0.get("dstar.tx_rpt1") and h["rpt2"] == v0.get("dstar.tx_rpt2") and \
        h["repeater"] == (v0.get("dstar.tx_repeater") == "1") and not h["data"], \
        f"routing on air {h}, the view said {v0.get('dstar.tx_rpt1')!r} {v0.get('dstar.tx_rpt2')!r}"
    assert res["polarity"] == 1, "the bits are inverted on air: a 1 must be the positive deviation"
    want = int(PTT_S * 1000 / FRAME_MS) - MISSING_FRAMES
    assert t["frames"] >= want, f"{t['frames']} voice frames, want {want} or more"
    assert t["sync_misses"] == 0, f"{t['sync_misses']} resync patterns missing or damaged of {t['resyncs']}"
    assert t["end"] == "pattern", f"the transmission ended as {t['end']}: no end pattern"
    assert t["slow_header"] is not None and t["slow_header"]["my"] == h["my"], \
        f"the header repeated in the slow data: {t['slow_header']}"
    if msg:
        assert t["message"] == msg, f"message {t['message']!r} on air, the record's is {msg!r}"
    lo, hi = (DEV_HZ * p / 100.0 for p in DEV_PCT)
    assert res.get("dev_hz") is not None and lo <= res["dev_hz"] <= hi, \
        f"deviation {res.get('dev_hz')} Hz, outside {lo:.0f}..{hi:.0f}"
    assert d["tx_calls"] == 1 and d["tx_underruns"] == 0 and d["tx_failed"] == 0, f"the radio's counters: {d}"
    assert d["voice_tx_dropped"] == 0, f"encoded voice frames dropped: {d}"
    assert d["tx_syms"] == tx_syms_whole(d), \
        f"{d['tx_syms']} symbols queued, a whole transmission of these frames is {tx_syms_whole(d)}: {d}"
    if ur == "echo":
        # A choice for one transmission is gone once that transmission has been sent
        assert v1.get("dstar.ur_mode") != "echo" and v1.get("dstar.tx_ur") != want_ur, \
            f"UR still {v1.get('dstar.tx_ur')!r} ({v1.get('dstar.ur_mode')}) after the transmission"


@pytest.mark.hil_channels("dmr")
@pytest.mark.feature("dstar")
@pytest.mark.feature("channel_edit")
@pytest.mark.codeplug_write
@pytest.mark.needs_switch("DSTAR", "CHANNEL_EDIT")
def test_dstar_channel_saved_in_use(radio):
    """A stored D-STAR channel that may transmit, saved from the channel editor while it is in use: it may still
    transmit (#2256: after a new UR it was receive only until it was selected again; test_ysf_channel_saved_in_use
    has the cause). The HIL zone's DMR channel is made a stored D-STAR channel by the radio itself (D-STAR for now,
    then Quick's held OK), then "Via repeater" is changed in the channel editor and saved. Nothing is sent."""
    dstar_view(radio)
    if "CHANNEL_LIST" not in radio.features():
        skip("not_built", "built without CONFIG_CHANNEL_LIST: no channel editor")
    from rfoundry_debug import LONG
    from test_cps import stored_channel
    from test_ui import wait_screen
    sections = ("core", "channel", "dstar", "storage", "link")
    with radio.hil_taken_back() as before:
        number = stored_channel(radio, before)
        core = radio.core()
        if core.get("am") == "1" or core.get("bcast") == "1":
            skip("state", "the channel is in a listen-only band: no D-STAR there")
        try:
            radio.link.dmr_fields(mode="dstar")
            radio.wait_for(lambda x: x.get("mode") == "dstar" and x.get("dstar.on") == "1" and
                           x.get("temporary") == "1", 5.0, sections=sections, what="the channel in D-STAR for now")
            radio.press("quick")
            wait_screen(radio, "quick")
            radio.press("ok", LONG)
            radio.wait_for(lambda x: x.get("storage.job_busy") == "0" and x.get("temporary") == "0", 8.0,
                           sections=sections, what="the channel saved as a stored D-STAR channel")
            radio.go_home()
            v0 = radio.wait_for(lambda x: x.get("ch.kind") not in (None, "0") and x.get("dstar.on") == "1", 5.0,
                                sections=sections, what="the stored D-STAR channel running")
            assert v0.get("ch.rx_only") == "0", v0
            radio.press("ok")
            wait_screen(radio, "hub")
            radio.press("5")
            wait_screen(radio, "channels")
            radio.press("ok")
            wait_screen(radio, "channel")
            for _ in range(6):      # Name, Number, Mode, UR, RPT1, RPT2, then Via repeater
                radio.press("down")
            radio.press("ok")
            radio.press("ok", LONG)
            v = radio.wait_for(lambda x: "Saved" in x.get("ui.toast", ""), 3.0, sections=("link",),
                               what="the editor's save with Via repeater changed")
            assert v.get("ui.toast", "").endswith(f"channel {number}"), \
                f"the editor saved another channel: {v.get('ui.toast')}"
            radio.wait_for(lambda x: x.get("storage.job_busy") == "0", 8.0, sections=("storage",),
                           what="the save written")
        finally:
            if radio.screen() != "home":
                radio.press("back", LONG)     # past the Unsaved changes question
            radio.go_home()
        time.sleep(1.0)     # the radio core has read whatever the save left it to read
        v = radio.view(list(sections))
        assert v.get("ch.kind") == v0.get("ch.kind") and v.get("mode") == "dstar" and v.get("dstar.on") == "1", \
            f"after the save the channel is kind {v.get('ch.kind')}, mode {v.get('mode')}, dstar.on {v.get('dstar.on')}"
        assert v.get("dstar.tx_repeater") != v0.get("dstar.tx_repeater"), "Via repeater didn't change: nothing was edited"
        assert v.get("ch.rx_only") == "0", "after the save the channel is receive only"
