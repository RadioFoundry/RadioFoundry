// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The crash log on the K22F (hal_crash.h, docs/spec/crash-log.md 2.4): the store and the reset flags. The rest is the
// shared Cortex-M file (platform/cortexm/crash_cm.c). The K22F has no backup RAM, so the record lives in a RAM section
// that start-up doesn't clear (.crash_noinit, common.ld): a system reset keeps SRAM, but the radio's bootloader runs in
// between and might use that RAM (unverified). The record's CRC tells: an overwritten record is ignored at the next
// start, never shown wrong.
#include "config.h"

#if CONFIG_CRASH_LOG
#include "platform.h"
#include "crash/crash.h"

static crash_record_t record __attribute__((section(".crash_noinit"), used));
static crash_boot_t boot_words __attribute__((section(".crash_noinit"), used));	// the restart cause's words

crash_record_t *hal_crash_store(void)
{
	return &record;
}

crash_boot_t *hal_crash_boot(void)
{
	return &boot_words;
}

bool hal_crash_ram_addr(uint32_t a)
{
	return a >= K22F_SRAM_L && a < K22F_SRAM_END;
}

// RCM_SRS0 / SRS1 (reference manual chapter 17): the sources of the last reset, kept until the next one, so nothing
// to clear. A power-on also sets the low voltage flag, so power before brown-out. The bootloader runs first and is
// not known to add to them
uint8_t hal_crash_reset_flags(uint32_t *raw)
{
	const uint32_t srs0 = RCM_SRS0, srs1 = RCM_SRS1;
	*raw = srs0 | (srs1 << 8);
	if (srs0 & 0x20u)		// WDOG
		return CRASH_RESET_WATCHDOG;
	if (srs1 & 0x04u)		// SW (SYSRESETREQ)
		return CRASH_RESET_SOFTWARE;
	if (srs0 & 0x80u)		// POR
		return CRASH_RESET_POWER;
	if (srs0 & 0x02u)		// LVD
		return CRASH_RESET_BROWNOUT;
	if (srs0 & 0x40u)		// PIN
		return CRASH_RESET_PIN;
	return CRASH_RESET_UNKNOWN;
}

#endif
