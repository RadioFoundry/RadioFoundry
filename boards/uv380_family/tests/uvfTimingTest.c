// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// UV380 family timings at each clock profile (timing_uvf.h, backlight_uvf.h, platform/stm32f4/clock_math.h): what the
// registers get at 72 MHz is what they always got, and at 144 MHz every count clock, period and bus phase keeps its
// time.
#include <stdint.h>
#include <stdio.h>
#include "clock_math.h"
#include "backlight_uvf.h"
#include "timing_uvf.h"

static int failures, checks;

#define CHECK(c) do { checks++; if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); failures++; } } while (0)

#define MHZ	1000000u

int main(void)
{
	for (uint32_t mhz = 72; mhz <= 144; mhz += 72) {
		stm32_clock_profile_t p;
		CHECK(stm32_clock_profile(mhz, &p));
		uint32_t hclk = mhz * MHZ / p.ahb_div;
		uint32_t tim1 = stm32_timer_hz(hclk / p.apb1_div, p.apb1_div);	// TIM6, TIM7
		uint32_t tim2 = stm32_timer_hz(hclk / p.apb2_div, p.apb2_div);	// TIM1, TIM8

		// TIM1 (backlight) and TIM8 (PWM audio, probe PWM): 72 MHz counts, so the 2 kHz period, the tail and the 72 kHz
		// carrier keep their counts. PSC 0 at 72 MHz as the timers always had
		uint32_t bl_psc = stm32_timer_psc(tim2, UVF_BL_TIMER_HZ);
		uint32_t pwm_psc = stm32_timer_psc(tim2, UVF_PWM_COUNT_HZ);
		CHECK(tim2 / (bl_psc + 1u) == UVF_BL_TIMER_HZ && tim2 % (bl_psc + 1u) == 0);
		CHECK(tim2 / (pwm_psc + 1u) == UVF_PWM_COUNT_HZ);
		CHECK(UVF_PWM_COUNT_HZ / 1000u == 72000u);			// PWM_TOP 999: the 72 kHz carrier
		CHECK(UVF_BL_TIMER_HZ / UVF_BL_PERIOD == UVF_BL_PWM_HZ);
		if (mhz == 72) {
			CHECK(bl_psc == 0 && pwm_psc == 0);
		} else {
			CHECK(bl_psc == 1 && pwm_psc == 1);
		}
		// The probe tone: 1 MHz counts (PSC 71 at 72 MHz as before)
		uint32_t probe_psc = stm32_timer_psc(tim2, 1u * MHZ);
		CHECK(tim2 / (probe_psc + 1u) == 1u * MHZ);
		CHECK(mhz != 72 || probe_psc == 71u);
		// TIM7 (DMR key-up points) at 1 MHz and TIM6 (AFSK) at PSC 1: the APB1 timer clock is 72 MHz in both profiles,
		// so PSC 71 and ARR 29999 at 1200 baud as before
		CHECK(tim1 == 72u * MHZ);
		CHECK(stm32_timer_psc(tim1, 1u * MHZ) == 71u);
		CHECK(tim1 / 2u / 1200u - 1u == 29999u);

		// The LCD bus: 2 / 4 / 1 HCLK at 72 MHz (the register value it always had), and each phase at least as long
		// at 144 MHz as at 72
		stm32_fsmc_ns_t t = { UVF_LCD_ADDSET_NS, UVF_LCD_DATAST_NS, UVF_LCD_BUSTURN_NS };
		uint32_t btr;
		CHECK(stm32_fsmc_btr(&t, hclk, &btr));
		uint32_t a = (btr >> STM32_FSMC_ADDSET_POS) & 0xFu, d = (btr >> STM32_FSMC_DATAST_POS) & 0xFFu;
		uint32_t b = (btr >> STM32_FSMC_BUSTURN_POS) & 0xFu;
		if (mhz == 72) {
			CHECK(btr == ((2u << 0) | (4u << 8) | (1u << 16)));
		} else {
			CHECK(a == 4u && d == 8u && b == 2u);
		}
		// Phase times in ps against 72 MHz's 2 / 4 / 1 cycles
		CHECK(a * 1000000u / mhz >= 2u * 1000000u / 72u);
		CHECK(d * 1000000u / mhz >= 4u * 1000000u / 72u);
		CHECK(b * 1000000u / mhz >= 1u * 1000000u / 72u);
	}

	printf("uvfTimingTest: %d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
