// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// MD-380 backlight PWM: TIM8 CH1 in PWM mode 1, 1800 counts a period (ARR 1799) from the 72 MHz APB2 timer clock. The
// output is on while the count is below the compare value (CV), so CV 0 is off and CV 1800 (above ARR) on through the
// whole period. The rates differ only in the prescaler, so a CV gives the same duty at every rate; the standard one,
// 40 kHz, is far above the FM transmit audio band (#330). The slower ones are for the backlight tests only.
// Pure, for the host tests (tests/md380BacklightTest.c)
#ifndef MD380_BACKLIGHT_H
#define MD380_BACKLIGHT_H

#include <stdint.h>

#define MD380_BL_TIMER_HZ	72000000u
#define MD380_BL_PERIOD		1800u		// counts a period: ARR + 1, and the CV that is full
#define MD380_BL_RATE_STD	0u		// 40 kHz

// Prescaler divisors (PSC + 1), fastest rate first: 40 kHz down to 100 Hz
static const uint16_t md380_bl_div[] = { 1, 2, 3, 4, 5, 6, 8, 10, 15, 20, 30, 40, 60, 90, 180, 400 };
#define MD380_BL_RATES		((uint8_t)(sizeof(md380_bl_div) / sizeof(md380_bl_div[0])))

// Rate i's frequency in Hz, rounded down; an index past the table is the slowest
static inline uint32_t md380_bl_rate_hz(uint8_t i)
{
	if (i >= MD380_BL_RATES) {
		i = MD380_BL_RATES - 1u;
	}
	return MD380_BL_TIMER_HZ / ((uint32_t)md380_bl_div[i] * MD380_BL_PERIOD);
}

// The core's percent as a CV, by eye on the radio: the first light shows at CV 18, and above about 600 the light looks
// the same as full. So the brightness settings (10 % to 90 %) are spaced by ratio from 25 to 600, each step about 1.5
// times the last, and 100 % stays full. Percents between the settings (the dim level is a fifth of the brightness)
// interpolate; below 10 % they run from the first light (1 %) to the 10 % level
static const uint16_t md380_bl_level[] = { 0, 25, 37, 55, 82, 122, 182, 270, 403, 600, MD380_BL_PERIOD };
#define MD380_BL_FIRST_LIGHT	18u

static inline uint16_t md380_bl_cv(uint8_t percent)
{
	if (percent == 0u) {
		return 0u;
	}
	if (percent >= 100u) {
		return (uint16_t)MD380_BL_PERIOD;	// above ARR: on through the whole period
	}
	if (percent < 10u) {
		return (uint16_t)(MD380_BL_FIRST_LIGHT + (percent - 1u) * (md380_bl_level[1] - MD380_BL_FIRST_LIGHT) / 9u);
	}
	uint8_t i = (uint8_t)(percent / 10u);
	uint16_t lo = md380_bl_level[i], hi = md380_bl_level[i + 1u];

	return (uint16_t)(lo + (uint32_t)(percent % 10u) * (hi - lo) / 10u);
}

#endif
