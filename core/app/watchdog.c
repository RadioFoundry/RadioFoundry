// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The idle task's watchdog feed (watchdog.h, docs/spec/watchdog.md): configUSE_IDLE_HOOK is on in every platform's
// FreeRTOSConfig.h for it.
#include "config.h"
#include <stdatomic.h>
#include "app/watchdog.h"
#include "hal_time.h"
#include "hal_watchdog.h"
#if CONFIG_CRASH_LOG
#include "crash/crash.h"
#endif

static watchdog_state_t st;
static uint32_t (*link_cause)(uint32_t now_ms);

void watchdog_idle(uint32_t now_ms)
{
	if (st.seen) {
		uint32_t gap = now_ms - st.last_idle_ms;
		if (gap > st.max_gap_ms) {
			st.max_gap_ms = gap;
		}
	}
	st.seen = true;
	st.last_idle_ms = now_ms;
	if (st.starving) {
		return;
	}
	hal_watchdog_feed();
	st.last_fed_ms = now_ms;
	st.feeds++;
}

void watchdog_kick(uint32_t now_ms)
{
	if (st.starving) {
		return;
	}
	hal_watchdog_feed();
	st.last_fed_ms = now_ms;
}

uint32_t watchdog_rest_ms(uint32_t now_ms)
{
	if (!st.seen) {
		return 0;
	}
	uint32_t out = now_ms - st.last_idle_ms;
	if (out < WATCHDOG_REST_FROM_MS) {
		return 0;
	}
	uint32_t rest = out / 50u;
	return rest > WATCHDOG_REST_MAX_MS ? WATCHDOG_REST_MAX_MS : rest;
}

uint32_t watchdog_idle_out_ms(void)
{
	return st.seen ? hal_millis() - st.last_idle_ms : 0u;
}

bool watchdog_hung(uint32_t now_ms, uint32_t timeout_ms)
{
	if (!st.seen || st.starving || timeout_ms == 0) {
		return false;
	}
	return now_ms - st.last_fed_ms >= timeout_ms - timeout_ms / 4u;
}

void watchdog_task_pass(uint32_t now_ms)
{
	st.last_pass_ms = now_ms;
	st.passed = true;
}

bool watchdog_stalled(uint32_t now_ms)
{
	return st.passed && !st.starving && now_ms - st.last_pass_ms >= WATCHDOG_STALL_MS;
}

void watchdog_link_watch(uint32_t now_ms, uint32_t limit_ms, uint32_t (*cause)(uint32_t now_ms))
{
	link_cause = cause;
	st.link_last_ms = now_ms;
	atomic_signal_fence(memory_order_seq_cst);	// the tick interrupt reads the limit first: it goes last
	st.link_limit_ms = limit_ms;
}

void watchdog_link_busy(bool busy, uint32_t now_ms)
{
	st.link_last_ms = now_ms;
	st.link_busy = busy;
}

bool watchdog_link_lost(uint32_t now_ms)
{
	return (st.link_limit_ms != 0) && !st.starving && !st.link_busy && ((now_ms - st.link_last_ms) >= st.link_limit_ms);
}

#if CONFIG_CRASH_LOG
void watchdog_tick(void)
{
	uint32_t now = hal_millis();
	crash_alive(now);	// the uptime the next start reports (crash-log.md 1.3)
	if (watchdog_hung(now, hal_watchdog_timeout_ms())) {
		hal_crash_hang(CRASH_KIND_HANG, now - st.last_fed_ms);
	}
	if (watchdog_stalled(now) && hal_watchdog_timeout_ms() != 0) {	// as the hang check: not with the watchdog stopped
		hal_crash_hang(CRASH_KIND_STALL, now - st.last_pass_ms);
	}
	if (watchdog_link_lost(now)) {
		hal_crash_hang(CRASH_KIND_LINK, (link_cause != NULL) ? link_cause(now) : 0u);
	}
}
#endif

void watchdog_starve(uint32_t now_ms)
{
	if (!st.starving) {
		hal_watchdog_feed();	// the full timeout from here
		st.starve_ms = now_ms;
	}
	st.starving = true;
}

void watchdog_clear_gap(void)
{
	st.max_gap_ms = 0;
}

const watchdog_state_t *watchdog_state(void)
{
	return &st;
}

// Platforms without a wait spin in the idle loop
__attribute__((weak)) void hal_idle_wait(void)
{
}

// FreeRTOS calls it on every pass of the idle loop (configUSE_IDLE_HOOK). It must never block: the wait ends at the
// next interrupt, the tick at the latest
void vApplicationIdleHook(void);
void vApplicationIdleHook(void)
{
	watchdog_idle(hal_millis());
	hal_idle_wait();
}
