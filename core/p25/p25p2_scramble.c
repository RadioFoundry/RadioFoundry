// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// P25 Phase 2 scrambling (BBAC-1 7.2.5, p25p2.h, docs/spec/p25-phase2.md).
#include "../config.h"
#if CONFIG_P25_PHASE2	// the whole file
#include "p25p2.h"

#define SEED_MASK	((1ull << P25P2_SEED_BITS) - 1)
// The external-feedback form (figure 7-2): the register shifts toward bit 43, which is the output, and bit 0 takes
// the sum of bits 43, 33, 19, 14, 8 and 3
#define TAPS		((1ull << 43) | (1ull << 33) | (1ull << 19) | (1ull << 14) | (1ull << 8) | (1ull << 3))

uint64_t p25p2_seed(uint32_t wacn, uint16_t sysid, uint16_t cc)
{
	uint64_t s = ((uint64_t)(wacn & 0xFFFFF) << 24) | ((uint64_t)(sysid & 0xFFF) << 12) | (cc & 0xFFF);

	return s ? s : SEED_MASK;
}

uint8_t p25p2_lfsr_next(uint64_t *state)
{
	uint64_t s = *state;
	uint64_t t = s & TAPS;
	uint8_t out = (uint8_t)((s >> 43) & 1);

	// Parity of the taps
	t ^= t >> 32;
	t ^= t >> 16;
	t ^= t >> 8;
	t ^= t >> 4;
	t ^= t >> 2;
	t ^= t >> 1;
	*state = ((s << 1) | (t & 1)) & SEED_MASK;
	return out;
}

// Bits that are not scrambled (but still use their place in the sequence): the ISCH, the DUID and a FACCH's sync
static bool clear_bit(uint16_t j, bool sync)
{
	uint16_t sym = j >> 1;

	return sym < P25P2_ISCH_SYMS || sym >= P25P2_BURST_SYMS - P25P2_ISCH_SYMS || sym == 10 || sym == 47 ||
	       sym == 132 || sym == 169 || (sync && sym >= 79 && sym <= 99);
}

void p25p2_scramble(uint8_t burst[P25P2_BURST_BYTES], uint64_t seed, uint8_t pos, bool sync)
{
	uint64_t s = seed & SEED_MASK;

	for (uint16_t i = 0; i < (uint16_t)(pos % P25P2_SF_BURSTS) * P25P2_BURST_BITS; i++)
		p25p2_lfsr_next(&s);
	for (uint16_t j = 0; j < P25P2_BURST_BITS; j++) {
		uint8_t b = p25p2_lfsr_next(&s);

		if (b && !clear_bit(j, sync))
			burst[j >> 3] ^= (uint8_t)(0x80u >> (j & 7));
	}
}

#endif
