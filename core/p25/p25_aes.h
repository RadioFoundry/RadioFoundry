// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * P25 AES-256 voice encryption (TIA-102.AAAD-B, algorithm ID 0x84; docs/spec/p25-aes.md), the keystream layer.
 *
 * Each superframe (Phase 1: LDU1 and LDU2, 360 ms; Phase 2: 18 voice frames, 360 ms) is encrypted from its own
 * 64-bit message indicator (MI). The header carries the first one; each LDU2 (Phase 2: the encryption sync of the
 * voice bursts) carries the next superframe's, which is the MI LFSR 64 shifts on (crypto/aes_iv64.h). The 128-bit
 * AES input is the MI followed by the next MI; AES-256 in OFB mode from it gives the keystream, whose first block is
 * discarded. The rest is XORed octet by octet onto the superframe's plain text in a fixed order (p25_aes_*_octet).
 *
 * No RTOS calls, no allocation.
 */
#ifndef RFOUNDRY_P25_AES_H
#define RFOUNDRY_P25_AES_H

#include <stdbool.h>
#include <stdint.h>
#include "../crypto/aes256.h"
#include "../crypto/aes_iv64.h"

#define P25_ALGID_AES256	0x84
#define P25_AES_KEY_BYTES	AES256_KEY_BYTES

// Plain text octets per superframe: Phase 1 has 3 reserved, 8 of link control, 18 IMBE frames of 11 and 4 of low
// speed data; Phase 2 has 18 AMBE half-rate frames of 7 (49 bits, the last octet's 7 low bits unused)
#define P25_AES_FDMA_OCTETS	213u
#define P25_AES_TDMA_OCTETS	126u
#define P25_AES_TDMA_FRAME	7u

// The message indicator after and before mi (64 shifts of the LFSR). A late entry at an LDU2 goes back one
uint64_t p25_aes_mi_next(uint64_t mi);
uint64_t p25_aes_mi_prev(uint64_t mi);

// The 9 MI octets of a header or LDU2 from the 64-bit value (the ninth is reserved, 0) and back. An MI of zero is a
// clear call's: never valid for encryption
void p25_aes_mi_put(uint8_t out[9], uint64_t mi);
uint64_t p25_aes_mi_get(const uint8_t in[9]);

// One superframe's keystream, made once its MI is known
typedef struct {
	uint8_t ks[P25_AES_FDMA_OCTETS];	// Phase 2 uses the first P25_AES_TDMA_OCTETS
	uint64_t mi;
	bool ready;
} p25_aes_sf_t;

void p25_aes_superframe(p25_aes_sf_t *s, const aes256_ctx_t *aes, uint64_t mi, bool tdma);
void p25_aes_sf_clear(p25_aes_sf_t *s);

// Phase 1 plain text positions (0-based octets of the superframe, TIA-102.AAAD-B 5.3): the first of an LDU's voice
// frame n (0..8), of its two low speed data octets, and of the link control's last 8 octets (LDU1 only)
#define P25_AES_LC_OCTET	3u
unsigned p25_aes_voice_octet(bool ldu2, uint8_t n);
static inline unsigned p25_aes_lsd_octet(bool ldu2) { return ldu2 ? 200u : 99u; }

// XOR the keystream from octet `at` onto len octets. Encrypts and decrypts. False, untouched: no keystream, or a
// range past the superframe's
bool p25_aes_xor(const p25_aes_sf_t *s, unsigned at, uint8_t *buf, unsigned len);

#endif
