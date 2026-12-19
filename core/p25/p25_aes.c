// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// P25 AES-256 voice encryption, written from TIA-102.AAAD-B (3, 4, 5, Annex C) and checked against its examples
#include "config.h"
#if CONFIG_P25_AES
#include <string.h>
#include "p25/p25_aes.h"
#include "crypto/aes_iv64.h"

uint64_t p25_aes_mi_next(uint64_t mi)
{
	return aes_iv64_next_seed(mi);
}

uint64_t p25_aes_mi_prev(uint64_t mi)
{
	return aes_iv64_prev_seed(mi);
}

static void put64(uint8_t *p, uint64_t v)
{
	for (int i = 7; i >= 0; i--) {
		p[i] = (uint8_t)v;
		v >>= 8;
	}
}

void p25_aes_mi_put(uint8_t out[9], uint64_t mi)
{
	put64(out, mi);
	out[8] = 0;	// reserved for longer indicators (6.1)
}

uint64_t p25_aes_mi_get(const uint8_t in[9])
{
	uint64_t mi = 0;

	for (int i = 0; i < 8; i++)
		mi = mi << 8 | in[i];
	return mi;
}

void p25_aes_superframe(p25_aes_sf_t *s, const aes256_ctx_t *aes, uint64_t mi, bool tdma)
{
	unsigned octets = tdma ? P25_AES_TDMA_OCTETS : P25_AES_FDMA_OCTETS;
	uint8_t block[AES256_BLOCK_BYTES];

	// The input register: the MI expanded to 128 bits by 64 more shifts, so it is the MI and then the next (4.2)
	put64(block, mi);
	put64(block + 8, p25_aes_mi_next(mi));
	// OFB: each block is the encryption of the one before. The first is not used (4.3, step 5.1)
	aes256Encrypt(aes, block, block);
	for (unsigned at = 0; at < octets; at += AES256_BLOCK_BYTES) {
		unsigned n = octets - at < AES256_BLOCK_BYTES ? octets - at : AES256_BLOCK_BYTES;

		aes256Encrypt(aes, block, block);
		memcpy(&s->ks[at], block, n);
	}
	memset(block, 0, sizeof block);
	s->mi = mi;
	s->ready = true;
}

void p25_aes_sf_clear(p25_aes_sf_t *s)
{
	volatile uint8_t *p = (volatile uint8_t *)s;

	for (unsigned i = 0; i < sizeof(*s); i++)
		p[i] = 0;
}

unsigned p25_aes_voice_octet(bool ldu2, uint8_t n)
{
	// LDU1: reserved 0-2, link control 3-10, frames 1-8 at 11, low speed data 99-100, frame 9 at 101.
	// LDU2: frames 10-17 at 112, low speed data 200-201, frame 18 at 202 (tables 5-5 and 5-6)
	unsigned base = ldu2 ? 112u : 11u;

	return n < 8 ? base + 11u * n : base + 88u + 2u;
}

bool p25_aes_xor(const p25_aes_sf_t *s, unsigned at, uint8_t *buf, unsigned len)
{
	if (!s || !s->ready || !buf || at + len > P25_AES_FDMA_OCTETS)
		return false;
	for (unsigned i = 0; i < len; i++)
		buf[i] ^= s->ks[at + i];
	return true;
}
#endif
