# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""How a HIL run stops and picks up again (README.md, "Fail fast and resume").

A run stops at the first rig error: the SDR bench gone or busy, an option or a frequency missing, the radio no longer
answering. Every test after one would fail or skip for the same reason, so going on only costs time. It also stops when
--same-failure tests in a row fail with the same error: a set-up problem nobody named yet.

Each run keeps its progress in pytest's cache: the tests that ended (passed, failed or skipped) and the firmware they
ran on. --resume leaves those out and runs the rest, so a run stopped by the rig carries on where it stopped once the
rig is fixed. A test that failed on a rig error, or in a --same-failure stop, counts as not run.

No serial or bench imports here: the plugin's own tests (test_hil_run.py) run without a radio."""
import re

import pytest

CACHE_KEY = "rfoundry-hil/progress"
SAME_FAILURE = 3


class RigError(RuntimeError):
    """A failure of the rig, not the radio: the SDR bench unreachable, busy or missing an option, a frequency or a lease
    the run needs. It stops the run (--rig-errors stop)."""


def add_options(group):
    group.addoption("--resume", action="store_true",
                    help="leave out the tests that ended in the last run on this firmware (its progress in "
                         ".pytest_cache) and run the rest: after a run stopped by the rig, or cut short")
    group.addoption("--rig-errors", choices=("stop", "continue"), default="stop",
                    help="stop (default): the first rig error (RigError, the radio not answering, the bench "
                         "missing) ends the run; continue: report it as the test's failure and go on")
    group.addoption("--same-failure", type=int, default=SAME_FAILURE, metavar="N",
                    help=f"end the run when N tests in a row fail with the same error (default {SAME_FAILURE}, 0 off)")


# Fixtures that take the radio's serial debug link away for their module (hil_plugin.restore_radio): its link closed
# (the radio on the network) or carrying PPP, which a debug link frame would end (ppp.md 4)
SERIAL_OFF = ("net", "ws", "ppp")


def _first_line(excinfo):
    return (str(excinfo.value).strip().splitlines() or [""])[0]


def signature(excinfo):
    """An error's type and first line, numbers masked: what N failures in a row have in common when one set-up
    problem caused them"""
    if excinfo is None:
        return None
    first = re.sub(r"[0-9]+(\.[0-9]+)?", "#", _first_line(excinfo))
    return f"{excinfo.type.__name__}: {first[:200]}"


def _radio_gone(item, excinfo):
    """True when the test failed on the debug link (or its serial port, an OSError) and the radio no longer answers a
    ping. Not asked when the test has the link away (SERIAL_OFF) or over the air, where a ping is a burst on the
    channel."""
    if excinfo is None or not any(t.__name__ in ("DebugLinkError", "OSError") for t in excinfo.type.__mro__):
        return False
    if any(f in getattr(item, "fixturenames", ()) for f in SERIAL_OFF):
        return False
    radio = item.funcargs.get("radio") if hasattr(item, "funcargs") else None
    if radio is None or not hasattr(radio, "ping") or getattr(getattr(radio, "link", None), "air", False):
        return False
    try:
        radio.ping()
        return False
    except Exception:       # noqa: BLE001 (any way the ping fails, the radio is gone)
        return True


class Plugin:
    def __init__(self, config):
        self.config = config
        self.cache = getattr(config, "cache", None)
        self.resume = config.getoption("--resume")
        self.rig_stop = config.getoption("--rig-errors") == "stop"
        self.same_max = config.getoption("--same-failure")
        self.prev = (self.cache.get(CACHE_KEY, None) if self.cache is not None else None) or {}
        self.done = dict(self.prev.get("done", {})) if self.resume else {}
        self.firmware = self.prev.get("firmware") if self.resume else None
        self.left_out = 0
        self.stopped = None         # (nodeid, reason): the run's stop
        self.same = (None, [])      # the last failure's signature and the nodeids that failed with it in a row
        self.rigged = set()         # nodeids a rig error ended: not done
        if self.resume and self.cache is None:
            raise pytest.UsageError("--resume needs pytest's cache (not -p no:cacheprovider)")

    # --- resume ---

    def pytest_collection_modifyitems(self, config, items):
        if not self.resume:
            return
        keep, gone = [], []
        for item in items:
            (gone if item.nodeid in self.done else keep).append(item)
        if gone:
            config.hook.pytest_deselected(items=gone)
            items[:] = keep
        self.left_out = len(gone)

    def firmware_seen(self, version):
        """The radio fixture's firmware (its VERSION's git, else the whole answer): --resume refuses another one, the
        results it would leave out belong to the old build"""
        fw = version.get("git") or " ".join(f"{k}={v}" for k, v in sorted(version.items()))
        if self.resume and self.firmware and self.left_out and fw != self.firmware:
            pytest.exit(f"--resume: the radio runs {fw}, the run being resumed ran {self.firmware}; "
                        "run without --resume", returncode=4)
        self.firmware = fw
        self._save()

    def _save(self):
        if self.cache is not None:
            self.cache.set(CACHE_KEY, {"firmware": self.firmware, "done": self.done,
                                       "stopped": list(self.stopped) if self.stopped else None})

    # --- fail fast ---

    def _stop(self, item, why):
        if self.stopped is None:
            self.stopped = (item.nodeid, why)
            item.session.shouldstop = f"rfoundry-hil: {why}"

    @pytest.hookimpl(wrapper=True)
    def pytest_runtest_makereport(self, item, call):
        report = yield
        if report.failed:
            ex = call.excinfo
            rig = ex is not None and isinstance(ex.value, RigError)
            if rig:
                self.rigged.add(item.nodeid)        # not done: --resume runs it again once the rig is fixed
            if self.rig_stop and (rig or _radio_gone(item, ex)):
                self.rigged.add(item.nodeid)        # the radio gone: not done either
                what = "the rig" if rig else "the radio stopped answering"
                self._stop(item, f"{what} ({report.when} of {item.nodeid}): {_first_line(ex)[:300]}")
            elif report.when == "call" or report.when == "setup":
                sig = signature(ex)
                run = self.same[1] + [item.nodeid] if sig is not None and sig == self.same[0] else [item.nodeid]
                self.same = (sig, run)
                if self.same_max and len(run) >= self.same_max:
                    # The set-up problem failed them all: not done, --resume runs them again once it is fixed
                    self.rigged.update(run)
                    self.done = {k: v for k, v in self.done.items() if k not in self.rigged}
                    self._stop(item, f"{len(run)} tests in a row failed with the same error ({sig}): a set-up "
                                     f"problem? --same-failure 0 runs on")
        elif report.when == "call" and report.passed:
            self.same = (None, [])
        if report.when == "teardown":
            if item.nodeid not in self.rigged:
                self.done[item.nodeid] = "ended"
            self._save()
        return report

    def pytest_terminal_summary(self, terminalreporter):
        tr = terminalreporter
        if self.left_out:
            tr.write_line(f"rfoundry-hil: --resume left out {self.left_out} test(s) that ended in the run being "
                          "resumed")
        if self.stopped:
            tr.write_sep("=", "rfoundry-hil: run stopped", red=True)
            tr.write_line(f"at {self.stopped[0]}: {self.stopped[1]}")
            tr.write_line("Fix it, then run the same command with --resume: the tests that ended are left out.")
