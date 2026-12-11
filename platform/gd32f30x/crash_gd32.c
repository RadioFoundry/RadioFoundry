// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The crash log on the GD32F30x (hal_crash.h, docs/spec/crash-log.md 2.4): the reset flags. The rest is the shared
// Cortex-M file (platform/cortexm/crash_cm.c)
#include "config.h"

#if CONFIG_CRASH_LOG
#include "platform.h"
#include "crash/crash.h"

#if CONFIG_STUB_ENTRY
#include "../../stub/gd32f30x/gd32stub_header.h"
_Static_assert(GD32STUB_SOFT_MARK == CRASH_BOOT_SOFT, "the stub's RESET mark (gd32stub_header.h)");
#endif

// RCU_RSTSCK (GD32F30x user manual, RCU). As on the STM32 parts, every reset drives the NRST pin, so EPRSTF alone is
// the pin. There is no brown-out flag: a power-down reset sets PORRSTF like a power-on. LPRSTF (a reset on entering
// standby or deep-sleep, by option byte) is never set up here and counts as none. The vendor bootloader runs first
// and is not known to clear or add to them (unverified)
uint8_t hal_crash_reset_flags(uint32_t *raw)
{
	const uint32_t f = RCU_RSTSCK;
	*raw = f;
	RCU_RSTSCK = f | RCU_RSTSCK_RSTFC;
	if (f & (RCU_RSTSCK_FWDGTRSTF | RCU_RSTSCK_WWDGTRSTF))
		return CRASH_RESET_WATCHDOG;
	if (f & RCU_RSTSCK_SWRSTF)
		return CRASH_RESET_SOFTWARE;
	if (f & RCU_RSTSCK_PORRSTF)
		return CRASH_RESET_POWER;
	if (f & RCU_RSTSCK_EPRSTF)
		return CRASH_RESET_PIN;
	return CRASH_RESET_UNKNOWN;
}

#endif
