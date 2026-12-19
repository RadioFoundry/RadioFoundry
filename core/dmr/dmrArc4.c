// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * DMR voice encryption with ARC4 (docs/spec/dmr-voice.md 5.2). RC4 is the published key scheduling and output
 * algorithm; the DMRA keystream layout and the MI sequence were worked out on the bench from on-air captures (no other
 * implementation's source was used).
 */

#include "dmr/dmrArc4.h"

uint32_t dmrArc4MiNext(uint32_t w)
{
	for (int i = 0; i < 32; i++) {
		uint32_t t = w & 0x8000000Au;

		t ^= t >> 16;
		t ^= t >> 8;
		t ^= t >> 4;
		t ^= t >> 2;
		t ^= t >> 1;
		w = (w << 1) | (t & 1u);
	}
	return w;
}

uint32_t dmrArc4Mi(uint32_t mi, uint32_t sf)
{
	for (uint32_t n = 0; n < sf; n++)
		mi = dmrArc4MiNext(mi);
	return mi;
}

void dmrArc4BurstKeystream(uint8_t s[256], const uint8_t key[DMR_ARC4_KEY_BYTES], uint32_t sf_mi,
			   uint8_t voice_index, uint8_t ks[DMR_ARC4_BURST_KS_BYTES])
{
	const uint8_t k[DMR_ARC4_KEY_BYTES + 4] = { key[0], key[1], key[2], key[3], key[4],
						    (uint8_t)(sf_mi >> 24), (uint8_t)(sf_mi >> 16),
						    (uint8_t)(sf_mi >> 8), (uint8_t)sf_mi };
	unsigned i, j = 0;

	for (i = 0; i < 256; i++)
		s[i] = (uint8_t)i;
	for (i = 0; i < 256; i++) {
		uint8_t t = s[i];

		j = (j + t + k[i % sizeof k]) & 255u;
		s[i] = s[j];
		s[j] = t;
	}

	unsigned from = DMR_ARC4_SKIP_BYTES + (unsigned)(voice_index % 6) * DMR_ARC4_BURST_KS_BYTES;
	unsigned to = from + DMR_ARC4_BURST_KS_BYTES;

	i = j = 0;
	for (unsigned n = 0; n < to; n++) {
		i = (i + 1) & 255u;
		uint8_t t = s[i];

		j = (j + t) & 255u;
		s[i] = s[j];
		s[j] = t;
		if (n >= from)
			ks[n - from] = s[(uint8_t)(s[i] + s[j])];
	}
	// Through a volatile pointer: a wipe the compiler can't drop as a dead store
	volatile uint8_t *v = s;

	for (i = 0; i < 256; i++)
		v[i] = 0;
}
