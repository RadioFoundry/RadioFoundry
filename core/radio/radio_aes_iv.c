// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
#include "radio/radio_aes_iv.h"
#if SETTINGS_AES_IV_SEED
#include "board.h"
#include "crypto/aes_iv64.h"

enum { RESERVED_CALLS = 8 };
#define SEED_TAG	UINT32_C(0x41455349)	// "AESI": keeps the first block apart from any other use of the UID

static uint64_t next, end, pending;
static uint64_t reservation[RESERVED_CALLS];
static uint8_t left;

void radio_aes_iv_start(uint64_t saved)
{
	next = end = saved;
	pending = 0;
	left = 0;
}

static void put64(uint8_t *p, uint64_t v)
{
	for (int i = 7; i >= 0; i--) {
		p[i] = (uint8_t)v;
		v >>= 8;
	}
}

static uint64_t get64(const uint8_t *p)
{
	uint64_t v = 0;

	for (int i = 0; i < 8; i++)
		v = v << 8 | p[i];
	return v;
}

// A radio with no seed saved starts at a place on the sequence no other radio picks: its UID and the time, encrypted
// with the transmit key
static uint64_t initial_seed(uint32_t now_ms, radio_aes_iv_key_t key_of)
{
	uint8_t key[AES256_KEY_BYTES];
	hal_chip_t chip;

	if (!board.system || !board.system->chip || !board.system->chip(&chip) ||
	    !(chip.uid[0] | chip.uid[1] | chip.uid[2]))
		return 0;
	if (!key_of(key)) {
		aes256Wipe(key, sizeof key);
		return 0;
	}
	uint8_t block[AES256_BLOCK_BYTES];
	aes256_ctx_t schedule;

	put64(block, (uint64_t)(chip.uid[0] ^ SEED_TAG) << 32 | chip.uid[1]);
	put64(block + 8, (uint64_t)chip.uid[2] << 32 | now_ms);
	aes256Init(&schedule, key);
	aes256Encrypt(&schedule, block, block);
	uint64_t seed = get64(block);

	aes256Wipe(&schedule, sizeof schedule);
	aes256Wipe(key, sizeof key);
	aes256Wipe(block, sizeof block);
	return seed;
}

static void persist(uint64_t seed, uint32_t now_ms)
{
	settings_t *st = settings_begin();
	st->aes_iv_seed_hi = (uint32_t)(seed >> 32);
	st->aes_iv_seed_lo = (uint32_t)seed;
	settings_end(now_ms);
}

void radio_aes_iv_poll(uint32_t now_ms, radio_aes_iv_key_t key)
{
	uint64_t stored = (uint64_t)SETTINGS_FIELD(aes_iv_seed_hi) << 32 | SETTINGS_FIELD(aes_iv_seed_lo);

	if (pending) {
		if (stored != pending)
			persist(pending, now_ms);
		else if (settings_aes_iv_seed_is_saved(pending)) {
			end = pending;
			pending = 0;
			left = RESERVED_CALLS;
		}
		return;
	}
	if (end && stored != end) {
		persist(end, now_ms);
		return;
	}
	if (left || key == NULL)
		return;
	if (!next)
		next = initial_seed(now_ms, key);
	if (!next)
		return;
	uint64_t seed = next;

	// Reserve whole calls up front. After a power cut skip the entire saved reservation.
	for (unsigned call = RESERVED_CALLS; call > 0; call--) {
		reservation[call - 1] = seed;
		seed = aes_iv64_next_reservation(seed);
	}
	next = pending = seed;
	persist(seed, now_ms);
}

bool radio_aes_iv_ready(void)
{
	return left && settings_aes_iv_seed_is_saved(end);
}

uint64_t radio_aes_iv_take(void)
{
	return radio_aes_iv_ready() ? reservation[--left] : 0;
}
#endif
