// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A front-end setting by frequency from three factory calibration points p0, p1, p2: a table of byte cells built by
// straight lines between the points, then a frequency's value between two cells. Steps are signed divisions truncated
// toward zero, cells wrap modulo 256, and the fraction is taken of the difference as an unsigned 16-bit value (so a
// falling table doesn't interpolate downward). Pure: the boards apply the result, the host tests check it.
#ifndef CAL_CURVE_H
#define CAL_CURVE_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
	uint8_t mid, end;	// cells of p1 and p2 (p0 is cell 0)
	uint8_t div1, div2;	// the two segments' divisors
	bool down;		// the second segment is filled down from p2, not up from p1
} trim_shape_t;

// The air band: 108-145 MHz in 1 MHz cells, p1 at 127 MHz
#define TRIM_AM		((trim_shape_t){ 19, 37, 19, 18, true })

static inline uint8_t trim_cell(trim_shape_t sh, const uint8_t p[3], uint8_t i)
{
	if (i <= sh.mid) {
		if (i == sh.mid) {
			return p[1];
		}
		int s1 = ((int)p[1] - (int)p[0]) / (int)sh.div1;
		return (uint8_t)(p[0] + i * s1);
	}
	int s2 = ((int)p[2] - (int)p[1]) / (int)sh.div2;
	if (i >= sh.end) {
		return p[2];
	}
	return sh.down ? (uint8_t)(p[2] - (sh.end - i) * s2) : (uint8_t)(p[1] + (i - sh.mid) * s2);
}

// Cell i plus m tenths of the way to cell i + 1, in unsigned arithmetic
static inline uint8_t trim_between(trim_shape_t sh, const uint8_t p[3], uint8_t i, uint8_t m)
{
	uint8_t a = trim_cell(sh, p, i), b = trim_cell(sh, p, (uint8_t)(i + 1u));
	uint16_t diff = (uint16_t)((int)b - (int)a);
	return (uint8_t)(a + (uint16_t)(diff * m) / 10u);
}

#define F10(mhz)	((uint32_t)(mhz) * 100000u)	// MHz in 10 Hz units

// The air band value at f (10 Hz units, from 108 MHz); the tenths come from the 10 kHz count cut to a byte, which the
// factory calibration's points match
static inline uint8_t trim_am(const uint8_t p[3], uint32_t f)
{
	uint32_t d = f - F10(108);
	uint8_t i = (uint8_t)(d / 100000u), m = (uint8_t)((uint8_t)(d / 10000u) % 10u);
	return i < 37u ? trim_between(TRIM_AM, p, i, m) : p[2];
}

#endif
