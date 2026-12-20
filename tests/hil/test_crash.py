# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""The crash log (docs/spec/crash-log.md): the view section, and on purpose crashes that must leave a record the next
start shows. The crash tests restart the radio: opt-in with --allow-reboot (marker reboot)."""
import struct
import time

import pytest

from rfoundry_hil import DebugLinkError, as_int, skip
from rfoundry_debug import CRASH, CRASH_OP_TEST, CRASH_TESTS, LINK_HOLD

CRASH_KIND_FAULT, CRASH_KIND_HEAP, CRASH_KIND_ASSERT = 1, 3, 4
CRASH_KIND_HANG, CRASH_KIND_STALL, CRASH_KIND_LINK = 5, 6, 7
STALL_MS = 60000        # WATCHDOG_STALL_MS (core/app/watchdog.h)
CLOCK_SLACK_MS = 500    # the view's round trips and the radio's clock against the host's


def _need(radio):
    if "CRASH_LOG" not in radio.features():
        skip("not_built", "built without CONFIG_CRASH_LOG")




def _restarted(up_before, t_before, up_after):
    """The uptime grew by less than the time that passed. A plain up_after < up_before fails when the test before
    this one also restarted the radio, and the two uptimes are both a few seconds."""
    return up_after < up_before + (time.monotonic() - t_before) * 1000 - CLOCK_SLACK_MS


def _crash(radio, kind, wait_s=30.0):
    """Crash on purpose, wait for the restart (up to wait_s), return the crash view."""
    radio.link.crash_clear()
    assert radio.view(["crash"]).get("crash.valid") == "0"
    up_before = as_int(radio.view(["link"])["uptime_ms"])
    t_before = time.monotonic()
    radio.link.crash_test(kind)
    radio.link.close()
    time.sleep(2.0)
    radio.reconnect(wait_s, "the crash")
    up_after = as_int(radio.view(["link"])["uptime_ms"])
    assert _restarted(up_before, t_before, up_after), f"the radio didn't restart (uptime {up_before} ms, then {up_after})"
    return radio.view(["crash"])


@pytest.mark.feature("crash_log")
def test_crash_view(radio):
    _need(radio)
    v = radio.view(["crash"])
    assert v.get("crash.built") == "1", v
    assert v.get("crash.valid") in ("0", "1"), v


@pytest.mark.feature("crash_log")
def test_crash_test_refused_without_token(radio):
    _need(radio)
    with pytest.raises(DebugLinkError) as e:
        radio.link.request(CRASH, bytes([CRASH_OP_TEST, CRASH_TESTS["trap"], 0, 0, 0, 0]))
    assert e.value.status == 7     # refused: no crash without the token


@pytest.mark.feature("crash_log")
@pytest.mark.reboot
def test_link_watch_restarts(radio):
    """A client that armed the link watch and went silent: the radio restarts by itself and says why."""
    _need(radio)
    L = radio.link
    L.crash_clear()
    up_before = as_int(radio.view(["link"])["uptime_ms"])
    t_before = time.monotonic()
    try:
        L.request(LINK_HOLD, bytes([1]) + struct.pack("<H", 5))
    except DebugLinkError as e:
        skip("not_built", f"no link watch: {e}")
    L._held = False                     # close without letting go: the client is gone
    L.close()
    time.sleep(12.0)
    radio.reconnect(30.0, "the link watch")
    assert _restarted(up_before, t_before, as_int(radio.view(["link"])["uptime_ms"])), "the radio didn't restart"
    v = radio.view(["crash"])
    assert v.get("crash.valid") == "1", v
    assert as_int(v["crash.kind"]) == CRASH_KIND_LINK, v
    cause = as_int(v["crash.cause"])
    assert (cause >> 16) & 0xFF >= 4, v  # nothing had come in for the 5 s limit (the mode in bits 24-31 is whatever
                                         # the test before left: an answered CPS session stays for its 10 s)
    radio.link.crash_clear()


@pytest.mark.feature("crash_log")
@pytest.mark.reboot
def test_crash_fault_kept(radio):
    """A trap instruction: a CPU exception, kept with the registers, and the radio restarts."""
    _need(radio)
    v = _crash(radio, "trap")
    assert v.get("crash.valid") == "1", "no record after the restart: the store didn't survive it " + str(v)
    assert as_int(v["crash.kind"]) == CRASH_KIND_FAULT, v
    assert as_int(v["crash.count"]) == 1, v
    assert as_int(v["crash.pc"], 0) != 0, v
    assert v.get("crash.task") == "host", v       # the debug link runs in the host link task
    assert as_int(v["crash.flags"]) & 0x04, v     # a task's stack is in RAM: its words were copied
    assert len(v.get("crash.stack", "").split(",")) == 16, v
    git = radio.version(fresh=True).get("git", "")
    if git[:8] and all(c in "0123456789abcdef" for c in git[:8]):
        assert v["crash.build"] == git[:8], (v, git)
    radio.link.crash_clear()


@pytest.mark.feature("crash_log")
@pytest.mark.reboot
def test_crash_stack_guard(radio):
    """A write into the running task's stack guard (docs/dev/stack-check.md, Stack guard): a Cortex-M radio faults with
    a data access violation at that address; a radio without the guard records the assertion that follows."""
    _need(radio)
    v = _crash(radio, "stack")
    assert v.get("crash.valid") == "1", v
    assert v.get("crash.task") == "host", v
    if as_int(v["crash.arch"]) == 1:                 # Cortex-M: the MPU guard
        cfsr = int(v["crash.status"].split(",")[0], 16)
        assert as_int(v["crash.kind"]) == CRASH_KIND_FAULT, v
        assert cfsr & 0x82 == 0x82, v                  # DACCVIOL with MMFAR valid
    else:
        assert as_int(v["crash.kind"]) == CRASH_KIND_ASSERT, v
    radio.link.crash_clear()


@pytest.mark.feature("crash_log")
@pytest.mark.reboot
def test_crash_assert_kept(radio):
    _need(radio)
    v = _crash(radio, "assert")
    assert v.get("crash.valid") == "1", v
    assert as_int(v["crash.kind"]) == CRASH_KIND_ASSERT, v
    assert as_int(v["crash.cause"]) > 0, v         # the line
    radio.link.crash_clear()
    assert radio.view(["crash"]).get("crash.valid") == "0"


@pytest.mark.feature("crash_log")
@pytest.mark.reboot
def test_crash_hang_kept(radio):
    """The hang check (crash-log.md 1.1): the host link's task spins with interrupts on, and the tick keeps a hang
    record of it before the watchdog would reset the radio."""
    _need(radio)
    wd = radio.view(["watchdog"])
    if wd.get("watchdog.built") != "1":
        skip("not_built", "built without CONFIG_WATCHDOG: nothing would end the hang")
    timeout = as_int(wd["watchdog.timeout_ms"])
    tasks_built = radio.view(["tasks"]).get("tasks.built") != "0"
    v = _crash(radio, "hang")
    assert v.get("crash.valid") == "1", "no hang record: the watchdog reset the radio first " + str(v)
    assert as_int(v["crash.kind"]) == CRASH_KIND_HANG, v
    ms = as_int(v["crash.cause"])
    assert timeout * 3 // 4 <= ms < timeout, (ms, timeout)   # three quarters of the timeout, before the reset
    assert v.get("crash.task") == "host", v       # the spinning task, not the tick's
    assert as_int(v["crash.pc"], 0) != 0, v
    # The other tasks (crash-log.md 1.2): not host (running) nor IDLE, each with a saved context that could be read.
    # The UI and radio tasks wait for work, so at least one entry is a kernel wait
    if tasks_built:
        n = as_int(v["crash.tasks"])
        others = dict(v[f"crash.t{k}"].rsplit(",", 1) for k in range(n))
        # The record has room for a few (crash-log.md 1.2): a radio with more tasks lists the first and says so
        more = as_int(v.get("crash.tasks_more"), 0) != 0
        assert n >= 2 and all(t in others or more for t in ("ui", "radi")), v
        assert "host" not in others and "IDLE" not in others, v
        where = [int(w, 16) for w in others.values()]
        assert all(where) and any(w & 1 for w in where), others
    radio.link.crash_clear()


@pytest.mark.feature("crash_log")
@pytest.mark.reboot
def test_crash_stall_kept(radio):
    """The stall check (crash-log.md 1.1.1): the host link's task waits for good while the idle task still feeds; a
    minute later the tick keeps a stall record and restarts the radio, so the link comes back with no power cycle."""
    _need(radio)
    wd = radio.view(["watchdog"])
    if wd.get("watchdog.built") != "1":
        skip("not_built", "built without CONFIG_WATCHDOG: nothing would end the wait")
    tasks_built = radio.view(["tasks"]).get("tasks.built") != "0"
    v = _crash(radio, "stall", wait_s=STALL_MS / 1000 + 45)
    assert v.get("crash.valid") == "1", "no stall record " + str(v)
    assert as_int(v["crash.kind"]) == CRASH_KIND_STALL, v
    assert STALL_MS <= as_int(v["crash.cause"]) < STALL_MS + 2000, v
    # The host task waited, so it wasn't the one the tick interrupted: the snapshot has it, at a kernel wait
    if tasks_built:
        n = as_int(v["crash.tasks"])
        others = dict(v[f"crash.t{k}"].rsplit(",", 1) for k in range(n))
        # The snapshot keeps the first tasks in creation order: on a radio with more, the host task may be past its end
        if "host" in others or as_int(v.get("crash.tasks_more"), 0) == 0:   # a count: the tasks past the end
            assert "host" in others and int(others["host"], 16) != 0, v
    radio.link.crash_clear()
