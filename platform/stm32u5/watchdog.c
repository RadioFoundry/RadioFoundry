// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The STM32U5 independent watchdog, IWDG (hal_watchdog.h; docs/spec/watchdog.md). It runs from the
// 32 kHz LSI, which starts by itself with it, and once started nothing but a reset stops it. The keys are the
// STM32F4's (platform/stm32f4/watchdog.c)
#include "config.h"

#include "platform.h"
#include "hal_watchdog.h"

#define KEY_FEED	0xAAAAu
#define KEY_ACCESS	0x5555u		// PR and RLR writable
#define KEY_START	0xCCCCu
#define LSI_HZ		32000u
#define DIV_64		4u		// LSI / 64: 2 ms a count
#define DIV_256		6u		// LSI / 256: 8 ms a count
#define TIMEOUT_MS	5000u
#define RELOAD		(LSI_HZ / 64u * TIMEOUT_MS / 1000u)
#define SR_SPINS	100000u		// PR / RLR take a few LSI periods to reach the counter's domain

static bool running;

void hal_watchdog_start(void)
{
	DBGMCU->APB1FZR1 |= DBGMCU_APB1FZR1_DBG_IWDG_STOP;	// stopped while a debugger halts the core
	IWDG->KR = KEY_START;
	IWDG->KR = KEY_ACCESS;
	IWDG->PR = DIV_64;
	IWDG->RLR = RELOAD - 1u;
	for (uint32_t i = 0; i < SR_SPINS && IWDG->SR != 0; i++) {
	}
	IWDG->KR = KEY_FEED;
	running = true;
}

void hal_watchdog_feed(void)
{
	if (running) {
		IWDG->KR = KEY_FEED;
	}
}

bool hal_watchdog_stop(void)
{
	return false;	// runs until the next reset
}

uint32_t hal_watchdog_timeout_ms(void)
{
	return running ? TIMEOUT_MS : 0;
}

#if CONFIG_STUB_ENTRY
// Before the flash stub's entry: the longest timeout this code uses (LSI / 256, the full reload: about 33 s) and a feed.
// The stub feeds it from then on (stub/stm32u5/u5stub_main.c)
void u5_watchdog_stretch(void)
{
	if (!running) {
		return;
	}
	IWDG->KR = KEY_ACCESS;
	IWDG->PR = DIV_256;
	IWDG->RLR = 0xFFFu;
	for (uint32_t i = 0; i < SR_SPINS && IWDG->SR != 0; i++) {
	}
	IWDG->KR = KEY_FEED;
}
#endif

uint8_t hal_watchdog_regs(uint32_t *out)
{
	out[0] = IWDG->PR;
	out[1] = IWDG->RLR;
	out[2] = IWDG->SR;
	return 3;
}

bool hal_watchdog_test_load(const uint32_t arg[3])
{
	(void)arg;
	return false;
}

