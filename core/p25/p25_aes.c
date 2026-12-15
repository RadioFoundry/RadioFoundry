// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include <string.h>
#include "p25_aes.h"

static uint64_t load_be64(const uint8_t b[8])
{
	uint64_t v = 0;
	for (unsigned i = 0; i < 8; i++) {
		v = (v << 8) | b[i];
	}
	return v;
}

static void store_be64(uint8_t b[8], uint64_t v)
{
	for (unsigned i = 0; i < 8; i++) {
		b[7 - i] = (uint8_t)v;
		v >>= 8;
	}
}

// P(x) = x^64 + x^62 + x^46 + x^38 + x^27 + x^15 + 1, one step per round
static uint64_t lfsr64(uint64_t s)
{
	for (unsigned i = 0; i < 64; i++) {
		uint64_t fb = ((s >> 63) ^ (s >> 61) ^ (s >> 45) ^ (s >> 37) ^ (s >> 26) ^ (s >> 14)) & 1u;
		s = (s << 1) | fb;
	}
	return s;
}

void p25_aes_iv(const uint8_t mi[9], uint8_t iv[16])
{
	memcpy(iv, mi, 8);
	store_be64(iv + 8, lfsr64(load_be64(mi)));
}

void p25_aes_start(p25_aes_t *a, const uint8_t key[32], const uint8_t mi[9])
{
	memcpy(a->key, key, sizeof(a->key));
	memcpy(a->mi, mi, sizeof(a->mi));
}

void p25_aes_frame(const p25_aes_t *a, uint8_t index, uint8_t imbe[P25_AES_FRAME_BYTES])
{
	if (index >= P25_AES_LDU_FRAMES) {
		return;
	}
	uint8_t iv[16];
	p25_aes_iv(a->mi, iv);
	aes256_ofb_t ofb;
	aes256_ofb_init(&ofb, a->key, iv);
	aes256_ofb_skip(&ofb, (uint16_t)(index * P25_AES_FRAME_BYTES));
	aes256_ofb_xor(&ofb, imbe, imbe, P25_AES_FRAME_BYTES);
}
