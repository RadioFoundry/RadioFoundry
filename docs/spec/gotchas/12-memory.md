<!-- SPDX-License-Identifier: MIT -->

# Gotchas 12: Memory and RAM limits

Part of [the gotchas](../gotchas.md): how entries are written, the status words and the other sections.

**12.1 CCM RAM isn't zeroed at startup.** Buffers placed in the STM32 CCM must be initialized explicitly. A linker script
may not map CCM at all: placing data in an unmapped .ccmram section is silently wrong. RadioFoundry's start-up
(`platform/stm32f4/ccm.c`) copies `.ccmdata` and zeroes `.ccmbss` before `main`; `.ccmram` keeps whatever was there. An
initialized section must also be in the Makefile's `BIN_SECTIONS`: without it the image ends before the section's flash
copy, the start-up copies erased flash, and every table reads 0xFF (a decoder benchmark then looks faster while its
decodes fail).

**12.2 Zero-initialized buffers in .data waste flash.** 25 MK22 buffers in a .data section stored 39.5 KB of zeros in
flash; putting them in a .bss section of the same RAM bank saved 34.5 KB.

**12.5 Task stacks overflow without a sign.** A 768-byte buffer in `codeplug_contact_find` overflowed a
start task at boot: the radio core's set-up runs there (`radio_sm_init` > `tune` > `dmr_configure` > `find_name`),
and a DMR VFO whose talk target is a contact reaches the search. The radio hung before the debug link came up. The
host tests run on large pthread stacks and FreeRTOS' overflow hook only spins. Rule: no large buffers on a task's
stack (static, under the lock that already serializes the caller); `make stack-check` runs in ci.sh and fails a task
whose deepest chain doesn't fit ([stack-check.md](../../dev/stack-check.md)).
