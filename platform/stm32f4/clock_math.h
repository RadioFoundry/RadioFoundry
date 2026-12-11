// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// STM32F4 clock arithmetic as pure functions and constants, so the host tests check what clock.c, the boards' timers
// and bus timings derive from the clock (RM0090 RCC, FSMC). No register access here: the callers pass register fields.
#ifndef PLATFORM_STM32F4_CLOCK_MATH_H
#define PLATFORM_STM32F4_CLOCK_MATH_H

#include <stdbool.h>
#include <stdint.h>

#define STM32_MATH static inline __attribute__((always_inline))

// ---- Clock profiles (docs/build-config.md STM32_SYSCLK_MHZ) ----
//
// One per supported SYSCLK, from an 8 MHz HSE: the PLL input is 8 / M = 2 MHz, PLLQ gives USB its 48 MHz, Scale 1.
// APB1 stays at 36 MHz and APB2 at 72 MHz in both, so SPI, I2C, USART and ADC rates don't move; the timers on a
// divided APB count at twice its clock (stm32_timer_hz). Flash wait states for 2.7-3.6 V (RM0090 table 10: one per 30
// MHz of HCLK); 72 MHz keeps the 3 it always ran with (2 is the minimum).
//
// A field of the selected profile: STM32_CLK(N) is STM32_CLK<mhz>_N (platform.mk passes STM32_SYSCLK_MHZ). Plain
// numbers, no suffix: platform.h pastes them onto the HAL's names (RCC_HCLK_DIV2, FLASH_LATENCY_3)
#define STM32_CLK72_M		4
#define STM32_CLK72_N		72
#define STM32_CLK72_P		2
#define STM32_CLK72_Q		3
#define STM32_CLK72_AHB		1
#define STM32_CLK72_APB1	2
#define STM32_CLK72_APB2	1
#define STM32_CLK72_WS		3

#define STM32_CLK144_M		4
#define STM32_CLK144_N		144
#define STM32_CLK144_P		2
#define STM32_CLK144_Q		6
#define STM32_CLK144_AHB	1
#define STM32_CLK144_APB1	4
#define STM32_CLK144_APB2	2
#define STM32_CLK144_WS		4

#define STM32_CLK_FIELD_(mhz, f)	STM32_CLK##mhz##_##f
#define STM32_CLK_FIELD(mhz, f)		STM32_CLK_FIELD_(mhz, f)
#define STM32_CLK(f)			STM32_CLK_FIELD(STM32_SYSCLK_MHZ, f)

typedef struct {
	uint32_t sysclk_mhz;
	uint32_t pll_m, pll_n, pll_p, pll_q;	// P as its divisor (2, 4, 6, 8)
	uint32_t ahb_div, apb1_div, apb2_div;	// divisors (1, 2, 4, ...)
	uint32_t flash_ws;
} stm32_clock_profile_t;

#define STM32_CLK_PROFILE_ENTRY(mhz) { mhz, STM32_CLK_FIELD(mhz, M), STM32_CLK_FIELD(mhz, N), STM32_CLK_FIELD(mhz, P), \
	STM32_CLK_FIELD(mhz, Q), STM32_CLK_FIELD(mhz, AHB), STM32_CLK_FIELD(mhz, APB1), STM32_CLK_FIELD(mhz, APB2), \
	STM32_CLK_FIELD(mhz, WS) }

// The profile for a SYSCLK in MHz; false for one that isn't in the table
STM32_MATH bool stm32_clock_profile(uint32_t mhz, stm32_clock_profile_t *p)
{
	static const stm32_clock_profile_t p72 = STM32_CLK_PROFILE_ENTRY(72);
	static const stm32_clock_profile_t p144 = STM32_CLK_PROFILE_ENTRY(144);
	switch (mhz) {
	case 72:
		*p = p72;
		return true;
	case 144:
		*p = p144;
		return true;
	default:
		return false;
	}
}

// ---- Bus clocks from the RCC fields ----

// HPRE (CFGR bits 7:4): 0xxx /1, 1000../2 .. 1111 /512 (no /32)
STM32_MATH uint32_t stm32_hpre_div(uint32_t hpre)
{
	static const uint16_t div[8] = { 2, 4, 8, 16, 64, 128, 256, 512 };
	return hpre >= 8u ? div[(hpre - 8u) & 7u] : 1u;
}

// PPRE1 / PPRE2 (CFGR bits 12:10, 15:13): 0xx /1, 100 /2 .. 111 /16
STM32_MATH uint32_t stm32_ppre_div(uint32_t ppre)
{
	return ppre >= 4u ? 2u << (ppre - 4u) : 1u;
}

// The clock the timers on an APB count at (RM0090 RCC clock tree): PCLK when its divider is /1, twice PCLK otherwise
STM32_MATH uint32_t stm32_timer_hz(uint32_t pclk_hz, uint32_t apb_div)
{
	return apb_div == 1u ? pclk_hz : 2u * pclk_hz;
}

// The PSC value that makes a timer clocked at timer_hz count at count_hz (exact when count_hz divides it, as for every
// profile). A slower timer clock (the HSI fallback) gets no prescaler: it counts as fast as it can
STM32_MATH uint32_t stm32_timer_psc(uint32_t timer_hz, uint32_t count_hz)
{
	return (count_hz == 0u || timer_hz <= count_hz) ? 0u : timer_hz / count_hz - 1u;
}

// SYSCLK from the register fields: SWS (CFGR 3:2; 0 HSI, 1 HSE, 2 PLL) and PLLCFGR's source, M, N and P
STM32_MATH uint32_t stm32_sysclk_hz(uint32_t sws, uint32_t pll_hse, uint32_t m, uint32_t n, uint32_t p_field, uint32_t hse_hz)
{
	if (sws == 1u) {
		return hse_hz;
	}
	if (sws != 2u || m == 0u) {
		return 16000000u;	// HSI
	}
	uint32_t in = pll_hse ? hse_hz : 16000000u;
	return (uint32_t)((uint64_t)in / m * n / ((p_field + 1u) * 2u));
}

// The PLL's Q output (USB, SDIO, RNG): VCO / Q
STM32_MATH uint32_t stm32_pllq_hz(uint32_t pll_hse, uint32_t m, uint32_t n, uint32_t q, uint32_t hse_hz)
{
	if (m == 0u || q == 0u) {
		return 0;
	}
	uint32_t in = pll_hse ? hse_hz : 16000000u;
	return (uint32_t)((uint64_t)in / m * n / q);
}

// ---- Durations in CPU or bus cycles ----

// Cycles of a clock that last at least ns nanoseconds (rounded up)
STM32_MATH uint32_t stm32_ns_cycles(uint32_t ns, uint32_t hz)
{
	return (uint32_t)(((uint64_t)ns * hz + 999999999u) / 1000000000u);
}

// The same at compile time, for a delay unrolled into NOPs (hrc_bus.c)
#define STM32_NS_CYCLES(ns, mhz)	(((ns) * (mhz) + 999u) / 1000u)

// ---- FSMC asynchronous SRAM write timing (mode 1; RM0090 FSMC, FSMC_BTRx) ----
//
// In HCLK cycles: the address phase lasts ADDSET (0-15), NWE is low for DATAST (1-255) and then high for one more
// cycle that the hardware adds, and BUSTURN (0-15) follows. Each phase is given as the time it must at least last;
// the field is that time in HCLK cycles, rounded up
#define STM32_FSMC_ADDSET_POS	0u
#define STM32_FSMC_DATAST_POS	8u
#define STM32_FSMC_BUSTURN_POS	16u

typedef struct {
	uint32_t addset_ns, datast_ns, busturn_ns;
} stm32_fsmc_ns_t;

// The FSMC_BTRx word for a write timing at an HCLK. A phase longer than its field holds is cut to the field's maximum
// and the result is false (the caller still gets the longest timing the bus can do)
STM32_MATH bool stm32_fsmc_btr(const stm32_fsmc_ns_t *t, uint32_t hclk_hz, uint32_t *btr)
{
	uint32_t a = stm32_ns_cycles(t->addset_ns, hclk_hz);
	uint32_t d = stm32_ns_cycles(t->datast_ns, hclk_hz);
	uint32_t b = stm32_ns_cycles(t->busturn_ns, hclk_hz);
	bool ok = a <= 15u && d <= 255u && b <= 15u;
	a = a > 15u ? 15u : a;
	d = d > 255u ? 255u : d < 1u ? 1u : d;
	b = b > 15u ? 15u : b;
	*btr = (a << STM32_FSMC_ADDSET_POS) | (d << STM32_FSMC_DATAST_POS) | (b << STM32_FSMC_BUSTURN_POS);
	return ok;
}

#endif
