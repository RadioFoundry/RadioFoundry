// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// P25 Phase 1 AES-256 voice (ALGID 0x84): the message indicator expanded to the AES IV and the keystream over
// the 88-bit IMBE frames. The IV expansion follows TIA-102.AAAD's 64-bit LFSR and is isolated in one function.
#ifndef RFOUNDRY_P25_AES_H
#define RFOUNDRY_P25_AES_H

#include <stdint.h>
#include <stdbool.h>
#include "radio/radio_aes_ofb.h"

#define P25_AES_ALGID		0x84u	// AES-256
#define P25_AES_FRAME_BYTES	11u	// 88-bit IMBE voice frame
#define P25_AES_LDU_FRAMES	9u

typedef struct {
	uint8_t key[32];
	uint8_t mi[9];		// the LDU2's message indicator
} p25_aes_t;

// The 72-bit MI's first 64 bits and their 64 LFSR steps, as the 128-bit IV
void p25_aes_iv(const uint8_t mi[9], uint8_t iv[16]);
// Start (or re-key) an LDU with the key and the MI its LDU2 carried
void p25_aes_start(p25_aes_t *a, const uint8_t key[32], const uint8_t mi[9]);
// XOR the keystream over one frame of the LDU (index 0..8). Each frame starts from the LDU's own stream, so a
// lost frame does not shift the rest
void p25_aes_frame(const p25_aes_t *a, uint8_t index, uint8_t imbe[P25_AES_FRAME_BYTES]);

#endif
