// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D578UV with WX4818N-class RF chips: their noise reading on the QA4818N's scale, pure so the host tests run it
// (boards/d578uv/tests)
#ifndef WX_NOISE_H
#define WX_NOISE_H

#include <stdbool.h>
#include <stdint.h>

// Scaled by the two classes' squelch close points, 0x50 here and 0x2B there (inferred). In FM the core's squelch opens
// by the noise alone, and with no signal the reading wanders around the level 1 threshold (39-48 scaled, measured on
// 446.100 MHz): without the chip's carrier flag it reads full there
#define WX_NOISE_FULL		0x7Fu

static inline uint8_t wx_noise_raw(uint8_t noise, bool carrier, bool fm)
{
	uint16_t n = (uint16_t)((uint16_t)noise * 0x2Bu / 0x50u);
	return (uint8_t)((fm && !carrier) || n > WX_NOISE_FULL ? WX_NOISE_FULL : n);
}

#endif
