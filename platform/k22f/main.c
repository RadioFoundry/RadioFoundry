// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// K22F entry (from startup.c): time base, the board's early init (pins, clocks), then the core under FreeRTOS
#include "platform.h"
#include "board.h"
#include "config.h"
#include "FreeRTOS.h"
#include "task.h"
#if CONFIG_WATCHDOG
#include "hal_watchdog.h"
#endif

void app_start(void);	// core/app: creates the tasks

int main(void)
{
	board_rf_safe();		// transmitter off before anything that could hang (docs/spec/crash-log.md 8)
	NVIC_SetPriorityGrouping(0);	// all 4 bits preemption (FreeRTOS needs this)
	k22f_time_init();
#if CONFIG_WATCHDOG
#if defined(K22F_BOOT_GUARD)
	// Bench build: after a watchdog, lockup or software reset this start runs without the watchdog, so a reset loop
	// ends after one round and the debug link can read why
	if ((k22f_reset_cause() & ((1u << 5) | (1u << 9) | (1u << 10))) == 0)
#endif
	hal_watchdog_start();		// the LPO's clock: unaffected by the clock switch below
#endif
	board_early_init();		// the clock switch keeps the time base going (time.c)
#if CONFIG_WATCHDOG
	hal_watchdog_feed();
#endif
	app_start();
#if CONFIG_WATCHDOG
	hal_watchdog_feed();		// the start-up task's first work runs before the idle task does
#endif
	vTaskStartScheduler();
	for (;;) {
	}
}

// Without the crash log a crash stops the radio here (with it: crash_k22f.c and core/crash)
#if !CONFIG_CRASH_LOG
void vApplicationStackOverflowHook(TaskHandle_t task, char *name)
{
	(void)task;
	(void)name;
	__disable_irq();
	board_rf_safe();
	for (;;) {
	}
}

void vApplicationMallocFailedHook(void)
{
	__disable_irq();
	board_rf_safe();
	for (;;) {
	}
}
#endif
