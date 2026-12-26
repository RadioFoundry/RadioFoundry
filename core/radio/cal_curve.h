// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A factory calibration curve: values measured at a few frequencies, linear in between. Every radio's calibration
// reader uses it for PA drive, front-end tuning and the like; what differs between radios is only the rounding and what
// happens past the last point, so those are flags. A volume potentiometer's taper is one too (volume_pot.c).
//
// Inline on purpose: each reader calls it from one place with constant flags, so the compiler keeps only the paths
// that reader uses (the rounding and its 64-bit floor cost an STM32 build about 100 bytes as a shared function).
#ifndef RADIO_CAL_CURVE_H
#define RADIO_CAL_CURVE_H
#include <stdbool.h>
#include <stdint.h>

#define CAL_CURVE_MAX_POINTS	16u

// Round to the nearest, halves up (floor(x + 0.5)). Without it the result truncates toward zero, as C division
#define CAL_CURVE_ROUND		0x01u
// Past the last point, continue the last segment. Without it the last value holds
#define CAL_CURVE_EXTEND	0x02u

// v0 plus (v1 - v0) x d / span, rounded as flags say
static inline int32_t cal_curve_segment(int32_t v0, int32_t v1, uint32_t d, uint32_t span, uint8_t flags)
{
	if (span == 0) {
		return v1;
	}
	int64_t num = (int64_t)(v1 - v0) * d;
	int64_t q;
	if (flags & CAL_CURVE_ROUND) {
		// floor((2 num + span) / 2 span), a floor that holds for negative numbers too
		int64_t t = 2 * num + span, den = 2 * (int64_t)span;
		q = t / den;
		if (t < 0 && q * den != t) {
			q--;
		}
	} else {
		q = num / (int64_t)span;
	}
	return v0 + (int32_t)q;
}

// The curve at x. points ascending, n from 2 to CAL_CURVE_MAX_POINTS; at or below the first point the first value
static inline int32_t cal_curve_at(const uint32_t *points, const int32_t *values, uint8_t n, uint32_t x,
	uint8_t flags)
{
	if (n == 0) {
		return 0;
	}
	if (n == 1 || x <= points[0]) {
		return values[0];
	}
	if (x >= points[n - 1] && !(flags & CAL_CURVE_EXTEND)) {
		return values[n - 1];
	}
	// The segment ending at the first point at or above x, the last one past the end
	uint8_t k = 1;
	while (k < n - 1 && points[k] < x) {
		k++;
	}
	uint32_t span = points[k] > points[k - 1] ? points[k] - points[k - 1] : 0;
	return cal_curve_segment(values[k - 1], values[k], x - points[k - 1], span, flags);
}

// The points the value cal_curve_grid_at() gives at x on an even grid of n (at least 1) depends on: *lo and *lo + 1, or
// only *lo when the result is one point's value (at or below the first, on a point, past the last without
// CAL_CURVE_EXTEND, a single point). Returns how many: 1 or 2. A reader that must know the value rests on real points
// checks these
static inline uint8_t cal_curve_grid_points(uint32_t first, uint32_t step, uint8_t n, uint32_t x, uint8_t flags,
	uint8_t *lo)
{
	if (n <= 1 || x <= first || step == 0) {
		*lo = 0;
		return 1;
	}
	uint32_t i = (x - first) / step;
	if (i >= n - 1u && !(flags & CAL_CURVE_EXTEND)) {
		*lo = (uint8_t)(n - 1u);
		return 1;
	}
	if (i < n && x - first == i * step) {
		*lo = (uint8_t)i;	// on a point: the segment gives that point's value, the next one doesn't count
		return 1;
	}
	if (i >= n - 1u) {
		i = n - 2u;
	}
	*lo = (uint8_t)i;
	return 2;
}

// The same on evenly spaced points first, first + step, ...: no point list, and the segment comes from one division
static inline int32_t cal_curve_grid_at(uint32_t first, uint32_t step, const int32_t *values, uint8_t n, uint32_t x,
	uint8_t flags)
{
	if (n == 0) {
		return 0;
	}
	uint8_t i;
	if (cal_curve_grid_points(first, step, n, x, flags, &i) == 1) {
		return values[i];
	}
	return cal_curve_segment(values[i], values[i + 1], x - first - i * step, step, flags);
}

// The factory tables of the radios on the 512-byte layout (a board's reader and docs/spec/hardware-*.md say which):
// only the even points of a 9-point row are measured, and the points sit on the band ends of the table's frequency list
// split by halving. The frequency list's other entries and the odd slots are not calibration, whatever they hold.

// 2 BCD bytes, least significant first (100 kHz units for a frequency list's upper half); 0 if a nibble is not a digit
static inline uint32_t cal_bcd16(const uint8_t *p)
{
	uint32_t v = 0;
	for (int i = 1; i >= 0; i--) {
		uint8_t hi = p[i] >> 4, lo = p[i] & 0xFu;
		if (hi > 9 || lo > 9) {
			return 0;
		}
		v = v * 100u + hi * 10u + lo;
	}
	return v;
}

// The band ends from the table's two BCD fields, true when both are in min..max and ascending
static inline bool cal_band_ends(const uint8_t *first, const uint8_t *last, uint32_t min, uint32_t max, uint32_t *lo,
	uint32_t *hi)
{
	*lo = cal_bcd16(first);
	*hi = cal_bcd16(last);
	return *lo >= min && *hi <= max && *lo < *hi;
}

// n points (2^k + 1) from lo to hi: the ends, the middle, then the middles between, so they are only as even as
// integer halves allow
static inline void cal_halving_points(uint32_t *points, uint8_t n, uint32_t lo, uint32_t hi)
{
	points[0] = lo;
	points[n - 1u] = hi;
	for (uint32_t step = (n - 1u) / 2u; step > 0; step /= 2u) {
		for (uint32_t i = step; i < n - 1u; i += 2u * step) {
			points[i] = (points[i - step] + points[i + step]) / 2u;
		}
	}
}

// Each odd point of a row replaced by the mean of its neighbors, rounded down
static inline void cal_fill_odd_points(uint8_t *row, uint8_t n)
{
	for (uint8_t i = 1; i + 1u < n; i += 2) {
		row[i] = (uint8_t)((row[i - 1] + row[i + 1]) / 2u);
	}
}

#endif
