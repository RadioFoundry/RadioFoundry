// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D890UV air band: chip 1's LO for the KTMicro receiver's IF, chip 1's front-end tracking word, and the squelch value
// from the receiver's reading. Pure, so the host tests check them; radio_d890uv.c applies them.
#ifndef D890UV_AM_PLAN_H
#define D890UV_AM_PLAN_H

#include <stdbool.h>
#include <stdint.h>
#include "rf/cal_curve/cal_curve.h"

#define AM_IF_HZ	29250000u	// the receiver demodulates AM here
#define AM_LO_HZ	108000000u	// the range chip 1's LO and the tracking table cover (hi exclusive)
#define AM_HI_HZ	145000000u

// The LO below the signal: 78.75-115.75 MHz for the range, clear of the air band
static inline uint32_t am_lo_hz(uint32_t hz)
{
	return hz - AM_IF_HZ;
}

// Chip 1's 0x5C in AM: the front-end tracking code (from the calibration's three points, p1 at 127 MHz) in bits 11:4
static inline uint16_t am_track_word(const uint8_t p[3], uint32_t hz)
{
	return (uint16_t)(0x1002u | (uint16_t)trim_am(p, hz / 10u) << 4);
}

// The core's squelch value (larger = weaker) from the receiver's 0xEC reading and its calibrated floor: level 1 opens
// one count over the floor and each core level adds 1.5 counts, so core levels 1-5 open where the radio's AM squelch
// levels 1-5 do (2 counts a level)
#define AM_NOISE_LEVEL1	64

static inline uint8_t am_noise(uint8_t reading, uint8_t floor)
{
	int32_t n = AM_NOISE_LEVEL1 - 3 * ((int32_t)reading - (int32_t)floor) / 2;
	return (uint8_t)(n < 0 ? 0 : n > 255 ? 255 : n);
}

#endif
