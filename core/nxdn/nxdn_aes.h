// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#ifndef RFOUNDRY_NXDN_AES_H
#define RFOUNDRY_NXDN_AES_H

#include <stdbool.h>
#include <stdint.h>
#include "crypto/aes256.h"
#include "crypto/aes_iv64.h"

// Initial TX seeds are reserved in groups of this many consecutive IVs.
#define NXDN_AES_RESERVATION AES_IV64_RESERVATION_STEPS

typedef struct {
	const aes256_ctx_t *key;
	uint8_t block[AES256_BLOCK_BYTES];
	uint16_t position;
} nxdn_ofb_t;

uint64_t nxdn_aes_read_seed(const uint8_t wire[8]);
void nxdn_aes_write_seed(uint8_t wire[8], uint64_t seed);
void nxdn_aes_start(nxdn_ofb_t *ofb, const aes256_ctx_t *key, uint64_t seed);
bool nxdn_aes_voice(nxdn_ofb_t *ofb, uint8_t frame, uint8_t slot, uint8_t ehr[9]);
// XOR successive byte-aligned spans from one packet's OFB session.
void nxdn_aes_data(nxdn_ofb_t *ofb, uint8_t *bytes, uint16_t length);

#endif
