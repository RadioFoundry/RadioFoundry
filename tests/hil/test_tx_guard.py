# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The TX guard (README.md, "Transmit frequencies"): layer 1 refuses a debug link request that would key outside the
rig's tx_mhz, layer 2 (Radio.tx_gate) sets the firmware's test TX limit: blocked outside radio_tx tests, the run's
transmit frequencies in them. No radio: these run
anywhere, and tools/ci.sh runs them."""
import os
import struct
import types

import pytest
from _pytest.outcomes import Skipped

import hil_config
import rfoundry_hil as H


class FakeConfig:
    def __init__(self, allow_rf, tx_mhz, manual=False):
        self.option = types.SimpleNamespace(tx_mhz=tx_mhz)
        self._opts = {"--allow-rf": allow_rf, "--manual": manual}

    def getoption(self, name):
        return self._opts[name]


class FakeLink:
    """The views the guard reads, and the requests that got through"""

    def __init__(self, tx_mhz=461.4625, mode="dmr", aprs_mhz=0.0, via="both"):
        self.views = {"core": {"tx_hz": str(round(tx_mhz * 1e6)), "mode": mode},
                      "aprs": {"aprs.freq_hz": str(round(aprs_mhz * 1e6)), "aprs.block": "ok" if aprs_mhz else "no_freq"},
                      "aprs_set": {"set.aprs_via": via}}
        self.sent = []

    def view(self, sections):
        return dict(self.views[sections[0]])


@pytest.fixture
def rig(monkeypatch):
    sent = []
    monkeypatch.setattr(H, "_request", lambda link, cmd, payload=b"", *a, **k: sent.append((cmd, bytes(payload))))
    monkeypatch.setattr(hil_config, "CONFIG", FakeConfig(True, [461.4625, 446.05]))
    return sent


def ptt(down):
    return H.PTT, struct.pack("<BH", 1 if down else 0, 1000)


@pytest.mark.parametrize("cmd,payload,where", [
    (*ptt(True), "channel"),
    (*ptt(False), None),
    (H.KEY, struct.pack("<BBBb", 0, H.ACTIONS["ptt"], H.PRESS, 0), "channel"),
    (H.KEY, struct.pack("<BBBb", 0, H.ACTIONS["ptt"], H.UP, 0), None),
    (H.KEY, struct.pack("<BBH", 3, H.ACTIONS["ptt"], 500), "channel"),
    (H.KEY, struct.pack("<BBBb", 0, H.ACTIONS["emergency"], H.LONG, 0), "channel"),
    (H.KEY, struct.pack("<BBBb", 0, H.ACTIONS["ok"], H.PRESS, 0), None),
    (H.RADIO, bytes([H.OP_TONE_BURST, 1, 0, 0]), "channel"),
    (H.RADIO, bytes([H.OP_TONE_BURST, 0, 0, 0]), None),
    (H.DMR_DATA, bytes([H.DATA_OP_SMS]) + b"x", "channel"),
    (H.DMR_DATA, bytes([H.DATA_OP_EMERGENCY, 1]), "channel"),
    (H.DMR_DATA, bytes([H.DATA_OP_EMERGENCY, 0]), None),
    (H.APRS, bytes([H.APRS_OP_SEND_NOW]), "position"),
    (H.APRS, bytes([H.APRS_OP_STATUS]) + b"x", "aprs"),
    (H.APRS, bytes([4]) + b"Q0TST", None),       # TEST_CALL: a RAM-only callsign, no transmission
    (H.RADIO, bytes([H.OP_M17, 2]), "channel"),  # M17 BERT transmit
    (H.RADIO, bytes([H.OP_M17, 4]) + b"\xff\xff\xff\xff\xff\xff" + b"hi", "channel"),
    (H.RADIO, bytes([H.OP_M17, 1]), None),       # M17 BERT receive
    (9, b"", None),                     # GET_VIEW
])
def test_keys_tx(cmd, payload, where):
    assert H.keys_tx(cmd, payload) == where


def test_allowed_channel_passes(rig):
    H._guarded_request(FakeLink(461.4625), *ptt(True))
    assert len(rig) == 1


def test_split_channel_refused(rig):
    # found by its RX frequency, the channel transmits elsewhere
    with pytest.raises(RuntimeError, match="467.37500 MHz"):
        H._guarded_request(FakeLink(467.375), H.KEY, struct.pack("<BBH", 3, H.ACTIONS["ptt"], 500))
    assert rig == []


def test_requests_that_dont_key_pass_anywhere(rig):
    H._guarded_request(FakeLink(467.375), *ptt(False))
    H._guarded_request(FakeLink(467.375), H.RADIO, bytes([H.OP_TONE_BURST, 0, 0, 0]))
    assert len(rig) == 2


def test_aprs_frequency_and_dmr_channel(rig):
    H._guarded_request(FakeLink(461.4625, "fm", aprs_mhz=446.05), H.APRS, bytes([H.APRS_OP_SEND_NOW]))
    with pytest.raises(RuntimeError, match="144.39000"):
        H._guarded_request(FakeLink(461.4625, "fm", aprs_mhz=144.39), H.APRS, bytes([H.APRS_OP_SEND_NOW]))
    with pytest.raises(RuntimeError, match="467.37500"):     # positions over DMR go on the DMR channel
        H._guarded_request(FakeLink(467.375, "dmr", aprs_mhz=446.05), H.APRS, bytes([H.APRS_OP_SEND_NOW]))
    assert len(rig) == 1


def test_aprs_position_by_its_way_out(rig):
    send = (H.APRS, bytes([H.APRS_OP_SEND_NOW]))
    H._guarded_request(FakeLink(461.4625, "dmr", aprs_mhz=144.39, via="dmr"), *send)    # over DMR: no AFSK
    H._guarded_request(FakeLink(467.375, "dmr", aprs_mhz=446.05, via="rf"), *send)      # by AFSK: the channel idles
    with pytest.raises(RuntimeError, match="467.37500"):
        H._guarded_request(FakeLink(467.375, "dmr", aprs_mhz=446.05, via="dmr"), *send)
    with pytest.raises(RuntimeError, match="144.39000"):
        H._guarded_request(FakeLink(461.4625, "dmr", aprs_mhz=144.39, via="rf"), *send)
    link = FakeLink(461.4625, "dmr", aprs_mhz=144.39)
    del link.views["aprs_set"]["set.aprs_via"]      # a firmware that doesn't report it gets both checked
    with pytest.raises(RuntimeError, match="144.39000"):
        H._guarded_request(link, *send)
    with pytest.raises(RuntimeError, match="144.39000"):      # a message goes by AFSK whatever the via
        H._guarded_request(FakeLink(461.4625, "dmr", aprs_mhz=144.39, via="dmr"), H.APRS, bytes([H.APRS_OP_MESSAGE]) + b"x")
    H._guarded_request(FakeLink(467.375, "dmr", aprs_mhz=446.05), H.APRS, bytes([H.APRS_OP_STATUS]) + b"x")
    assert len(rig) == 3


def test_aprs_frequency_only_when_rf_aprs_can_send(rig):
    link = FakeLink(461.4625, "fm", aprs_mhz=144.39)
    link.views["aprs"]["aprs.block"] = "not_amateur"
    H._guarded_request(link, H.APRS, bytes([H.APRS_OP_SEND_NOW]))
    assert len(rig) == 1


def test_no_check_without_allow_rf(rig, monkeypatch):
    monkeypatch.setattr(hil_config, "CONFIG", FakeConfig(False, []))
    H._guarded_request(FakeLink(467.375), *ptt(True))      # layer 2 keeps a radio without --allow-rf off the air
    assert len(rig) == 1


class GateLink:
    """The core view's txlim key (built False: firmware without the test TX limit) and the limits set"""

    def __init__(self, built=True):
        self.built = built
        self.limits = []

    def view(self, sections):
        assert sections == ["core"]
        return {"txlim": "off"} if self.built else {}

    def tx_limit(self, block=False, mhz=()):
        self.limits.append("block" if block else tuple(mhz))


def gated(built=True):
    r = H.Radio.__new__(H.Radio)
    r.link = GateLink(built)
    r._txlim = None
    return r


def run_config(allow_rf):
    cfg = FakeConfig(allow_rf, [461.4625, 446.05, 467.375])
    cfg.option.dmr_freq = cfg.option.fm_mhz = 461.4625
    cfg.option.aprs_test_mhz = 446.05
    return cfg


def test_run_tx_mhz(monkeypatch):
    monkeypatch.setattr(hil_config, "CONFIG", run_config(True))
    assert hil_config.run_tx_mhz() == [446.05, 461.4625]       # each once, and not all of tx_mhz
    monkeypatch.setattr(hil_config, "CONFIG", run_config(False))
    assert hil_config.run_tx_mhz() == []


def test_run_tx_mhz_wattmeter(monkeypatch):
    """With --manual the wattmeter check's frequencies (default 445 and 146) join the run's, only those in tx_mhz"""
    cfg = run_config(True)
    cfg._opts["--manual"] = True
    cfg.option.tx_mhz = cfg.option.tx_mhz + [146.0]
    monkeypatch.setattr(hil_config, "CONFIG", cfg)
    assert hil_config.wattmeter_mhz() == [445.0, 146.0]
    assert hil_config.run_tx_mhz() == [146.0, 446.05, 461.4625]     # 445 isn't in tx_mhz
    cfg.option.wattmeter_mhz = "446.05, 461.4625"
    assert hil_config.wattmeter_mhz() == [446.05, 461.4625]
    assert hil_config.run_tx_mhz() == [446.05, 461.4625]
    cfg._opts["--manual"] = False
    cfg.option.wattmeter_mhz = None
    assert hil_config.run_tx_mhz() == [446.05, 461.4625]            # no person at the meter: none of them


def test_gate_blocks_outside_radio_tx(monkeypatch):
    monkeypatch.setattr(hil_config, "CONFIG", run_config(True))
    r = gated()
    assert r.tx_gate(False) and r.tx_gate(True) and r.tx_gate(False)
    r.tx_gate_end()
    assert r.link.limits == ["block", (446.05, 461.4625), "block", ()]


def test_gate_blocks_radio_tx_without_frequencies(monkeypatch):
    monkeypatch.setattr(hil_config, "CONFIG", run_config(False))
    r = gated()
    r.tx_gate(True)
    assert r.link.limits == ["block"]


def test_gate_without_the_limit(monkeypatch):
    monkeypatch.setattr(hil_config, "CONFIG", run_config(True))
    r = gated(False)
    assert not r.tx_gate(False) and not r.tx_gate(True)
    r.tx_gate_end()
    assert r.link.limits == []


def test_run_tx_mhz_t3_payload(monkeypatch):
    """--t3-payload-tx-mhz joins the run's transmit frequencies (the firmware's TX limit lets a granted call key)"""
    cfg = run_config(True)
    cfg.option.t3_payload_tx_mhz = "467.375, 461.4625"
    monkeypatch.setattr(hil_config, "CONFIG", cfg)
    assert hil_config.t3_payload_tx_mhz() == [467.375, 461.4625]
    assert hil_config.run_tx_mhz() == [446.05, 461.4625, 467.375]
    monkeypatch.setattr(hil_config, "CONFIG", run_config(False))
    assert hil_config.run_tx_mhz() == []


def t3_link(on=False, tx_mhz=0.0):
    link = FakeLink()
    link.views["t3"] = {"t3.on": "1" if on else "0", "t3.tx_hz": str(round(tx_mhz * 1e6))}
    return link


def t3_system(opts):
    return H.T3, bytes([H.T3_OP_SYSTEM]) + struct.pack("<IBHBHBIBBhHB", 0, 1, 5, 1, opts, 2, 0, 0, 0, 0, 0, 0)


def t3_ctrl(tx_mhz):
    return H.T3, bytes([H.T3_OP_CTRL]) + struct.pack("<HIIB", 1, 450012500, round(tx_mhz * 1e6), 0xFF)


@pytest.mark.parametrize("op,where", [(H.T3_OP_START, "t3"), (12, "t3"), (13, "t3"), (19, "t3"), (9, None),
                                      (H.T3_OP_CTRL, None)])
def test_keys_tx_t3(op, where):
    assert H.keys_tx(H.T3, bytes([op])) == where


def test_t3_start_checks_the_staged_control_channel(rig):
    """Not started yet: the guard checks the control channel staged through the link"""
    link = t3_link()
    H._guarded_request(link, *t3_system(0x20))
    H._guarded_request(link, *t3_ctrl(467.375))
    with pytest.raises(RuntimeError, match="467.37500 MHz"):
        H._guarded_request(link, H.T3, bytes([H.T3_OP_START]))
    link = t3_link()
    H._guarded_request(link, *t3_system(0x20))
    H._guarded_request(link, *t3_ctrl(461.4625))
    H._guarded_request(link, H.T3, bytes([H.T3_OP_START]))
    assert rig[-1] == (H.T3, bytes([H.T3_OP_START]))


def test_t3_listen_only_start_passes(rig):
    link = t3_link()
    H._guarded_request(link, *t3_system(0x21))
    H._guarded_request(link, *t3_ctrl(467.375))
    H._guarded_request(link, H.T3, bytes([H.T3_OP_START]))
    assert rig[-1] == (H.T3, bytes([H.T3_OP_START]))


def test_t3_camped_checks_its_control_channel(rig):
    with pytest.raises(RuntimeError, match="467.37500 MHz"):
        H._guarded_request(t3_link(True, 467.375), H.T3, bytes([12]) + struct.pack("<IBB", 1, 1, 37))
    H._guarded_request(t3_link(True, 461.4625), H.T3, bytes([12]) + struct.pack("<IBB", 1, 1, 37))


class FakeSiteLine:
    """bench_line for SdrBench's site ops: the board takes the start, and its site reads as never ready"""
    BenchLineError = type("BenchLineError", (Exception,), {})

    def __init__(self):
        self.ops = []

    @staticmethod
    def address(api):
        return api

    def request(self, where, req, timeout=30.0):
        self.ops.append(req.get("action"))
        if req.get("action") == "status":
            return {"site": {"running": True, "starting": True, "air": []}}
        return {}


def test_site_that_never_gets_ready_is_stopped(monkeypatch):
    """A site the board started but that missed its wait used to key on for its full hour after the run"""
    line = FakeSiteLine()
    monkeypatch.setattr(H.SdrBench, "_line", staticmethod(lambda: line))
    monkeypatch.setattr(H.time, "sleep", lambda s: None)
    clock = iter(range(0, 10000, 50))
    monkeypatch.setattr(H.time, "monotonic", lambda: next(clock))
    monkeypatch.setattr(H.SdrBench, "_tx_check", lambda self, mhz: None)     # no rig plan here
    bench = H.SdrBench(allow_rf=True, api="bench")
    with pytest.raises(H.RigError, match="isn't running"):
        bench.site_start("t3", [(420.5, 420.5)], 2, wait_s=120.0)
    assert "start" in line.ops and "stop" in line.ops[line.ops.index("start"):]


def test_ysf_bench_calls_carry_the_operator_callsign():
    """A YSF call the bench sends names its source: every test_ysf.bench_call takes the callsign from --callsign, never
    a made-up literal"""
    import ast
    here = os.path.dirname(os.path.abspath(__file__))
    bad = []
    for name in sorted(os.listdir(here)):
        if not name.endswith(".py"):
            continue
        tree = ast.parse(open(os.path.join(here, name), encoding="utf-8").read())
        for node in ast.walk(tree):
            if not (isinstance(node, ast.Call) and getattr(node.func, "id", None) == "bench_call"):
                continue
            args = node.args
            if len(args) < 3 or getattr(args[1], "id", None) != "pytestconfig":
                continue    # test_dmr_audio_smoke's own bench_call
            if isinstance(args[2], ast.Constant):
                bad.append(f"{name}:{node.lineno}")
    assert not bad, f"YSF bench calls with a literal callsign: {bad}"


def test_t3_bench_site_without_allow_rf_skips(monkeypatch):
    """A run without --allow-rf on a rig with a Tier III bench site stopped at the first Tier III test (the site's
    RigError ends the run), so no receive test after it ran"""
    import test_t3_site as T
    bench = H.SdrBench(allow_rf=False, api="bench")
    monkeypatch.setattr(H.SdrBench, "_line", staticmethod(lambda: pytest.fail("the site was asked for")))
    opts = {"--t3-system": "0,1,1", "--t3-cc": 2, "--ambe": None}
    cfg = types.SimpleNamespace(option=types.SimpleNamespace(**{hil_config.key("t3-bench-site"): "420.5:420.5"}),
                                getoption=opts.get)
    req = types.SimpleNamespace(getfixturevalue=lambda name: bench)
    wrapped = getattr(T.t3_bench, "__pytest_wrapped__", None)    # the fixture's own function (pytest before 8.4)
    body = wrapped.obj if wrapped is not None else T.t3_bench.__wrapped__
    with pytest.raises(Skipped, match="allow-rf"):
        next(body(cfg, req))
