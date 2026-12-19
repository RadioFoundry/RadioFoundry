// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// hal_system_t.reboot on a Cortex-M radio: a system reset, after the transmitter is off and the restart cause marked.
// HAL_REBOOT_LOADER only with a first stage (CONFIG_FOTA) and the kept restart word it reads (boot/stage.c)
#ifndef REBOOT_CM_H
#define REBOOT_CM_H

#include <stdbool.h>
#include <stdint.h>
#include "config.h"
#include "board.h"
#include "hal_system.h"
#if CONFIG_CRASH_LOG
#include "hal_crash.h"
#endif

static inline bool cortexm_reboot(uint8_t mode)
{
	if (mode == HAL_REBOOT_LOADER) {
#if defined(BOOT_LOADER_KEPT) && CONFIG_CRASH_LOG
		hal_crash_boot()->soft = CRASH_BOOT_SOFT_TAG | CRASH_WHY_LOADER;
#else
		return false;
#endif
	} else if (mode != HAL_REBOOT_NORMAL) {
		return false;
	}
#if CONFIG_CRASH_LOG
	hal_crash_soft_mark();	// keeps a tagged cause (the loader's)
#endif
	__disable_irq();
	board_rf_safe();
	NVIC_SystemReset();
	return false;
}

#endif
