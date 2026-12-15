// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AES-256 in OFB mode as a keystream generator (FIPS-197 + SP 800-38A 6.4), shared by the protocol
// wrappers (P25 ALGID 0x84, NXDN cipher type 3). The cipher is dmrAes.c's; this is the mode around it.
#ifndef RFOUNDRY_RADIO_AES_OFB_H
#define RFOUNDRY_RADIO_AES_OFB_H

#include <stdint.h>
#include "dmr/dmrAes.h"

typedef struct {
	aes256_ctx_t aes;
	uint8_t state[16];	// the feedback register; its encryption is the next block of keystream
	uint8_t idx;		// bytes of state already used, 16 means "encrypt on the next byte"
} aes256_ofb_t;

void aes256_ofb_init(aes256_ofb_t *o, const uint8_t key[DMR_AES_KEY_BYTES], const uint8_t iv[16]);
// n bytes of keystream into out
void aes256_ofb_keystream(aes256_ofb_t *o, uint8_t *out, uint16_t n);
// XOR n bytes of keystream over in into out (in may equal out)
void aes256_ofb_xor(aes256_ofb_t *o, const uint8_t *in, uint8_t *out, uint16_t n);
// Advance the keystream n bytes without using it
void aes256_ofb_skip(aes256_ofb_t *o, uint16_t n);

#endif
