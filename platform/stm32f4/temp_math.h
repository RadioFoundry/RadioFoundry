// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The STM32F4's internal temperature sensor (ADC1_IN16) in 0.1 C: linear between the two factory calibration points
// in system memory; with only TS_CAL1 plausible, the typical slope through that one point; with neither, the data
// sheet's typical slope alone (docs/spec/radio-features.md 5.8.2, docs/spec/hardware-dm1701.md 11.4). Pure arithmetic, no registers, so the host tests run it.
#ifndef PLATFORM_STM32F4_TEMP_MATH_H
#define PLATFORM_STM32F4_TEMP_MATH_H

#include <stdint.h>
#include <stdbool.h>

// DS8626 (STM32F405xx/F407xx) 6.3.22 and 6.3.23: 12-bit ADC readings taken at VDDA = 3.3 V. VREFINT_CAL is not used:
// the ADC keeps the board's VDDA as its reference, 3.3 V on these radios, as the calibration assumes
#define STM32_TS_CAL1_ADDR	0x1FFF7A2Cu	// TS_CAL1: the sensor at 30 C
#define STM32_TS_CAL2_ADDR	0x1FFF7A2Eu	// TS_CAL2: the sensor at 110 C
#define STM32_VREFINT_CAL_ADDR	0x1FFF7A2Au	// VREFINT_CAL: the internal reference at 30 C
#define STM32_TS_CAL1_C		30
#define STM32_TS_CAL2_C		110

// The typical slope without a calibration (data sheet 0.76 V at 25 C, 2.5 mV per C, 3.3 V reference): 943 counts at
// 25 C, 3.1 counts per C
#define STM32_TS_TYP_RAW25	943
#define STM32_TS_TYP_X10	31	// counts per C, times 10

// Plausible calibration words: CAL1 between 0.6 and 0.95 V, and 80 C between them worth 1.5 to 5 mV per C. Erased
// (0xFFFF), zero or out of range means the part has no calibration there
#define STM32_TS_CAL1_MIN	745u
#define STM32_TS_CAL1_MAX	1180u
#define STM32_TS_SPAN_MIN	149u
#define STM32_TS_SPAN_MAX	497u

typedef struct {
	uint16_t cal1, cal2;	// the factory words as read
	bool factory;		// both plausible: used, linear between them
	bool one_point;		// only CAL1 plausible: the typical slope through it; neither: the typical slope alone
} stm32_ts_cal_t;

static inline bool stm32_ts_cal1_plausible(uint16_t cal1)
{
	return cal1 >= STM32_TS_CAL1_MIN && cal1 <= STM32_TS_CAL1_MAX;
}

static inline bool stm32_ts_cal_plausible(uint16_t cal1, uint16_t cal2)
{
	if (!stm32_ts_cal1_plausible(cal1) || cal2 <= cal1) {
		return false;	// erased (0xFFFF), zero, or CAL2 not above CAL1
	}
	uint16_t span = (uint16_t)(cal2 - cal1);
	return span >= STM32_TS_SPAN_MIN && span <= STM32_TS_SPAN_MAX;
}

static inline stm32_ts_cal_t stm32_ts_cal_make(uint16_t cal1, uint16_t cal2)
{
	bool both = stm32_ts_cal_plausible(cal1, cal2);
	// A part can have CAL1 and a blank CAL2 (the DM-1701's MCU: docs/spec/hardware-dm1701.md 11.4)
	stm32_ts_cal_t c = { cal1, cal2, both, !both && stm32_ts_cal1_plausible(cal1) };
	return c;
}

// Divide rounding to the nearest, either sign
static inline int32_t stm32_ts_div_round(int32_t n, int32_t d)
{
	return n >= 0 ? (n + d / 2) / d : -((-n + d / 2) / d);
}

// The sensor's reading (an average of 12-bit samples) in 0.1 C, clamped to int16_t
static inline int16_t stm32_ts_c10(const stm32_ts_cal_t *c, uint16_t raw)
{
	int32_t t;
	if (c->factory) {
		t = STM32_TS_CAL1_C * 10 + stm32_ts_div_round(((int32_t)raw - c->cal1) * (STM32_TS_CAL2_C - STM32_TS_CAL1_C) * 10,
							     (int32_t)c->cal2 - c->cal1);
	} else if (c->one_point) {
		t = STM32_TS_CAL1_C * 10 + ((int32_t)raw - c->cal1) * 100 / STM32_TS_TYP_X10;	// the typical slope from CAL1
	} else {
		t = 250 + ((int32_t)raw - STM32_TS_TYP_RAW25) * 100 / STM32_TS_TYP_X10;	// as before the calibration
	}
	return (int16_t)(t > INT16_MAX ? INT16_MAX : t < INT16_MIN ? INT16_MIN : t);
}

#endif
