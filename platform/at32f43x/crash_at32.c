// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The crash log on the AT32F43x (hal_crash.h, docs/spec/crash-log.md 2.4): the reset flags. The rest is the shared
// Cortex-M file (platform/cortexm/crash_cm.c)
#include "config.h"

#if CONFIG_CRASH_LOG
#include "platform.h"
#include "crash/crash.h"

// CRM_CTRLSTS: the STM32F4's RCC_CSR layout. As on the STM32 parts, every reset drives the NRST pin, so NRSTF alone
// is the pin. There is no brown-out flag: a power-down reset sets PORRSTF like a power-on. LPRSTF (a reset on entering
// standby or deep-sleep, by option byte) is never set up here and counts as none. The vendor bootloader runs first
// and is not known to clear or add to them (unverified)
uint8_t hal_crash_reset_flags(uint32_t *raw)
{
	const uint32_t f = CRM_CTRLSTS;
	*raw = f;
	CRM_CTRLSTS = f | CRM_CTRLSTS_RSTFC;
	if (f & (CRM_CTRLSTS_WDTRSTF | CRM_CTRLSTS_WWDTRSTF))
		return CRASH_RESET_WATCHDOG;
	if (f & CRM_CTRLSTS_SWRSTF)
		return CRASH_RESET_SOFTWARE;
	if (f & CRM_CTRLSTS_PORRSTF)
		return CRASH_RESET_POWER;
	if (f & CRM_CTRLSTS_NRSTF)
		return CRASH_RESET_PIN;
	return CRASH_RESET_UNKNOWN;
}

#endif
