// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// NXDN AES-256 voice (cipher type 3): the 64-bit IV expanded as P25's is, and the keystream over the 49
// vocoder bits inside an EHR VCH frame, at the same bit positions the 15-bit scrambler uses.
#ifndef RFOUNDRY_NXDN_AES_H
#define RFOUNDRY_NXDN_AES_H

#include <stdint.h>
#include <stdbool.h>
#include "radio/radio_aes_ofb.h"

#define NXDN_AES_BITS	49u

typedef struct {
	uint8_t key[32];
	uint8_t iv[8];	// the call's 64-bit IV, as the SACCH delivered it
} nxdn_aes_t;

void nxdn_aes_start(nxdn_aes_t *a, const uint8_t key[32], const uint8_t iv64[8]);
// XOR the keystream over the frame's 49 vocoder bits around its FEC, as nxdn_scramble_vch does. frame and
// vch are the superframe's positions (0..3); false for an uncorrectable frame or a bad position
bool nxdn_aes_vch(nxdn_aes_t *a, uint8_t frame, uint8_t vch, uint8_t ehr[9]);

#endif
