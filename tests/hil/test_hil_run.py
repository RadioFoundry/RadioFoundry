# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""hil_run.py without a radio: a rig error stops the run, so do N failures in a row with the same error, and --resume
runs only what the last run left. Each case runs pytest on a few throwaway tests in a temporary directory."""
import os
import subprocess
import sys
import textwrap

import pytest
from _pytest.outcomes import Skipped

from rfoundry_hil import Radio

HERE = os.path.dirname(os.path.abspath(__file__))


def test_snapshot_rejects_unrestorable_squelch():
    radio = Radio.__new__(Radio)
    radio.view = lambda sections: {"temp": "0x02", "sql_adaptive_level": "4"}
    with pytest.raises(Skipped, match="temporary squelch"):
        radio.snapshot()

    radio.view = lambda sections: {"temp": "0x00", "sql_adaptive_level": "4"}
    snap = radio.snapshot()
    radio.link = object()
    radio.view = lambda sections: {"sql_adaptive_level": "5"}
    with pytest.raises(AssertionError, match="restore it manually"):
        radio.restore(snap)

CONFTEST = """
import hil_run

def pytest_addoption(parser):
    hil_run.add_options(parser.getgroup("t"))

def pytest_configure(config):
    config.pluginmanager.register(hil_run.Plugin(config), "rfoundry-hil-run")
"""


def run(tmp_path, tests, *args):
    """pytest on tests (the source of one test module) in tmp_path, which keeps its cache between calls: (exit status,
    output)"""
    (tmp_path / "conftest.py").write_text(CONFTEST)
    (tmp_path / "pytest.ini").write_text("[pytest]\n")
    (tmp_path / "test_x.py").write_text(textwrap.dedent(tests))
    env = dict(os.environ, PYTHONPATH=HERE + os.pathsep + os.environ.get("PYTHONPATH", ""))
    p = subprocess.run([sys.executable, "-m", "pytest", "-rA", "-W", "ignore", *args], cwd=tmp_path, env=env,
                       capture_output=True, text=True, timeout=120)
    return p.returncode, p.stdout + p.stderr


RIG = """
import os
from hil_run import RigError

def test_a():
    pass

def test_b():
    if not os.path.exists("rig_ok"):
        raise RigError("the bench board stopped answering")

def test_c():
    pass
"""


def test_rig_error_stops_and_resume_carries_on(tmp_path):
    rc, out = run(tmp_path, RIG)
    assert rc == 2, out          # pytest: interrupted
    assert "1 passed" in out and "1 failed" in out and "test_c" not in out, out
    assert "run stopped" in out and "--resume" in out, out
    (tmp_path / "rig_ok").write_text("")
    rc, out = run(tmp_path, RIG, "--resume")
    assert rc == 0, out
    assert "PASSED test_x.py::test_b" in out and "PASSED test_x.py::test_c" in out and "test_a" not in out, out
    assert "1 deselected" in out, out


def test_rig_errors_continue(tmp_path):
    rc, out = run(tmp_path, RIG, "--rig-errors", "continue")
    assert "2 passed" in out and "1 failed" in out, out


SAME = """
import pytest

@pytest.mark.parametrize("n", range(6))
def test_same(n):
    raise AssertionError(f"bench frequency {440 + n}.100 MHz not in tx_mhz")
"""


def test_same_failure_stops(tmp_path):
    rc, out = run(tmp_path, SAME)
    assert "3 failed" in out and "same error" in out, out
    rc, out = run(tmp_path, SAME, "--same-failure", "0")
    assert "6 failed" in out, out


SAME_FIXED = """
import os
import pytest

def test_ok():
    pass

@pytest.mark.parametrize("n", range(4))
def test_same(n):
    if not os.path.exists("rig_ok"):
        raise AssertionError(f"bench frequency {440 + n}.100 MHz not in tx_mhz")
"""


def test_same_failure_resume_runs_them_again(tmp_path):
    rc, out = run(tmp_path, SAME_FIXED)
    assert "1 passed" in out and "3 failed" in out and "same error" in out, out
    (tmp_path / "rig_ok").write_text("")
    rc, out = run(tmp_path, SAME_FIXED, "--resume")
    assert "PASSED test_x.py::test_same[0]" in out and "PASSED test_x.py::test_same[3]" in out, out
    assert "test_ok" not in out and "1 deselected" in out, out


def test_rig_error_continue_not_done(tmp_path):
    run(tmp_path, RIG, "--rig-errors", "continue")
    (tmp_path / "rig_ok").write_text("")
    rc, out = run(tmp_path, RIG, "--resume")
    assert rc == 0 and "PASSED test_x.py::test_b" in out and "2 deselected" in out, out


def test_rig_error_without_text(tmp_path):
    rc, out = run(tmp_path, "from hil_run import RigError\n\ndef test_e():\n    raise RigError()\n")
    assert "INTERNALERROR" not in out and "1 failed" in out and "run stopped" in out, out


def test_without_resume_starts_over(tmp_path):
    run(tmp_path, RIG)
    (tmp_path / "rig_ok").write_text("")
    rc, out = run(tmp_path, RIG)
    assert rc == 0 and "PASSED test_x.py::test_a" in out and "3 passed" in out, out
