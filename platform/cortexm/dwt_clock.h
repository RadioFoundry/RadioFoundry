// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DWT cycle counter the clocks run on (platform/*/time.c). A debugger that clears TRCENA or CYCCNTENA stops it,
// which would freeze hal_millis and spin every wait on it forever. A stopped counter reads the same value twice; a
// running one never does between two clock reads (a read at exactly one wrap later only restarts a running counter,
// which is harmless). So the equal read is the one test, and a running clock pays a compare, not two register reads.
// Include after the platform's CMSIS header.
#ifndef CORTEXM_DWT_CLOCK_H
#define CORTEXM_DWT_CLOCK_H

#include <stdint.h>

// The counter now, restarted if it stopped; prev is what an earlier read returned
static inline __attribute__((always_inline)) uint32_t dwt_cycles(uint32_t prev)
{
	uint32_t now = DWT->CYCCNT;
	if (now == prev) {
		CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
		DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
	}
	return now;
}

// Core cycles per nanosecond in Q8, rounded up, kept with SystemCoreClock by dwt_clock_hz: a strobe delay then costs a
// multiply and a shift, not two divides that took as long as the 250 ns it waited (the platform's clock.c defines it)
extern uint32_t dwt_ns_q8;

// Every change of the core clock goes through here, so a delay never waits by a stale clock
static inline void dwt_clock_hz(uint32_t hz)
{
	SystemCoreClock = hz;
	dwt_ns_q8 = (hz + 3906249u) / 3906250u;	// hz * 256 / 1e9, rounded up
}

// At least ns nanoseconds (up to about 50 ms), rounded up to whole cycles: for bus strobes shorter than hal_delay_us
// resolves. The count starts before the conversion, so the call's own cost is part of the wait, not added to it
static inline __attribute__((always_inline)) void dwt_delay_ns(uint32_t ns)
{
	uint32_t start = DWT->CYCCNT;
	uint32_t cycles = (ns * dwt_ns_q8 + 255u) >> 8;

	for (uint32_t now = start; (uint32_t)((now = dwt_cycles(now)) - start) < cycles;) {
	}
}

#endif
