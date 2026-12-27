# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""bench_line: the job a bench_tx or bench_repeater command line sends a bench board (job_from_args), and the stop on a
transmit fault. No radio: these run anywhere, and tools/ci.sh runs them. An outbound's voice calls went as a string,
so the board refused every call ("outbound --voice: a list of 1-8 calls") and the outbound voice tests skipped. A bench
transmitter that sent zeros for most of every key went unnoticed for hours, and the runs recorded a deaf radio."""
import json
import os
import socket
import sys
import threading

import pytest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "tools", "bench"))
import bench_line  # noqa: E402


def test_voice_goes_as_a_list():
    job = bench_line.job_from_args("bench_tx", "--freq 446.1 --cc 1 outbound --seconds 9.5 "
                                               "--voice '[{\"slot\":1,\"src\":3100001,\"dst\":202}]'")
    assert job == {"tool": "bench_tx", "freq": 446.1, "cc": 1, "cmd": "outbound", "seconds": 9.5,
                   "voice": [{"slot": 1, "src": 3100001, "dst": 202}]}


def test_text_and_hex_stay_strings():
    job = bench_line.job_from_args("bench_tx", ["--talker-alias", "123", "--fid", "10", "csbk", "--private"])
    assert job == {"tool": "bench_tx", "talker_alias": "123", "fid": "10", "cmd": "csbk", "private": True}


def test_bad_json_names_the_option():
    with pytest.raises(ValueError, match="--voice takes JSON"):
        bench_line.job_from_args("bench_tx", ["outbound", "--voice", "[{slot:1}]"])


CLEAN = {"ok": True, "zeros_ms": 0.0, "gaps": 0, "dry": 0, "slips": 0}
ZEROS = {"ok": False, "zeros_ms": 480.0, "gaps": 1, "dry": 0, "slips": 0}


def test_tx_fault_text():
    assert bench_line.tx_fault_text(None) is None                   # the board doesn't report: unknown, not a fault
    assert bench_line.tx_fault_text(CLEAN) is None
    assert bench_line.tx_fault_text(ZEROS) == "480 ms of zeros in 1 gaps"
    assert "fell behind 2" in bench_line.tx_fault_text({"ok": False, "slips": 2})


def test_tx_stuck_text():
    assert bench_line.tx_stuck_text({"transmitter": None}) is None
    assert bench_line.tx_stuck_text({"transmitter": {"last_zeros_ago_s": None}}) is None
    assert bench_line.tx_stuck_text({"transmitter": {"last_zeros_ago_s": 60.0}}) is None
    assert "stuck" in bench_line.tx_stuck_text({"transmitter": {"last_zeros_ago_s": 0.4}})


def board(replies):
    """A bench board on localhost: each connection gets the next list of reply lines"""
    srv = socket.create_server(("127.0.0.1", 0))

    def serve():
        for lines in replies:
            c, _ = srv.accept()
            with c:
                c.makefile("rb").readline()
                c.sendall(b"".join(json.dumps(d).encode() + b"\n" for d in lines))
        srv.close()
    threading.Thread(target=serve, daemon=True).start()
    return f"127.0.0.1:{srv.getsockname()[1]}"


IDLE = [{"transmitter": {"zeros_ms": 0.0, "gaps": 0, "dry": 0, "slips": 0, "last_zeros_ago_s": None}}]


@pytest.mark.parametrize("fault, extra, rc", [(CLEAN, [], 0), (ZEROS, [], 74), (ZEROS, ["--continue-on-bench-error"], 0),
                                              (None, [], 0)])
def test_run_stops_on_a_transmit_fault(fault, extra, rc):
    job = [{"started": 1}] + ([{"tx_fault": fault}] if fault else []) + [{"exit": 0}]
    assert bench_line.main(extra + [board([IDLE, job]), "run", "bench_tx", "--freq", "446.1", "voice"]) == rc


def test_run_warns_on_a_stuck_transmitter(capsys):
    """Zeros before the job are board-wide (maybe another session's key): a warning, and the job runs"""
    stuck = [{"transmitter": {"zeros_ms": 9e5, "gaps": 2, "dry": 0, "slips": 0, "last_zeros_ago_s": 0.3}}]
    job = [{"started": 1}, {"exit": 0}]
    assert bench_line.main([board([stuck, job]), "run", "bench_tx", "--freq", "446.1", "voice"]) == 0
    assert "warning" in capsys.readouterr().err


def test_request_keeps_the_done_records_fault():
    r = bench_line.Request(bench_line.address(board([[{"tx": {}}, {"started": 1}, {"done": {"tx_fault": ZEROS}}]])),
                           {"op": "tx"})
    assert r.wait(5) and r.tx_fault == ZEROS


def test_a_later_clean_key_keeps_the_fault():
    job = [{"started": 1}, {"tx_fault": ZEROS}, {"tx_fault": CLEAN}, {"exit": 0}]
    assert bench_line.main([board([IDLE, job]), "run", "bench_tx", "--freq", "446.1", "voice"]) == 74
