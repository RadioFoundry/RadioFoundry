# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Every task keeps some stack free: the debug link's tasks view section (docs/spec/debuglink.md 3.7).

The firmware reports each FreeRTOS task's least free stack since it started (the kernel's high water mark). After
the radio has done a little work (every view section read, a screenshot), every task must still have at least
MIN_FREE bytes free (64; `RFOUNDRY_HIL_STACK_MIN_FREE` overrides it) and none may be missing from the table
(`tasks.untracked=0`). Once anything came from the RTOS heap, its least free since start must be at least
HEAP_MIN_FREE (0; `RFOUNDRY_HIL_HEAP_MIN_FREE`); on most platforms it reports 0 free and 0 least until then. The
crash log's last record must not be this build's out-of-heap one (`rfoundry_debug.py crash clear` removes it). The
idle, timer, start, radio, input, UI and host tasks must be there. Radio only, nothing transmitted; skipped on
firmware without the section or built with `CONFIG_TASK_STACKS=n`. A task near the limit here but passing
`make stack-check` points at the check's table (docs/dev/stack-check.md); a task failing both needs a larger stack.
"""
import os

import pytest

from rfoundry_hil import as_int, skip
from test_crash import CRASH_KIND_HEAP

MIN_FREE = int(os.environ.get("RFOUNDRY_HIL_STACK_MIN_FREE", "64"))
# The RTOS heap holds only the buffers features take while they run (core/app/rtos_heap.h), sized for all of them at
# once: a least of 0 is allowed, since heap_4 gives a block a remainder too small for one of its own. check_heap looks
# for the crash record of an allocation that failed. A bench may ask for a margin
HEAP_MIN_FREE = int(os.environ.get("RFOUNDRY_HIL_HEAP_MIN_FREE", "0"))
# Created on every radio: the kernel's idle task, the core's five (the board's audio, dmr, usb, gps vary, and the
# kernel's timer task, Tmr_Svc, runs only on a platform with software timers: configUSE_TIMERS)
EXPECTED = ("IDLE", "start", "radio", "input", "ui", "host")


def tasks_section(radio):
    """The tasks section's keys, found by name (its number differs between builds), or None without it."""
    i = 0
    while i != 0xFF and i < 64:
        _, nxt, kv = radio.link.view_section(i)
        if kv.get("section") == "tasks":
            return kv
        i = nxt
    return None


def check_heap(radio, kv):
    """HEAP_MIN_FREE bytes of the RTOS heap kept, and the crash log's last record, if this build wrote it, isn't an
    out-of-heap one (a failed allocation restarts the radio). Both keys 0: nothing allocated yet, on most platforms."""
    free, least = as_int(kv["tasks.heap_free"]), as_int(kv["tasks.heap_min_free"])
    print("heap free (bytes):", free, "least", least)
    assert least <= free, kv
    crash = radio.view(["crash"])
    if crash.get("crash.valid") == "1" and as_int(crash["crash.kind"]) == CRASH_KIND_HEAP:
        # 00000000: a build that didn't know its commit
        assert crash["crash.build"] not in (radio.version(fresh=True).get("git", "")[:8], "00000000"), \
            f"an allocation failed ('rfoundry_debug.py crash clear' removes the record): {crash}"
    if free == 0 and least == 0:
        print("RTOS heap: nothing allocated since start")
        return
    assert least >= HEAP_MIN_FREE, f"RTOS heap down to {least} bytes free (want {HEAP_MIN_FREE})"


@pytest.mark.feature("task_stacks")
def test_every_task_has_stack_left(radio):
    radio.view()    # every section: the host task's deepest replies
    radio.screenshot()
    kv = tasks_section(radio)
    if kv is None:
        skip("not_built", "firmware without the tasks view section")
    if kv.get("tasks.built") == "0":
        skip("not_built", "firmware built with CONFIG_TASK_STACKS=n")
    free = {k[len("tasks.free."):]: as_int(v) for k, v in kv.items() if k.startswith("tasks.free.")}
    print("least free stack (bytes):", ", ".join(f"{n} {b}" for n, b in sorted(free.items(), key=lambda x: x[1])))
    assert as_int(kv["tasks.count"]) == len(free), kv
    assert as_int(kv["tasks.untracked"]) == 0, "tasks created past the firmware's table"
    missing = [n for n in EXPECTED if n not in free]
    assert not missing, f"tasks missing: {missing} (have {sorted(free)})"
    low = {n: b for n, b in free.items() if b < MIN_FREE}
    assert not low, f"tasks with under {MIN_FREE} bytes of stack left: {low}"
    least = min(free, key=free.get)
    assert as_int(kv["tasks.min_free"]) == free[least] and kv["tasks.min_task"] in free, kv
    if "tasks.heap_min_free" in kv:     # firmware from before the heap keys has none
        check_heap(radio, kv)


# The interrupt handlers' own stack, where the platform has one (tasks.irq_free): make stack-check computes the worst
# chain, this is what the radio saw. A canary at its end restarts the radio with a stack overflow crash ("irq")
IRQ_MIN_FREE = int(os.environ.get("RFOUNDRY_HIL_IRQ_STACK_MIN_FREE", "256"))


@pytest.mark.feature("task_stacks")
def test_interrupt_stack_has_room(radio):
    radio.view()
    kv = tasks_section(radio)
    if kv is None or kv.get("tasks.built") == "0":
        skip("not_built", "firmware without the tasks view section")
    if "tasks.irq_free" not in kv:
        skip("not_built", "no interrupt stack of its own, or firmware from before tasks.irq_free")
    free = as_int(kv["tasks.irq_free"])
    print("interrupt stack: %d bytes never used" % free)
    assert free >= IRQ_MIN_FREE, f"interrupt stack down to {free} bytes free (want {IRQ_MIN_FREE})"
