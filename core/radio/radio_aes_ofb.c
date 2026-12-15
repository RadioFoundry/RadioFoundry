// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include <string.h>
#include "radio/radio_aes_ofb.h"

static void refill(aes256_ofb_t *o)
{
	aes256Encrypt(&o->aes, o->state, o->state);	// OFB: each block is the encryption of the one before
	o->idx = 0;
}

void aes256_ofb_init(aes256_ofb_t *o, const uint8_t key[DMR_AES_KEY_BYTES], const uint8_t iv[16])
{
	aes256Init(&o->aes, key);
	memcpy(o->state, iv, sizeof(o->state));
	o->idx = 16;	// the first byte encrypts
}

void aes256_ofb_keystream(aes256_ofb_t *o, uint8_t *out, uint16_t n)
{
	for (uint16_t i = 0; i < n; i++) {
		if (o->idx == 16) {
			refill(o);
		}
		out[i] = o->state[o->idx++];
	}
}

void aes256_ofb_xor(aes256_ofb_t *o, const uint8_t *in, uint8_t *out, uint16_t n)
{
	for (uint16_t i = 0; i < n; i++) {
		if (o->idx == 16) {
			refill(o);
		}
		out[i] = in[i] ^ o->state[o->idx++];
	}
}

void aes256_ofb_skip(aes256_ofb_t *o, uint16_t n)
{
	for (uint16_t i = 0; i < n; i++) {
		if (o->idx == 16) {
			refill(o);
		}
		o->idx++;
	}
}
