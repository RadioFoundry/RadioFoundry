// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// STM32F4 clock arithmetic as pure functions, so the host tests can check what clock.c derives from a measured HSE: the
// frequency from a timer capture against the HSI, the whole-MHz value it stands for, and the PLL for 168 MHz SYSCLK and
// 48 MHz on Q (docs/spec/stm32f4-startup.md 2). No register access here.
#ifndef PLATFORM_STM32F4_CLOCK_MATH_H
#define PLATFORM_STM32F4_CLOCK_MATH_H

#include <stdbool.h>
#include <stdint.h>

// The HSE frequencies the PLL plan takes: the HSE crystal range of RM0090 / the datasheet (4 to 26 MHz)
#define STM32_HSE_MIN_MHZ	4u
#define STM32_HSE_MAX_MHZ	26u
// How far a measurement may sit from its whole MHz, in tenths of a percent: the HSI the measurement runs against is
// within 1 % at 25 C (datasheet), so 1.5 % takes a whole-MHz crystal with room to spare, and still refuses the common
// non-whole ones (12.288, 14.7456 and 24.576 MHz are 1.7 % or more from a whole MHz)
#define STM32_HSE_TOL_PERMILLE	15u

// The PLL for SYSCLK 168 MHz and 48 MHz on Q from a source of a whole number of MHz: M = the MHz (1 MHz into the VCO,
// in its 1-2 MHz input range), N = 336 (VCO 336 MHz, in its 100-432 MHz range), P = 2, Q = 7
#define STM32_PLL_N		336u
#define STM32_PLL_P		2u
#define STM32_PLL_Q		7u

typedef struct {
	uint8_t m, p, q;
	uint16_t n;
} stm32_pll_plan_t;

// The HSE frequency from a capture: ref_ticks timer counts at ref_hz (the HSI) spanned hse_cycles HSE cycles (the
// captured edges times the RTC prescaler times the capture prescaler). Rounded to the nearest Hz; 0 without counts
static inline uint32_t stm32_hse_from_capture(uint32_t ref_hz, uint32_t ref_ticks, uint32_t hse_cycles)
{
	if (ref_ticks == 0u) {
		return 0u;
	}
	uint64_t hz = ((uint64_t)ref_hz * hse_cycles + ref_ticks / 2u) / ref_ticks;
	return hz > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)hz;
}

// The whole MHz a measured frequency stands for, or 0 when it is outside 4-26 MHz or further than the tolerance from
// a whole MHz (a crystal the plan can't use, or a bad measurement)
static inline uint32_t stm32_hse_round_mhz(uint32_t hz)
{
	uint32_t mhz = (hz + 500000u) / 1000000u;
	if (mhz < STM32_HSE_MIN_MHZ || mhz > STM32_HSE_MAX_MHZ) {
		return 0u;
	}
	uint32_t whole = mhz * 1000000u;
	uint32_t d = hz > whole ? hz - whole : whole - hz;
	if ((uint64_t)d * 1000u > (uint64_t)whole * STM32_HSE_TOL_PERMILLE) {
		return 0u;
	}
	return mhz;
}

// The PLL plan for a source of src_mhz whole MHz (the HSE, or the HSI's 16). False when the plan can't use the source
static inline bool stm32_pll_plan(uint32_t src_mhz, stm32_pll_plan_t *p)
{
	if (src_mhz < STM32_HSE_MIN_MHZ || src_mhz > STM32_HSE_MAX_MHZ) {
		return false;
	}
	p->m = (uint8_t)src_mhz;
	p->n = STM32_PLL_N;
	p->p = STM32_PLL_P;
	p->q = STM32_PLL_Q;
	return true;
}

// What a plan gives: SYSCLK (P) and the 48 MHz clock (Q), 0 for a zero divider
static inline uint32_t stm32_pll_sysclk(uint32_t src_hz, const stm32_pll_plan_t *p)
{
	return (p->m == 0u || p->p == 0u) ? 0u : (uint32_t)((uint64_t)src_hz * p->n / p->m / p->p);
}

static inline uint32_t stm32_pll_usbclk(uint32_t src_hz, const stm32_pll_plan_t *p)
{
	return (p->m == 0u || p->q == 0u) ? 0u : (uint32_t)((uint64_t)src_hz * p->n / p->m / p->q);
}

#endif
