# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Radio.reconnect and Radio.serial_back, which tests use after a restart or a USB personality switch. No radio: these run anywhere, and
tools/ci.sh runs them. On a bench with several radios, a reconnect that took any port found by USB ID sent the rest of
the run (watchdog resets, a reboot, crash tests) to another session's radio."""
from contextlib import nullcontext

import pytest
from _pytest.outcomes import Skipped

import hil_config
import rfoundry_hil
from rfoundry_hil import DebugLinkError, Radio


class FakeLink:
    """A debug link on one of the fake ports: uids maps a port to its chip UID; a missing port doesn't answer."""
    uids = {}
    opened = []
    closed = []
    booting = set()             # ports whose chip can't give its UID yet (an HR_C7000 just after boot)

    def __init__(self, port, timeout=None):
        FakeLink.opened.append(port)
        if port not in FakeLink.uids:
            raise DebugLinkError(f"{port}: no answer")
        self.port = port

    def ping(self):
        return True

    def view(self, sections):
        assert sections == ["link"]
        return {}               # older firmware does not report ui.draws

    def chip(self):
        if self.port in FakeLink.booting:
            raise DebugLinkError("INFO_CHIP: not ready")
        return {"uid": FakeLink.uids[self.port]}

    def close(self):
        FakeLink.closed.append(self)


@pytest.fixture
def bench(monkeypatch):
    """Ours on A (uid 1), another radio on B (uid 2); find_ports lists both"""
    FakeLink.uids = {"A": (1, 0, 0), "B": (2, 0, 0)}
    FakeLink.opened = []
    FakeLink.closed = []
    FakeLink.booting = set()
    monkeypatch.setattr(rfoundry_hil, "DebugLink", FakeLink)
    monkeypatch.setattr(rfoundry_hil, "find_ports", lambda: ["B", "A"])
    monkeypatch.setattr(rfoundry_hil.time, "sleep", lambda s: None)
    return FakeLink


def _gone(bench, port):
    del bench.uids[port]


def test_pinned_port_only(bench):
    r = Radio("A")
    _gone(bench, "A")           # restarting: its port doesn't answer
    bench.opened = []
    with pytest.raises(AssertionError):
        r.reconnect(timeout=0.01)
    assert "B" not in bench.opened, bench.opened
    bench.uids["A"] = (1, 0, 0)
    r.reconnect(timeout=1)
    assert r.port == "A"


def test_found_by_usb_id_needs_the_same_chip(bench, monkeypatch):
    r = Radio("A")
    r.pinned = False            # as when the port was found by USB ID
    _gone(bench, "A")
    with pytest.raises(AssertionError):
        r.reconnect(timeout=0.01)       # B answers but is another radio
    assert r.port == "A"
    bench.uids["C"] = (1, 0, 0)         # ours, back on a new port
    monkeypatch.setattr(rfoundry_hil, "find_ports", lambda: ["B", "C"])
    r.reconnect(timeout=1)
    assert r.port == "C"


def test_found_by_usb_id_checks_its_old_port_too(bench):
    r = Radio("A")
    r.pinned = False
    bench.uids["A"] = (2, 0, 0)         # re-enumerated: another radio has our old port's name now
    _gone(bench, "B")
    with pytest.raises(AssertionError):
        r.reconnect(timeout=0.01)


def test_serial_back_only_on_this_radio(bench, monkeypatch):
    r = Radio("A")
    r.pinned = False
    _gone(bench, "A")                   # a network adapter now: only another radio's port is there
    assert not r.serial_back(0.01)
    bench.uids["C"] = (1, 0, 0)         # back as a serial port, under a new name
    monkeypatch.setattr(rfoundry_hil, "find_ports", lambda: ["B", "C"])
    assert r.serial_back(1)
    assert r.port == "C" and r.link.port == "C"


def test_released_keeps_a_link_reopened_inside(bench, monkeypatch):
    r = Radio("A")
    r.pinned = False
    with r.released():
        _gone(bench, "A")
        bench.uids["C"] = (1, 0, 0)
        monkeypatch.setattr(rfoundry_hil, "find_ports", lambda: ["B", "C"])
        assert r.serial_back(1)
        inside = r.link
        bench.opened = []
    assert r.link is inside and bench.opened == []


def test_reconnect_closes_the_old_link(bench):
    r = Radio("A")
    old = r.link
    r.reconnect(timeout=1)
    assert old in bench.closed and r.link is not old


def test_reconnect_waits_for_first_draw(bench, monkeypatch):
    draws = iter(["0", "0", "1"])

    def view(link, sections):
        assert sections == ["link"]
        return {"ui.draws": next(draws)}

    monkeypatch.setattr(bench, "view", view)
    Radio("A").reconnect(timeout=1)
    assert next(draws, None) is None


@pytest.mark.parametrize("reopen,interrupted", [(False, False), (True, False), (True, True)],
                         ids=["same-link", "reopened-link", "interrupted-after-reopen"])
@pytest.mark.parametrize("rx_tone,tx_tone", [("dcs:23", "ctcss:1000"), ("none:0", "none:0")])
@pytest.mark.parametrize("digital", [False, True], ids=["left-in-fm", "left-in-p25"])
def test_vfo_session_restores_the_frequency(bench, monkeypatch, digital, reopen, interrupted, rx_tone, tx_tone):
    saved = {"vfo": "1", "mode": "dmr", "rx_hz": "446500000", "ch.tx_tone": tx_tone, "ch.rx_tone": rx_tone}
    state = saved.copy()

    class VfoLink(FakeLink):
        def version(self):
            return {"features": "VFO"}

        def view(self, sections):
            return super().view(sections) if sections == ["link"] else state

        def write(self, key, value):
            assert self not in bench.closed, f"{key} write on a closed link"
            state[key] = value

        def vfo_set(self, hz, tx_hz=None):
            self.write("rx_hz", str(hz))

        def dmr_fields(self, mode):
            self.write("mode", mode)

        def tone(self, which, kind, value):
            if state["mode"] == "fm":       # the radio takes a tone only in FM
                key = {1: "ch.tx_tone", 2: "ch.rx_tone"}[which]
                self.write(key, f"{kind}:{value}")

        def vfo(self, on):
            self.write("vfo", "1" if on else "0")

    monkeypatch.setattr(rfoundry_hil, "DebugLink", VfoLink)
    r = Radio("A")
    with pytest.raises(RuntimeError, match="interrupted") if interrupted else nullcontext():
        with r.vfo_session() as hz:
            assert state["mode"] == "fm" and state["ch.tx_tone"] == state["ch.rx_tone"] == "none:0"
            r.link.vfo_set(hz + 12500)
            r.link.tone(2, "ctcss", 1000)
            if digital:
                r.link.dmr_fields(mode="p25")
            r.link.vfo(False)
            if reopen:
                r.reconnect(timeout=1)
            if interrupted:
                raise RuntimeError("interrupted")
    assert state == saved


class FakeOptions:
    def __init__(self, options):
        self.options = options

    def getoption(self, name):
        return self.options.get(name)


def test_mode_session_without_the_vfo_takes_the_hil_channel(bench, monkeypatch):
    class NoVfoLink(FakeLink):
        def version(self):
            return {"features": "DMR,P25"}

        def vfo(self, on):
            raise AssertionError("a VFO request to a radio without the VFO")

        def vfo_set(self, hz, tx_hz=None):
            raise AssertionError("a VFO request to a radio without the VFO")

    monkeypatch.setattr(rfoundry_hil, "DebugLink", NoVfoLink)
    r = Radio("A")
    picked = []
    r._hil = {"index": 0, "pos": {"dmr": 0}, "specs": {}, "blocks": 0}
    monkeypatch.setattr(r, "hil_channel", picked.append)
    monkeypatch.setattr(hil_config, "CONFIG", FakeOptions({"--dmr-freq": 438.5}))
    with r.mode_session(438500000):
        assert picked == ["dmr"]
    # The HIL channel is on --dmr-freq only
    with pytest.raises(Skipped, match="438.5 MHz, not 438.6"):
        with r.mode_session(438600000):
            pass
    assert picked == ["dmr"]


def test_another_radio_is_asked_once(bench):
    r = Radio("A")
    r.pinned = False
    _gone(bench, "A")
    bench.opened = []
    with pytest.raises(AssertionError):
        r.reconnect(timeout=0.05)       # many passes: sleep is a no-op here
    assert bench.opened.count("B") == 1, bench.opened


def test_own_port_while_the_chip_cant_say(bench):
    r = Radio("A")
    r.pinned = False
    bench.booting.add("A")
    r.reconnect(timeout=1)
    assert r.port == "A"
    bench.booting.add("B")              # another port that can't say is never taken
    _gone(bench, "A")
    with pytest.raises(AssertionError):
        r.reconnect(timeout=0.01)


def test_pinned_port_with_another_chip(bench):
    r = Radio("A")
    bench.uids["A"] = (2, 0, 0)         # e.g. /dev/ttyACM0 handed to another radio
    with pytest.raises(AssertionError):
        r.reconnect(timeout=0.01)


def test_released_finds_this_radio_after_a_rename(bench, monkeypatch):
    r = Radio("A")
    r.pinned = False
    with r.released():
        bench.uids["A"] = (2, 0, 0)     # the body never reopened it; the old name is another radio's now
        bench.uids["C"] = (1, 0, 0)
        monkeypatch.setattr(rfoundry_hil, "find_ports", lambda: ["A", "C"])
    assert r.port == "C" and r.link.port == "C"


def _vfo_radio(bench, monkeypatch, state, sent):
    """A Radio on a fake link whose view is state and whose VFO requests change it (each logged in sent)"""
    class VfoLink(FakeLink):
        def version(self):
            return {"features": "VFO DMR"}

        def view(self, sections):
            return super().view(sections) if sections == ["link"] else state

        def vfo_set(self, hz, tx_hz=None):
            sent.append("freq")
            state["rx_hz"], state["tx_hz"] = str(hz), str(hz if tx_hz is None else tx_hz)

        def dmr_fields(self, mode=None, cc=None, ts=None):
            sent.append("fields")
            for k, x in (("mode", mode), ("dmr.cc", cc), ("dmr.ts", ts)):
                if x is not None:
                    state[k] = str(x)
            if "ch.sfr" in state:           # the view has the channel's fields too
                state["ch.color_code"] = state["dmr.cc"]

        def dmr_target(self, dmr_id, private=False):
            sent.append("target")
            state["dmr.target_id"], state["dmr.target_private"] = str(dmr_id), "1" if private else "0"

        def vfo(self, on):
            sent.append("vfo")
            state["vfo"] = "1" if on else "0"

        def vfo_sfr(self, role, inbound_ts=1):
            self.vfo_sfr_byte(role)

        def vfo_sfr_byte(self, a):
            sent.append("sfr")
            if state.get("lost"):           # taken, its answer lost
                state["lost"] -= 1
                state["ch.sfr"] = f"{a},0"
                raise DebugLinkError("no answer")
            if state.get("missed"):         # never arrived
                state["missed"] -= 1
                raise DebugLinkError("no answer")
            if state.get("busy", 0):        # transmitting: answered, not acted on
                state["busy"] -= 1
            else:
                state["ch.sfr"] = f"{a},0"

        def power_step(self, d):
            sent.append("power")

        squelch_step = power_step

    monkeypatch.setattr(rfoundry_hil, "DebugLink", VfoLink)
    return Radio("A")


@pytest.mark.parametrize("mode", ["fm", "dmr"])
def test_restore_puts_the_vfo_back(bench, monkeypatch, mode):
    """A test that leaves the VFO as a DMR test does (frequency, mode, color code, slot, talk target): restore()
    puts back what the test found, and sends nothing when nothing changed"""
    found = {"vfo": "1", "zone_index": "0", "zone_pos": "0", "rx_hz": "438475000", "tx_hz": "430875000",
             "power": "0", "temp": "0x00", "squelch": "3", "monitor": "0", "hotspot": "0", "mode": mode,
             "dmr.cc": "2", "dmr.ts": "1", "dmr.target_id": "201", "dmr.target_private": "0"}
    state, sent = dict(found), []
    r = _vfo_radio(bench, monkeypatch, state, sent)
    snap = r.snapshot()
    r.restore(snap)
    assert sent == [] and state == found
    state.update({"rx_hz": "438500000", "tx_hz": "438500000", "mode": "dmr", "dmr.cc": "1", "dmr.ts": "2",
                  "dmr.target_id": "9"})
    r.restore(snap)
    if mode == "fm":        # the FM VFO's DMR fields matter in DMR only: put back at the end of the session
        assert all(state[k] == found[k] for k in ("mode", "rx_hz", "tx_hz"))
    else:
        assert state == found


@pytest.mark.parametrize("mode", ["fm", "dmr"])
def test_dmr_vfo_on_a_split_vfo(bench, monkeypatch, mode):
    """A VFO left on the test frequency with a split: dmr_vfo makes it simplex, so nothing transmits on the
    old TX frequency, and the end of the session puts the split back"""
    import hil_config
    monkeypatch.setattr(hil_config, "CONFIG", None)
    monkeypatch.setattr(rfoundry_hil, "skip", lambda kind, reason: pytest.fail(f"skipped: {reason}"))
    found = {"vfo": "1", "rx_hz": "438500000", "tx_hz": "438250000", "mode": mode, "hotspot": "0", "power": "0",
             "ch.color_code": "1", "ch.timeslot": "1", "dmr.cc": "1", "dmr.ts": "1", "dmr.target_id": "9",
             "dmr.target_private": "0", "dmr.active": "1", "dmr.state": "idle"}
    state = dict(found)
    r = _vfo_radio(bench, monkeypatch, state, [])
    monkeypatch.setattr(r, "skip_out_of_band", lambda hz, note="": None)
    monkeypatch.setattr(r, "features", lambda: {"VFO", "DMR"})
    r.dmr_vfo(hz=438500000)
    assert (state["rx_hz"], state["tx_hz"], state["mode"]) == ("438500000", "438500000", "dmr")
    r.dmr_vfo_put_back()
    assert state == found


def _sfr_vfo(bench, monkeypatch, **more):
    """A Radio in a DMR VFO with the SFR view keys, and its state"""
    monkeypatch.setattr(hil_config, "CONFIG", None)
    state = {"vfo": "1", "rx_hz": "438500000", "tx_hz": "438500000", "mode": "dmr", "hotspot": "0", "power": "0",
             "ch.color_code": "1", "ch.timeslot": "1", "ch.rx_hz": "438500000", "ch.tx_hz": "438500000",
             "ch.sfr": "0,0", "dmr.cc": "1", "dmr.ts": "1", "dmr.target_id": "9",
             "dmr.target_private": "0", "dmr.active": "1", "dmr.state": "idle", "dmr.sfr_role": "3", **more}
    now = [0.0]             # wait_for's time-outs, without waiting
    monkeypatch.setattr(rfoundry_hil.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(rfoundry_hil.time, "sleep", lambda s: now.__setitem__(0, now[0] + s))
    r = _vfo_radio(bench, monkeypatch, state, [])
    monkeypatch.setattr(r, "skip_out_of_band", lambda hz, note="": None)
    monkeypatch.setattr(r, "features", lambda: {"VFO", "DMR"})
    monkeypatch.setattr(r, "vfo_session", lambda: nullcontext())
    return r, state


@pytest.mark.parametrize("busy", [0, 2])
def test_dmr_vfo_clears_a_stored_sfr_role(bench, monkeypatch, busy):
    """A repeater role left on the VFO by a run cut short: dmr_vfo takes it off and says so"""
    r, state = _sfr_vfo(bench, monkeypatch, **{"ch.sfr": "3,0", "busy": busy})
    with pytest.warns(UserWarning, match="ch.sfr=3,0"):
        r.dmr_vfo(hz=438500000)
    assert state["ch.sfr"] == "0,0"


def test_dmr_vfo_on_a_build_without_the_sfr(bench, monkeypatch):
    """The role is in the view, the request is unavailable and the role does nothing: dmr_vfo goes on"""
    r, state = _sfr_vfo(bench, monkeypatch, **{"ch.sfr": "3,0"})

    def unavailable(a):
        raise DebugLinkError("unavailable", status=rfoundry_hil.ST_UNAVAILABLE)
    monkeypatch.setattr(r.link, "vfo_sfr_byte", unavailable)
    assert r.dmr_vfo(hz=438500000) == (1, 9, False) and state["ch.sfr"] == "3,0"


@pytest.mark.parametrize("found, fault", [("0,0", None), ("3,0", None), ("0,0", "busy"), ("0,0", "missed"),
                                          ("0,0", "lost")])
def test_the_sfr_role_never_outlives_its_test(bench, monkeypatch, found, fault):
    """The SFR tests' teardown clears the VFO's role: over a role found there, on a radio still transmitting (which
    ignores the request), with the clearing request lost, and after a role request whose answer was lost; the talk
    target and color code go back too"""
    import contextlib

    import test_sfr_standalone as sfr
    r, state = _sfr_vfo(bench, monkeypatch, **{"ch.sfr": found})
    with contextlib.ExitStack() as stack:
        monkeypatch.setattr(sfr, "_vfo_back", stack)
        if fault == "lost":
            state["lost"] = 1
            with pytest.raises(DebugLinkError):
                sfr._vfo_role(r, 438500000, 3, 2, 91)
        else:
            sfr._vfo_role(r, 438500000, 3, 2, 91)
        assert state["ch.sfr"] == "3,0" and state["dmr.cc"] == "2"
        if fault in ("busy", "missed"):
            state[fault] = 2
    assert (state["ch.sfr"], state["dmr.target_id"], state["dmr.cc"]) == ("0,0", "9", "1")


def test_a_role_found_goes_when_the_test_skips(bench, monkeypatch):
    """A split VFO with a role left on it: the SFR test skips before it sets its own, and the role is cleared"""
    import contextlib

    import test_sfr_standalone as sfr
    r, state = _sfr_vfo(bench, monkeypatch, **{"ch.sfr": "3,0", "ch.tx_hz": "430500000"})
    with contextlib.ExitStack() as stack:
        monkeypatch.setattr(sfr, "_vfo_back", stack)
        with pytest.raises(Skipped):
            sfr._vfo_role(r, 438500000, 3, 1)
    assert state["ch.sfr"] == "0,0"


def test_dmr_call_ended_waits_for_the_counters(bench, monkeypatch):
    """The stack idle before the voice path counted the call's last frames: dmr_call_ended returns once the call's
    counters read the same twice, and goes by the counters alone on firmware without dmr.state"""
    for view in ({"dmr.state": "idle"}, {}):
        reads = iter([10, 12, 15, 15, 99])
        r = _vfo_radio(bench, monkeypatch, view, [])
        monkeypatch.setattr(r, "counters", lambda: (0, {"voice.rx_in": next(reads), "modem.irqs": 0}))
        assert r.dmr_call_ended(["voice.rx_in"])["voice.rx_in"] == 15


def test_dmr_vfo_without_a_vfo_takes_the_hil_channel(bench, monkeypatch):
    """A build without the VFO: dmr_vfo selects the HIL zone's DMR channel (made when no test declared it) and sets
    the call's color code, slot and talk target there as temporary changes, instead of skipping"""
    import hil_config
    opts = {"--dmr-freq": 438.5, "--dmr-cc": 1, "--dmr-tg": 9, "--fm-mhz": None, "--outbound-mhz": None,
            "--split-tx-mhz": None, "--keep-codeplug": False}

    class Config:
        def getoption(self, name):
            return opts[name]
    monkeypatch.setattr(hil_config, "CONFIG", Config())
    state = {"vfo": "0", "mode": "dmr", "rx_hz": "438500000", "dmr.cc": "2", "dmr.ts": "1", "dmr.target_id": "201",
             "dmr.target_private": "0", "dmr.active": "1", "dmr.state": "idle"}
    sent = []
    r = _vfo_radio(bench, monkeypatch, state, sent)
    monkeypatch.setattr(r, "features", lambda: {"DMR"})
    monkeypatch.setattr(r, "bands", lambda: None)
    ensured = []

    def ensure(wanted):
        ensured.append(sorted(wanted))
        r._hil = {"index": 7, "pos": {"dmr": 1}, "specs": dict(wanted), "blocks": 0}
    monkeypatch.setattr(r, "hil_zone_ensure", ensure)
    monkeypatch.setattr(r, "hil_channel", lambda key: sent.append(f"hil {key}") or 1)
    assert r.dmr_vfo() == (1, 9, False)
    assert ensured == [["dmr"]] and sent == ["hil dmr", "fields", "target"]
    assert (state["dmr.cc"], state["dmr.target_id"]) == ("1", "9")
    opts["--dmr-freq"] = 438.75         # the HIL channel is on --dmr-freq only
    with pytest.raises(BaseException, match="HIL DMR channel is on") as e:
        r.dmr_vfo(438500000)
    assert rfoundry_hil.skip_kind(e.value) == "not_built"


@pytest.mark.parametrize("fail", ["verify", "write"])
def test_hil_edit_taken_back_when_the_write_fails(bench, monkeypatch, fail):
    """A codeplug edit that only part of reaches the radio (the verify finds a block missing, or the link drops in the
    write): Radio.hil_edit still takes back what was written, so no partial edit stays on the radio"""
    import cps_client
    import hil_zone
    from test_hil_zone import hil_codeplug
    flash = hil_codeplug()
    clean = bytes(flash)
    regions = sorted(hil_zone.REGIONS + [cps_client.SETTINGS_AREA])
    calls = []

    class Link:
        def read_image(self, regs, cache=None):
            return bytearray(flash)

        def write_image(self, img, regs, cache=None):
            moved = [(s, e) for s, e in regs if img[s:e] != flash[s:e]]
            first = not calls
            calls.append(len(moved))
            for s, e in moved[:1] if first else moved:      # the first write stops after one region
                flash[s:e] = img[s:e]
            if first and fail == "write":
                raise OSError("link lost")
            return len(moved), None

        def verify(self, img, regs):
            return [s for s, e in regs if img[s:e] != flash[s:e]]

    r = _vfo_radio(bench, monkeypatch, {}, [])
    monkeypatch.setattr(r, "_fast", lambda job: job(Link(), regions))
    lo, hi = cps_client.SETTINGS_AREA

    def edit(img):
        cps_client.set_channel_tx(img, 1024, 438_750_000)
        entries = hil_zone.area_entries(img[lo:hi])
        entries[hil_zone.KEY_CH_TAG + 1024 - 1] = b"\x02\xff"
        img[lo:hi] = hil_zone.area_build(img[lo:hi], entries)
    with pytest.raises((AssertionError, OSError)):
        with r.hil_edit(edit):
            pass
    assert calls[0] == 2 and len(calls) == 2 and bytes(flash) == clean
