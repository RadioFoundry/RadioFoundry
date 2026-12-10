// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The K22F watchdog, WDOG (hal_watchdog.h, CONFIG_WATCHDOG; docs/spec/watchdog.md 2). It counts the 1 kHz LPO, which
// runs in every mode, so the timeout is in ms whatever the core clock does (the clock plans switch it at run time).
// startup.c turns it off with ALLOWUPDATE set, which keeps its control registers writable: each change here is the
// two unlock keys, then the writes, inside the unlock window (interrupts off). It counts in RUN and WAIT (the idle
// task's WFI), not in STOP, and not while a debugger halts the core. A refresh is two keys within 20 bus clocks.
#include "config.h"

#if CONFIG_WATCHDOG
#include "platform.h"
#include "hal_watchdog.h"

#define WDOG_TMROUTL		K22F_REG16(WDOG_BASE + 0x12)
#define WDOG_RSTCNT		K22F_REG16(WDOG_BASE + 0x14)
#define WDOG_PRESC		K22F_REG16(WDOG_BASE + 0x16)
#define REFRESH_KEY1		0xA602u
#define REFRESH_KEY2		0xB480u
// 4 s of LPO counts: the LPO is 1 kHz within a few percent, so between about 3.7 and 4.4 s. The hang check keeps its
// record at three quarters of it (core/app/watchdog.c)
#define TIMEOUT_MS		4000u
#define CTRL_COMMON		(WDOG_STCTRLH_RESERVED | WDOG_STCTRLH_ALLOWUPDATE | WDOG_STCTRLH_WAITEN)

static volatile bool running;

static void unlock(void)
{
	WDOG_UNLOCK = WDOG_UNLOCK_KEY1;
	WDOG_UNLOCK = WDOG_UNLOCK_KEY2;
	__NOP();	// a bus clock or two before the registers open
	__NOP();
}

void hal_watchdog_start(void)
{
	uint32_t s = k22f_irq_save();
	unlock();
	WDOG_TOVALH = 0;
	WDOG_TOVALL = (uint16_t)TIMEOUT_MS;
	WDOG_PRESC = 0;			// the LPO undivided (the reset value divides by 5)
	WDOG_STCTRLH = CTRL_COMMON | WDOG_STCTRLH_WDOGEN;	// CLKSRC clear: the LPO
	running = true;
	k22f_irq_restore(s);
}

void hal_watchdog_feed(void)
{
	if (!running) {
		return;
	}
	uint32_t s = k22f_irq_save();
	WDOG_REFRESH = REFRESH_KEY1;
	WDOG_REFRESH = REFRESH_KEY2;
	k22f_irq_restore(s);
}

bool hal_watchdog_stop(void)
{
	uint32_t s = k22f_irq_save();
	unlock();
	WDOG_STCTRLH = CTRL_COMMON | WDOG_STCTRLH_STOPEN | WDOG_STCTRLH_CLKSRC;	// as startup.c leaves it
	running = false;
	k22f_irq_restore(s);
	return true;
}

uint32_t hal_watchdog_timeout_ms(void)
{
	return running ? TIMEOUT_MS : 0;
}

uint8_t hal_watchdog_regs(uint32_t *out)
{
	out[0] = WDOG_STCTRLH;
	out[1] = ((uint32_t)WDOG_TOVALH << 16) | WDOG_TOVALL;
	out[2] = WDOG_PRESC;
	out[3] = WDOG_TMROUTL;
	out[4] = WDOG_RSTCNT;		// watchdog resets since power-on
	return 5;
}

bool hal_watchdog_test_load(const uint32_t arg[3])
{
	(void)arg;
	return false;	// the LPO's rate is known; nothing to measure
}

#endif	// CONFIG_WATCHDOG
