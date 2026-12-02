// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// STM32F4 clock arithmetic for a board whose HSE is measured at start-up (platform/stm32f4/clock_math.h,
// docs/spec/stm32f4-startup.md 2): the frequency from TIM11's captures against the HSI, its whole MHz with the HSI's
// error on it, the refusals, and the PLL plan's 168 MHz SYSCLK and exact 48 MHz on Q for every whole MHz from 4 to 26.
#include <stdint.h>
#include <stdio.h>
#include "../../platform/stm32f4/clock_math.h"

static int failures;

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

#define HSI		16000000u
// clock.c's measurement: 1024 captures of 31 x 8 HSE cycles
#define CYCLES		(1024u * 31u * 8u)

// The timer counts a real HSE of hse_hz would give against an HSI off by ppm (positive: fast), as clock.c sums them
static uint32_t ticks_for(uint32_t hse_hz, int32_t ppm)
{
	double hsi = (double)HSI * (1.0 + ppm / 1e6);
	return (uint32_t)((double)CYCLES * hsi / hse_hz + 0.5);
}

static uint32_t measured(uint32_t hse_hz, int32_t ppm)
{
	return stm32_hse_from_capture(HSI, ticks_for(hse_hz, ppm), CYCLES);
}

int main(void)
{
	// The capture arithmetic: exact for an exact HSI, to within a count (a few ppm) of the span
	CHECK(stm32_hse_from_capture(HSI, 16u, 8u) == 8000000u);
	CHECK(stm32_hse_from_capture(HSI, 0u, CYCLES) == 0u);			// no counts: no answer
	for (uint32_t mhz = 4; mhz <= 26; mhz++) {
		uint32_t hz = measured(mhz * 1000000u, 0);
		uint32_t d = hz > mhz * 1000000u ? hz - mhz * 1000000u : mhz * 1000000u - hz;
		CHECK(d * 100000ull <= (uint64_t)mhz * 1000000u);		// within 10 ppm
		// a span the 16-bit capture adds up: no single gap over 0xFFFF counts
		CHECK(ticks_for(mhz * 1000000u, 0) / 1024u < 0x10000u);
	}
	// An HSI that runs fast reads the HSE slow, and the other way round
	CHECK(measured(8000000u, 10000) < 8000000u && measured(8000000u, -10000) > 8000000u);

	// Every whole MHz the plan takes rounds back to itself with the HSI 1 % off either way (its 25 C accuracy)
	for (uint32_t mhz = 4; mhz <= 26; mhz++) {
		CHECK(stm32_hse_round_mhz(measured(mhz * 1000000u, 0)) == mhz);
		CHECK(stm32_hse_round_mhz(measured(mhz * 1000000u, 10000)) == mhz);
		CHECK(stm32_hse_round_mhz(measured(mhz * 1000000u, -10000)) == mhz);
		CHECK(stm32_hse_round_mhz(measured(mhz * 1000000u, 14000)) == mhz);
	}
	// Outside the crystal range, or not near a whole MHz: refused (the PLL runs from the HSI then)
	CHECK(stm32_hse_round_mhz(0) == 0);
	CHECK(stm32_hse_round_mhz(3000000u) == 0);
	CHECK(stm32_hse_round_mhz(27000000u) == 0);
	CHECK(stm32_hse_round_mhz(29491200u) == 0);		// a modem's reference, not an HSE crystal
	CHECK(stm32_hse_round_mhz(12288000u) == 0);		// 2.4 % from 12 MHz
	CHECK(stm32_hse_round_mhz(14745600u) == 0);		// 1.7 % from 15 MHz
	CHECK(stm32_hse_round_mhz(24576000u) == 0);		// 1.7 % from 25 MHz
	CHECK(stm32_hse_round_mhz(8000000u * 103u / 100u) == 0);	// 3 % off: a bad measurement
	CHECK(stm32_hse_round_mhz(3600000u) == 0);		// rounds to 4 MHz but is 10 % below it
	CHECK(stm32_hse_round_mhz(26400000u) == 0);		// rounds to 26 MHz but is 1.5 % above it
	CHECK(stm32_hse_round_mhz(26380000u) == 26u);
	CHECK(stm32_hse_round_mhz(3950000u) == 4u);
	CHECK(stm32_hse_round_mhz(0xFFFFFFFFu) == 0);

	// The plan: M = MHz, N 336, P 2, Q 7 gives exactly 168 MHz and 48 MHz from every whole MHz in range, the VCO input
	// at 1 MHz and the VCO at 336 MHz (RM0090's 1-2 MHz and 100-432 MHz)
	for (uint32_t mhz = 4; mhz <= 26; mhz++) {
		stm32_pll_plan_t p;
		CHECK(stm32_pll_plan(mhz, &p));
		CHECK(p.m == mhz && p.n == 336u && p.p == 2u && p.q == 7u);
		CHECK(p.m >= 2u && p.m <= 63u && p.n >= 50u && p.n <= 432u);
		CHECK(stm32_pll_sysclk(mhz * 1000000u, &p) == 168000000u);
		CHECK(stm32_pll_usbclk(mhz * 1000000u, &p) == 48000000u);
		uint32_t vco_in = mhz * 1000000u / p.m, vco = vco_in * p.n;
		CHECK(vco_in >= 1000000u && vco_in <= 2000000u && vco >= 100000000u && vco <= 432000000u);
	}
	// The HSI fallback is the 16 MHz plan
	stm32_pll_plan_t h;
	CHECK(stm32_pll_plan(HSI / 1000000u, &h) && stm32_pll_sysclk(HSI, &h) == 168000000u &&
	      stm32_pll_usbclk(HSI, &h) == 48000000u);
	CHECK(!stm32_pll_plan(0, &h) && !stm32_pll_plan(3, &h) && !stm32_pll_plan(27, &h));
	stm32_pll_plan_t z = { 0, 0, 0, 0 };
	CHECK(stm32_pll_sysclk(HSI, &z) == 0 && stm32_pll_usbclk(HSI, &z) == 0);	// no divide by zero

	if (failures == 0) {
		printf("stm32ClockTest: all passed\n");
	}
	return failures != 0;
}
