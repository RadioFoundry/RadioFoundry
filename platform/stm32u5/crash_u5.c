// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The crash log on the STM32U5 (hal_crash.h, docs/spec/crash-log.md 2.4): the reset flags. The rest is the shared
// Cortex-M file (platform/cortexm/crash_cm.c), whose task snapshot reads the M33 port's saved context
#include "config.h"

#if CONFIG_CRASH_LOG
#include "platform.h"
#include "crash/crash.h"

// RCC_CSR (RM0456, "Reset and clock control"): every reset drives the NRST pin, so PINRSTF alone is the pin. A
// power-on and a brown-out both set BORRSTF. The low-power and option byte resets are never set up here and count as
// none. The radio's bootloader runs first and is not known to clear or add to them (unverified)
uint8_t hal_crash_reset_flags(uint32_t *raw)
{
	const uint32_t f = RCC->CSR;
	*raw = f;
	RCC->CSR = f | RCC_CSR_RMVF;
	if (f & (RCC_CSR_IWDGRSTF | RCC_CSR_WWDGRSTF))
		return CRASH_RESET_WATCHDOG;
	if (f & RCC_CSR_SFTRSTF)
		return CRASH_RESET_SOFTWARE;
	if (f & RCC_CSR_BORRSTF)
		return CRASH_RESET_POWER;
	if (f & RCC_CSR_PINRSTF)
		return CRASH_RESET_PIN;
	return CRASH_RESET_UNKNOWN;
}

#endif
