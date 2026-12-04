// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * DMR voice encryption with ARC4 (CONFIG_DMR_AES): the DMRA "enhanced privacy" scheme (algorithm ID 0x21) as other
 * radios send it, measured on air, docs/spec/dmr-voice.md 5.2. A 40-bit key, interoperability only: a 40-bit key is
 * found by exhaustive search, so this is not protection against a determined listener.
 *
 * Superframe s of a call has its own 32-bit MI: the PI header's for s = 0, then 32 steps of an LFSR per superframe.
 * The RC4 key is the 5 key bytes followed by that MI (most significant octet first). The first 256 keystream bytes
 * are skipped, then each of the superframe's 18 vocoder frames takes 7 bytes, of which the first 49 bits (MSB first)
 * are XORed onto the frame's 49 AMBE+2 parameter bits, as with AES (dmrAes.h).
 *
 * No RTOS calls, no allocation, no state: the caller lends the 256-byte RC4 state (scratch, wiped after use).
 */
#ifndef RFOUNDRY_DMRARC4_H
#define RFOUNDRY_DMRARC4_H

#include <stdint.h>

#define DMR_ARC4_ALG			0x21	// PI header algorithm ID
#define DMR_ARC4_KEY_BYTES		5
#define DMR_ARC4_SKIP_BYTES		256	// keystream bytes skipped at the start of each superframe
#define DMR_ARC4_FRAME_KS_BYTES		7	// keystream bytes a frame takes (49 bits used)
#define DMR_ARC4_BURST_KS_BYTES		(3 * DMR_ARC4_FRAME_KS_BYTES)	// 21

// The MI of the next superframe: 32 steps of the LFSR (shift left, the new LSB is the parity of state & 0x8000000A)
uint32_t dmrArc4MiNext(uint32_t w);
// The MI of superframe sf (0 = the one after the PI header) of a call whose PI header carried mi
uint32_t dmrArc4Mi(uint32_t mi, uint32_t sf);
// The keystream of voice burst voice_index (0..5 = A..F) of the superframe whose MI is sf_mi: its 3 frames' 7 bytes
// each. s is scratch for the RC4 state, left wiped
void dmrArc4BurstKeystream(uint8_t s[256], const uint8_t key[DMR_ARC4_KEY_BYTES], uint32_t sf_mi,
			   uint8_t voice_index, uint8_t ks[DMR_ARC4_BURST_KS_BYTES]);

#endif
