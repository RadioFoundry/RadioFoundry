// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// STM32F4 clock arithmetic (platform/stm32f4/clock_math.h): the clock profiles against the part's limits (RM0090,
// DS8626), the bus dividers decoded from the RCC fields, the timer clocks and prescalers, SYSCLK and PLLQ read back
// from the registers, cycle counts for a time, and the FSMC write timing fields.
#include <stdint.h>
#include <stdio.h>
#include "../../platform/stm32f4/clock_math.h"

static int failures, checks;

#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

#define HSE	8000000u
#define MHZ	1000000u

// Each profile against the F405's limits at Scale 1, 2.7-3.6 V
static void check_profile(uint32_t mhz)
{
	stm32_clock_profile_t p;
	CHECK(stm32_clock_profile(mhz, &p));
	CHECK(p.sysclk_mhz == mhz);
	uint32_t in = HSE / p.pll_m;
	uint32_t vco = in * p.pll_n;
	CHECK(in >= 1u * MHZ && in <= 2u * MHZ);		// PLL input 1-2 MHz (2 MHz for the least jitter)
	CHECK(vco >= 100u * MHZ && vco <= 432u * MHZ);		// VCO 100-432 MHz
	CHECK(p.pll_n >= 50u && p.pll_n <= 432u);
	CHECK(p.pll_p == 2u || p.pll_p == 4u || p.pll_p == 6u || p.pll_p == 8u);
	CHECK(p.pll_q >= 2u && p.pll_q <= 15u);
	CHECK(vco / p.pll_p == mhz * MHZ);			// SYSCLK exact
	CHECK(vco / p.pll_q == 48u * MHZ && vco % p.pll_q == 0);	// USB needs 48 MHz
	uint32_t hclk = mhz * MHZ / p.ahb_div;
	CHECK(hclk <= 168u * MHZ);
	uint32_t pclk1 = hclk / p.apb1_div, pclk2 = hclk / p.apb2_div;
	CHECK(pclk1 <= 42u * MHZ);
	CHECK(pclk2 <= 84u * MHZ);
	// Both APBs where they always were: SPI, I2C, USART and ADC rates don't move between profiles
	CHECK(pclk1 == 36u * MHZ);
	CHECK(pclk2 == 72u * MHZ);
	// The timers: APB1's at 72 MHz in every profile, APB2's at the profile's clock up to 144
	CHECK(stm32_timer_hz(pclk1, p.apb1_div) == 72u * MHZ);
	CHECK(stm32_timer_hz(pclk2, p.apb2_div) == (mhz <= 72u ? 72u : 144u) * MHZ);
	// Flash wait states: at least one per started 30 MHz of HCLK past the first (RM0090 table 10, 2.7-3.6 V), at most 7
	uint32_t need = (hclk - 1u) / (30u * MHZ);
	CHECK(p.flash_ws >= need);
	CHECK(p.flash_ws <= 7u);
	// The same numbers the register helpers read back
	uint32_t p_field = p.pll_p / 2u - 1u;
	CHECK(stm32_sysclk_hz(2, 1, p.pll_m, p.pll_n, p_field, HSE) == mhz * MHZ);
	CHECK(stm32_pllq_hz(1, p.pll_m, p.pll_n, p.pll_q, HSE) == 48u * MHZ);
}

int main(void)
{
	// The profiles: 72 is the start-up the radios always had (4/72/2/3, /1 /2 /1, 3 wait states)
	stm32_clock_profile_t p;
	CHECK(stm32_clock_profile(72, &p));
	CHECK(p.pll_m == 4 && p.pll_n == 72 && p.pll_p == 2 && p.pll_q == 3);
	CHECK(p.ahb_div == 1 && p.apb1_div == 2 && p.apb2_div == 1 && p.flash_ws == 3);
	CHECK(stm32_clock_profile(144, &p));
	CHECK(p.pll_m == 4 && p.pll_n == 144 && p.pll_p == 2 && p.pll_q == 6);
	CHECK(p.ahb_div == 1 && p.apb1_div == 4 && p.apb2_div == 2 && p.flash_ws == 4);
	check_profile(72);
	check_profile(144);
	CHECK(!stm32_clock_profile(168, &p));
	CHECK(!stm32_clock_profile(0, &p));
	CHECK(!stm32_clock_profile(120, &p));

	// Divider fields: HPRE 0xxx /1, 1000-1111 /2../512 without /32; PPRE 0xx /1, 100-111 /2../16
	for (uint32_t f = 0; f < 8; f++)
		CHECK(stm32_hpre_div(f) == 1);
	CHECK(stm32_hpre_div(8) == 2 && stm32_hpre_div(11) == 16 && stm32_hpre_div(12) == 64 && stm32_hpre_div(15) == 512);
	for (uint32_t f = 0; f < 4; f++)
		CHECK(stm32_ppre_div(f) == 1);
	CHECK(stm32_ppre_div(4) == 2 && stm32_ppre_div(5) == 4 && stm32_ppre_div(6) == 8 && stm32_ppre_div(7) == 16);

	// Timer clock: PCLK at /1, doubled at any other divider (the HSI fallback runs every bus at /1, 16 MHz)
	CHECK(stm32_timer_hz(72u * MHZ, 1) == 72u * MHZ);
	CHECK(stm32_timer_hz(36u * MHZ, 2) == 72u * MHZ);
	CHECK(stm32_timer_hz(36u * MHZ, 4) == 72u * MHZ);
	CHECK(stm32_timer_hz(72u * MHZ, 2) == 144u * MHZ);
	CHECK(stm32_timer_hz(16u * MHZ, 1) == 16u * MHZ);

	// Prescalers that keep a count clock: 72 MHz counts (0 at 72, 1 at 144), 1 MHz (71 / 143), a slower timer clock
	// counts as fast as it can
	CHECK(stm32_timer_psc(72u * MHZ, 72u * MHZ) == 0);
	CHECK(stm32_timer_psc(144u * MHZ, 72u * MHZ) == 1);
	CHECK(stm32_timer_psc(72u * MHZ, 1u * MHZ) == 71);
	CHECK(stm32_timer_psc(144u * MHZ, 1u * MHZ) == 143);
	CHECK(stm32_timer_psc(16u * MHZ, 72u * MHZ) == 0);
	CHECK(stm32_timer_psc(16u * MHZ, 1u * MHZ) == 15);
	CHECK(stm32_timer_psc(72u * MHZ, 0) == 0);
	for (uint32_t mhz = 72; mhz <= 144; mhz += 72) {
		uint32_t t = mhz * MHZ;
		CHECK(t / (stm32_timer_psc(t, 72u * MHZ) + 1u) == 72u * MHZ);
		CHECK(t / (stm32_timer_psc(t, 1u * MHZ) + 1u) == 1u * MHZ);
		CHECK(stm32_timer_psc(t, 1u * MHZ) <= 0xFFFFu);
	}

	// SYSCLK back from the registers: HSI, HSE, the PLL from HSE or HSI, a PLL with M 0 (reads as HSI)
	CHECK(stm32_sysclk_hz(0, 1, 4, 72, 0, HSE) == 16u * MHZ);
	CHECK(stm32_sysclk_hz(1, 0, 4, 72, 0, HSE) == HSE);
	CHECK(stm32_sysclk_hz(2, 1, 4, 72, 0, HSE) == 72u * MHZ);
	CHECK(stm32_sysclk_hz(2, 1, 4, 144, 0, HSE) == 144u * MHZ);
	CHECK(stm32_sysclk_hz(2, 1, 4, 144, 1, HSE) == 72u * MHZ);	// P = 4
	CHECK(stm32_sysclk_hz(2, 0, 16, 336, 1, HSE) == 84u * MHZ);	// from the HSI
	CHECK(stm32_sysclk_hz(2, 1, 0, 72, 0, HSE) == 16u * MHZ);
	CHECK(stm32_pllq_hz(1, 4, 72, 3, HSE) == 48u * MHZ);
	CHECK(stm32_pllq_hz(1, 4, 144, 6, HSE) == 48u * MHZ);
	CHECK(stm32_pllq_hz(1, 0, 72, 3, HSE) == 0 && stm32_pllq_hz(1, 4, 72, 0, HSE) == 0);

	// Cycles for a time, rounded up; the compile-time form agrees. The HR_C6000 bus delay (hrc_bus.c, 111 ns): the
	// 8 NOPs it always had at 72 MHz, 16 at 144
	CHECK(stm32_ns_cycles(0, 72u * MHZ) == 0);
	CHECK(stm32_ns_cycles(1, 72u * MHZ) == 1);
	CHECK(stm32_ns_cycles(1000, 72u * MHZ) == 72);
	CHECK(stm32_ns_cycles(1001, 72u * MHZ) == 73);
	CHECK(stm32_ns_cycles(1000000000u, 168u * MHZ) == 168u * MHZ);	// no overflow
	CHECK(STM32_NS_CYCLES(111u, 72u) == 8u);
	CHECK(STM32_NS_CYCLES(111u, 144u) == 16u);
	for (uint32_t mhz = 16; mhz <= 168; mhz++) {
		CHECK(STM32_NS_CYCLES(111u, mhz) == stm32_ns_cycles(111u, mhz * MHZ));
		CHECK(STM32_NS_CYCLES(111u, mhz) * 1000u >= 111u * mhz);	// never shorter than asked
	}

	// FSMC write timing: fields in place, rounded up, saturated and refused past what the fields hold, DATAST at
	// least 1
	stm32_fsmc_ns_t t = { 27, 55, 13 };
	uint32_t btr;
	CHECK(stm32_fsmc_btr(&t, 72u * MHZ, &btr));
	CHECK(btr == ((2u << STM32_FSMC_ADDSET_POS) | (4u << STM32_FSMC_DATAST_POS) | (1u << STM32_FSMC_BUSTURN_POS)));
	CHECK(btr == 0x00010402u);
	CHECK(stm32_fsmc_btr(&t, 144u * MHZ, &btr));
	CHECK(btr == 0x00020804u);
	stm32_fsmc_ns_t zero = { 0, 0, 0 };
	CHECK(stm32_fsmc_btr(&zero, 72u * MHZ, &btr) && btr == (1u << STM32_FSMC_DATAST_POS));
	stm32_fsmc_ns_t big = { 1000, 5000, 1000 };
	CHECK(!stm32_fsmc_btr(&big, 144u * MHZ, &btr));
	CHECK(btr == ((15u << STM32_FSMC_ADDSET_POS) | (255u << STM32_FSMC_DATAST_POS) | (15u << STM32_FSMC_BUSTURN_POS)));
	stm32_fsmc_ns_t edge = { 104, 1770, 104 };	// 14.98, 254.9 and 14.98 cycles at 144 MHz: just fit
	CHECK(stm32_fsmc_btr(&edge, 144u * MHZ, &btr));
	CHECK(btr == ((15u << STM32_FSMC_ADDSET_POS) | (255u << STM32_FSMC_DATAST_POS) | (15u << STM32_FSMC_BUSTURN_POS)));
	edge.addset_ns = 105;	// 15.12: one over
	CHECK(!stm32_fsmc_btr(&edge, 144u * MHZ, &btr));

	printf("stm32f4ClockTest: %d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
