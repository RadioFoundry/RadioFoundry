// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The K22F watchdog, WDOG (hal_watchdog.h, docs/spec/watchdog.md 2; reference manual chapter 23). It counts the
// 1 kHz LPO, which no clock switch touches. startup.c turns it off right after reset, main() starts it again.
// ALLOWUPDATE stays set, so hal_watchdog_stop() can turn it off before the flash stub, which doesn't feed it.
#include "platform.h"
#include "hal_watchdog.h"

#define LPO_HZ		1000u
#define TIMEOUT_MS	5000u
#define TICKS		(LPO_HZ * TIMEOUT_MS / 1000u)
// Runs in wait mode, stops in stop mode and while a debugger halts the core (DBGEN clear), clocked by the LPO
#define CTRL_OFF	(WDOG_STCTRLH_RESERVED | WDOG_STCTRLH_WAITEN | WDOG_STCTRLH_ALLOWUPDATE)

static bool running;

// The configuration registers open for 256 bus cycles after the two keys, and take a value once per unlock
static void configure(bool on)
{
	uint32_t s = k22f_irq_save();
	WDOG_UNLOCK = WDOG_UNLOCK_KEY1;
	WDOG_UNLOCK = WDOG_UNLOCK_KEY2;
	__NOP();	// one bus cycle before the first access
	__NOP();
	WDOG_TOVALH = (uint16_t)(TICKS >> 16);
	WDOG_TOVALL = (uint16_t)TICKS;
	WDOG_PRESC = 0;		// the LPO undivided
	WDOG_STCTRLH = on ? CTRL_OFF | WDOG_STCTRLH_WDOGEN : CTRL_OFF;
	running = on;
	k22f_irq_restore(s);
}

void hal_watchdog_start(void)
{
	configure(true);
}

void hal_watchdog_feed(void)
{
	if (!running) {
		return;
	}
	uint32_t s = k22f_irq_save();	// the second key within 20 bus cycles of the first
	WDOG_REFRESH = WDOG_REFRESH_KEY1;
	WDOG_REFRESH = WDOG_REFRESH_KEY2;
	k22f_irq_restore(s);
}

bool hal_watchdog_stop(void)
{
	if (running) {
		configure(false);
	}
	return true;
}

uint32_t hal_watchdog_timeout_ms(void)
{
	return running ? TIMEOUT_MS : 0;
}

uint8_t hal_watchdog_regs(uint32_t *out)
{
	out[0] = WDOG_STCTRLH;
	out[1] = (uint32_t)WDOG_TOVALH << 16 | WDOG_TOVALL;
	out[2] = (uint32_t)WDOG_TMROUTH << 16 | WDOG_TMROUTL;
	out[3] = WDOG_PRESC;
	return 4;
}

bool hal_watchdog_test_load(const uint32_t arg[3])
{
	(void)arg;
	return false;	// the LPO's rate is known; nothing to measure
}
