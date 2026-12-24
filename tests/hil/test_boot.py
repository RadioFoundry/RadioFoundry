# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Copyright (c) 2026 ChrisVDev
"""The radio is up and the debug link works: version and features, screenshot geometry, no stalls, error replies."""
import struct
import time

import pytest

from rfoundry_hil import DebugLinkError, as_int, skip
from rfoundry_debug import PING, ST_BAD_ARG, UNUSED_COMMAND, VIEW_SECTIONS, frame


@pytest.mark.feature("debuglink")
def test_version_and_features(radio):
    v = radio.version(fresh=True)
    assert v.get("proto") == "1"
    assert v.get("board"), "board name"
    assert v.get("git") and v["git"] != "unknown", "firmware built from a git tree"
    feats = radio.features()
    assert {"HOSTLINK", "DEBUGLINK"} <= feats, feats    # USB too on radios that have it (not the DM-32)
    assert "FM" in feats or "DMR" in feats


@pytest.mark.feature("debuglink")
def test_ping_latency(radio):
    times = [radio.ping() for _ in range(20)]
    assert max(times) < 0.15, f"slowest ping {max(times) * 1000:.0f} ms"


@pytest.mark.feature("debuglink")
def test_screenshot_geometry(radio, shots):
    w, h, bpp = (int(x) for x in radio.version()["display"].split("x"))
    if bpp == 4:
        bpp = 16        # a 16-color panel is sent as RGB565 (debuglink.md 3.3)
    info, data, stable = radio.screenshot()
    assert (info["width"], info["height"], info["bpp"]) == (w, h, bpp)
    stride = w * 2 if bpp == 16 else (w + 7) // 8
    assert len(data) == info["total"] == stride * h
    assert stable, "the screen kept changing during the capture"
    assert info.get("packed"), "the firmware sent only the RGB565 form, not the packed one (debuglink.md 3.3)"
    radio.save_screenshot(f"{shots}/boot.png")


@pytest.mark.feature("debuglink")
def test_no_stalls(radio):
    """The firmware clock advances with wall time, the link answers throughout, nothing timed out."""
    link0 = radio.view(["link"])
    t0, m0 = time.monotonic(), as_int(link0["uptime_ms"])
    for _ in range(10):
        radio.ping()
        time.sleep(0.2)
    link1 = radio.view(["link"])
    dt_fw = (as_int(link1["uptime_ms"]) - m0) / 1000
    dt = time.monotonic() - t0
    assert abs(dt_fw - dt) < 0.3, f"firmware clock {dt_fw:.2f} s vs wall {dt:.2f} s"
    assert link1["dl.timeouts"] == link0["dl.timeouts"], "partial frames timed out"
    assert link1["dl.bad_crc"] == link0["dl.bad_crc"]


@pytest.mark.feature("debuglink")
def test_view_sections(radio):
    v = radio.view()
    for k in ("view", "state", "rx_hz", "ch.name", "dmr.built", "hostlink", "ui.screen", "input.idle_ms"):
        assert k in v, k
    # View 7: bands moved from the core section to board.bands; view 8: YSF's voice, receive option and room keys
    # moved from the ysf section; view 9: the APRS receiver's keys moved to their own section; view 10: the DMR
    # modem's, P25 Phase 2's and the radio settings' keys moved to their own sections (debuglink.md 3.7)
    assert v["view"] == "10"
    assert "bands" not in radio.core() and radio.link.view(["board"]).get("board.bands"), "board.bands"
    # Every transmit band is one of the bands
    b = radio.link.view(["board"])
    assert "board.bands_tx" in b, "board.bands_tx"
    # Each transmit band lies in a receive band: one that starts in the air band transmits from 137 MHz on a radio
    # that receives AM there (debuglink.md, board.bands_tx)
    rx = [tuple(int(x) for x in r.split("-")) for r in b["board.bands"].split(",")]
    for r in filter(None, b["board.bands_tx"].split(",")):
        lo, hi = (int(x) for x in r.split("-"))
        assert any(a <= lo < hi <= z for a, z in rx), (r, b)
    # The core section fits one reply: a cut one drops its last keys (hotspot, hs_power, serial) without an error
    core = radio.core()
    assert core.get("truncated") != "1" and "serial" in core, core


@pytest.mark.feature("adaptive_sql")
@pytest.mark.needs_switch("ADAPTIVE_SQL")
def test_squelch_diagnostics_view(radio):
    """Check the current threshold in the channel view."""
    core = radio.core()
    channel = radio.view(["channel"])
    value = channel["sql_open_below"]
    assert core.get("truncated") != "1" and "serial" in core, core
    assert channel.get("truncated") != "1", channel
    if value != "unavailable":
        if value == "adaptive":
            assert channel.get("sql_mode") == "adaptive", channel
        elif as_int(channel["sql_fixed_level"]) == 0:
            assert value == "always", channel
        else:
            assert 0 <= as_int(value) <= 255, channel


@pytest.mark.feature("adaptive_sql")
@pytest.mark.needs_switch("ADAPTIVE_SQL")
def test_adaptive_squelch_view(radio):
    """Read the adaptive state without changing the radio or transmitting."""
    channel = radio.view(["channel"])
    if "sql_mode" not in channel:
        skip("not_built", "firmware without adaptive squelch diagnostics")
    assert channel["sql_mode"] in ("fixed", "waiting", "learning", "adaptive", "unavailable"), channel
    if channel["sql_mode"] == "adaptive":
        assert channel["sql_open_below"] == "adaptive", channel
    assert channel.get("truncated") != "1", channel
    assert 0 <= as_int(channel["sql_fixed_level"]) <= 9, channel
    assert 0 <= as_int(channel["sql_adaptive_level"]) <= 9, channel
    assert channel["sql_floor_valid"] in ("0", "1"), channel
    if channel["sql_floor_valid"] == "1":
        assert -32768 <= as_int(channel["sql_floor_rssi"]) <= 32767, channel
        assert 0 <= as_int(channel["sql_floor_noise"]) < 255, channel
        assert 0 <= as_int(channel["sql_bucket"]) <= 10, channel


@pytest.mark.feature("debuglink")
def test_every_section_fits(radio):
    """Every view section fits one reply. A cut one ends with truncated=1 and drops its last keys without an error, so
    a test that reads one of them skips or fails for a reason it can't see (debuglink.md 3.7)."""
    cut = {}
    for i, name in enumerate(VIEW_SECTIONS):
        try:
            _, _, kv = radio.link.view_section(i)
        except DebugLinkError as e:
            if e.status == ST_BAD_ARG:
                break           # older firmware: no more sections
            raise
        if kv.get("truncated") == "1":
            cut[name] = list(kv)[-1] if len(kv) > 1 else ""
    assert not cut, "sections cut short (the last key that fit): " + \
        ", ".join(f"{n} after {k}" for n, k in cut.items())


@pytest.mark.feature("debuglink")
def test_diag_has_clock_and_lines(radio):
    ms0, lines = radio.link.diag()
    assert len(lines) >= 2 and lines[0].startswith("radio ")
    time.sleep(0.5)
    ms1, _ = radio.link.diag()
    assert 300 < ms1 - ms0 < 1500


@pytest.mark.feature("debuglink")
def test_reset_counters_returns_clock(radio):
    t = radio.reset_counters()
    assert abs(t - as_int(radio.view(["link"])["uptime_ms"])) < 1000


@pytest.mark.feature("debuglink")
def test_log_readable(radio):
    dropped, text = radio.log()
    assert dropped >= 0
    assert all(line.split(" ", 1)[0].isdigit() for line in text.splitlines()), text[:200]


@pytest.mark.feature("debuglink")
def test_unknown_command_and_bad_crc(radio):
    with pytest.raises(DebugLinkError) as e:
        radio.link.request(UNUSED_COMMAND)
    assert e.value.status == 1
    # A frame with a broken CRC gets an error frame (command 0xFF, status 5)
    f = bytearray(frame(PING, 0x33, b"x"))
    f[-1] ^= 0xFF
    radio.link.s.write(bytes(f))
    r = radio.link._read_frame(time.monotonic() + 1.0)
    assert r is not None and r[0] == 0xFF and r[1] == 0x33 and r[2][0] == 5, r
    radio.ping()   # still fine afterwards


@pytest.mark.feature("debuglink")
def test_oversized_request_rejected(radio):
    # One byte over the radio's own limit: a FOTA build takes longer requests (dl_frame.h DL_REQ_MAX)
    req_max = int(radio.version().get("req_max", 64))
    hdr = bytes([0xA5, 0x5A, 0x01, 0x44]) + struct.pack("<H", req_max + 1)
    radio.link.s.write(hdr)
    r = radio.link._read_frame(time.monotonic() + 1.0)
    assert r is not None and r[0] == 0xFF and r[2][0] == 6, r
    radio.ping()
