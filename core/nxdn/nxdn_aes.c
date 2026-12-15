// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include <string.h>
#include "nxdn_aes.h"
#include "dmr/ambe/ambeFec.h"

static uint64_t load_be64(const uint8_t b[8])
{
	uint64_t v = 0;
	for (unsigned i = 0; i < 8; i++) {
		v = (v << 8) | b[i];
	}
	return v;
}

static uint64_t lfsr64(uint64_t s)
{
	for (unsigned i = 0; i < 64; i++) {
		uint64_t fb = ((s >> 63) ^ (s >> 61) ^ (s >> 45) ^ (s >> 37) ^ (s >> 26) ^ (s >> 14)) & 1u;
		s = (s << 1) | fb;
	}
	return s;
}

static void iv128(const uint8_t iv64[8], uint8_t iv[16])
{
	memcpy(iv, iv64, 8);
	uint64_t s = lfsr64(load_be64(iv64));
	for (unsigned i = 0; i < 8; i++) {
		iv[15 - i] = (uint8_t)s;
		s >>= 8;
	}
}

void nxdn_aes_start(nxdn_aes_t *a, const uint8_t key[32], const uint8_t iv64[8])
{
	memcpy(a->key, key, sizeof(a->key));
	memcpy(a->iv, iv64, sizeof(a->iv));
}

bool nxdn_aes_vch(nxdn_aes_t *a, uint8_t frame, uint8_t vch, uint8_t ehr[9])
{
	uint8_t bits[AMBE_PARAM_BITS];
	ambe_fec_result_t result;

	if (frame > 3 || vch > 3) {
		return false;
	}
	ambeFecDecode(ehr, bits, &result);
	if (result.c0_failed) {
		return false;
	}
	// The superframe's frames take 49 bits each from one stream: this frame starts at its own offset
	uint8_t iv[16];
	iv128(a->iv, iv);
	aes256_ofb_t ofb;
	aes256_ofb_init(&ofb, a->key, iv);
	uint16_t skip = (uint16_t)((frame * 4u + vch) * NXDN_AES_BITS);
	aes256_ofb_skip(&ofb, (uint16_t)(skip / 8u));
	uint8_t buf = 0;
	uint8_t left = (uint8_t)(8u - skip % 8u);
	if (left != 8u) {
		aes256_ofb_keystream(&ofb, &buf, 1);
		buf <<= skip % 8u;
	}
	for (unsigned i = 0; i < NXDN_AES_BITS; i++) {
		if (left == 0) {
			aes256_ofb_keystream(&ofb, &buf, 1);
			left = 8;
		}
		bits[i] ^= (uint8_t)((buf >> 7) & 1u);
		buf <<= 1;
		left--;
	}
	ambeFecEncode(bits, ehr);
	return true;
}
