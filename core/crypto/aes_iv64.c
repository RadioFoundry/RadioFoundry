// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include "aes_iv64.h"

static uint64_t lfsr_step(uint64_t seed)
{
	uint64_t feedback = (seed >> 63) ^ (seed >> 61) ^ (seed >> 45) ^
			    (seed >> 37) ^ (seed >> 26) ^ (seed >> 14);
	return (seed << 1) | (feedback & 1u);
}

uint64_t aes_iv64_next_seed(uint64_t seed)
{
	for (unsigned bit = 0; bit < 64; bit++)
		seed = lfsr_step(seed);
	return seed;
}

uint64_t aes_iv64_prev_seed(uint64_t seed)
{
	for (unsigned bit = 0; bit < 64; bit++) {
		// Undo the shift and recover the shifted-out bit from the feedback and the other taps.
		uint64_t previous = seed >> 1;
		uint64_t high = (seed ^ (previous >> 61) ^ (previous >> 45) ^
				 (previous >> 37) ^ (previous >> 26) ^ (previous >> 14)) & 1u;
		seed = previous | (high << 63);
	}
	return seed;
}

uint64_t aes_iv64_next_reservation(uint64_t seed)
{
	// Reduce x^(64 * 1024) modulo the shared LFSR's characteristic polynomial.
	_Static_assert(AES_IV64_RESERVATION_STEPS == 1024, "update the LFSR jump when changing the reservation");
	uint64_t polynomial = UINT64_C(0xa2c911df17d89fe4);
	uint64_t result = 0;

	for (; polynomial; polynomial >>= 1) {
		if (polynomial & 1u)
			result ^= seed;
		seed = lfsr_step(seed);
	}
	return result;
}
