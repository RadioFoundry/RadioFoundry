// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host test for the RT-4D VFO DMR sync detector / re-arm state machine.
#include <stdio.h>
#include <string.h>
#include "vfo_detect.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

static const uint64_t VOICE_SYNC = 0x755FD7DF75F7ULL;	// BS voice, slot 1 variant
static const uint64_t DATA_SYNC = 0xDFF57D75DF5DULL;	// BS data variant

static void sym_put(uint8_t *p, uint16_t i, uint8_t d)
{
	unsigned sh = 6u - 2u * (i & 3u);
	p[i >> 2] = (uint8_t)((p[i >> 2] & ~(3u << sh)) | ((d & 3u) << sh));
}

static uint32_t lfsr = 0x12345678u;
static uint8_t next_byte(void)
{
	lfsr ^= lfsr << 13;
	lfsr ^= lfsr >> 17;
	lfsr ^= lfsr << 5;
	return (uint8_t)lfsr;
}

// One 144-symbol/30 ms slot chunk, random payload and optionally a DMR sync
// starting at symbol 54 (ends at symbol 78). flips = bit errors injected into
// the first `flips` sync symbols (one low bit each, distinct symbols).
static void make_slot(uint8_t *chunk, bool sync, uint64_t pattern, unsigned flips)
{
	memset(chunk, 0, 36);
	for (unsigned i = 0; i < 36; i++) {
		chunk[i] = next_byte();
	}
	if (!sync) {
		return;
	}
	for (unsigned k = 0; k < 24; k++) {
		uint8_t d = (uint8_t)((pattern >> (46u - 2u * k)) & 3u);
		if (k < flips) {
			d ^= 1u;	// one bit error in this dibit
		}
		sym_put(chunk, (uint16_t)(54u + k), d);
	}
}

static int test_lock_spacing_144(void)
{
	rt4d_vfo_detect_t d;
	rt4d_vfo_event_t ev;
	uint8_t chunk[36];

	rt4d_vfo_detect_init(&d, 0);
	CHECK(rt4d_vfo_detect_mode(&d) == RT4D_VFO_MODE_NONE);
	make_slot(chunk, true, VOICE_SYNC, 0);
	CHECK(rt4d_vfo_detect_feed(&d, chunk, 144, 100, &ev) == 0);
	CHECK(rt4d_vfo_detect_mode(&d) == RT4D_VFO_MODE_NONE);
	make_slot(chunk, true, DATA_SYNC, 0);	// different DMR variant still confirms
	CHECK(rt4d_vfo_detect_feed(&d, chunk, 144, 130, &ev) == RT4D_VFO_EV_LOCK);
	CHECK(ev.events == RT4D_VFO_EV_LOCK && ev.mode == RT4D_VFO_MODE_DMR);
	CHECK(rt4d_vfo_detect_locked(&d));
	return 0;
}

static int test_lock_spacing_288(void)
{
	rt4d_vfo_detect_t d;
	rt4d_vfo_event_t ev;
	uint8_t chunk[36];

	rt4d_vfo_detect_init(&d, 0);
	make_slot(chunk, true, VOICE_SYNC, 0);
	CHECK(rt4d_vfo_detect_feed(&d, chunk, 144, 1, &ev) == 0);
	make_slot(chunk, false, 0, 0);	// other slot silent
	CHECK(rt4d_vfo_detect_feed(&d, chunk, 144, 31, &ev) == 0);
	CHECK(!rt4d_vfo_detect_locked(&d));
	make_slot(chunk, true, VOICE_SYNC, 0);
	CHECK(rt4d_vfo_detect_feed(&d, chunk, 144, 61, &ev) == RT4D_VFO_EV_LOCK);
	CHECK(ev.mode == RT4D_VFO_MODE_DMR);
	return 0;
}

static int test_lone_sync_and_noise(void)
{
	rt4d_vfo_detect_t d;
	rt4d_vfo_event_t ev;
	uint8_t chunk[36];

	rt4d_vfo_detect_init(&d, 0);
	make_slot(chunk, true, VOICE_SYNC, 0);
	CHECK(rt4d_vfo_detect_feed(&d, chunk, 144, 1, &ev) == 0);
	for (unsigned k = 0; k < 40; k++) {
		make_slot(chunk, false, 0, 0);
		CHECK(rt4d_vfo_detect_feed(&d, chunk, 144, 31u + 30u * k, &ev) == 0);
	}
	CHECK(!rt4d_vfo_detect_locked(&d));

	rt4d_vfo_detect_init(&d, 0);
	lfsr = 0xA5A5F00Du;
	for (unsigned k = 0; k < 700; k++) {	// 100,800 noise symbols
		for (unsigned i = 0; i < 36; i++) {
			chunk[i] = next_byte();
		}
		CHECK(rt4d_vfo_detect_feed(&d, chunk, 144, k * 30u, &ev) == 0);
	}
	CHECK(!rt4d_vfo_detect_locked(&d));
	return 0;
}

static int test_error_threshold(void)
{
	rt4d_vfo_detect_t d;
	rt4d_vfo_event_t ev;
	uint8_t chunk[36];

	// Four bit errors on the confirming sync still locks.
	rt4d_vfo_detect_init(&d, 0);
	make_slot(chunk, true, VOICE_SYNC, 0);
	CHECK(rt4d_vfo_detect_feed(&d, chunk, 144, 1, &ev) == 0);
	make_slot(chunk, true, VOICE_SYNC, 4);
	CHECK(rt4d_vfo_detect_feed(&d, chunk, 144, 31, &ev) == RT4D_VFO_EV_LOCK);
	CHECK(ev.sync_errors == 4);

	// Five bit errors exceed the limit: no confirmation.
	rt4d_vfo_detect_init(&d, 0);
	make_slot(chunk, true, VOICE_SYNC, 0);
	CHECK(rt4d_vfo_detect_feed(&d, chunk, 144, 1, &ev) == 0);
	make_slot(chunk, true, VOICE_SYNC, 5);
	CHECK(rt4d_vfo_detect_feed(&d, chunk, 144, 31, &ev) == 0);
	CHECK(!rt4d_vfo_detect_locked(&d));
	return 0;
}

static int test_rearm_and_reset(void)
{
	rt4d_vfo_detect_t d;
	rt4d_vfo_event_t ev;
	uint8_t chunk[36];

	rt4d_vfo_detect_init(&d, 10000);
	make_slot(chunk, true, VOICE_SYNC, 0);
	(void)rt4d_vfo_detect_feed(&d, chunk, 144, 100, &ev);
	(void)rt4d_vfo_detect_feed(&d, chunk, 144, 130, &ev);
	CHECK(rt4d_vfo_detect_locked(&d));
	CHECK(rt4d_vfo_detect_tick(&d, 1029, &ev) == 0);	// 10,029 - 130 < 10,000
	// A sync inside the hold refreshes the timer.
	CHECK((rt4d_vfo_detect_feed(&d, chunk, 144, 200, &ev) & RT4D_VFO_EV_SYNC) != 0);
	CHECK(rt4d_vfo_detect_tick(&d, 10199, &ev) == 0);	// 10,199 - 200 < 10,000
	CHECK(rt4d_vfo_detect_tick(&d, 10200, &ev) == RT4D_VFO_EV_REARM);
	CHECK(ev.mode == RT4D_VFO_MODE_DMR && ev.events == RT4D_VFO_EV_REARM);
	CHECK(!rt4d_vfo_detect_locked(&d));
	CHECK(rt4d_vfo_detect_tick(&d, 12000, &ev) == 0);

	// Re-acquire, then a manual retune resets immediately and needs two new syncs.
	CHECK(rt4d_vfo_detect_feed(&d, chunk, 144, 12010, &ev) == 0);
	CHECK(rt4d_vfo_detect_feed(&d, chunk, 144, 12040, &ev) == RT4D_VFO_EV_LOCK);
	rt4d_vfo_detect_reset(&d);
	CHECK(!rt4d_vfo_detect_locked(&d));
	CHECK(rt4d_vfo_detect_feed(&d, chunk, 144, 12070, &ev) == 0);
	CHECK(!rt4d_vfo_detect_locked(&d));
	return 0;
}

int main(void)
{
	if (test_lock_spacing_144() || test_lock_spacing_288() || test_lone_sync_and_noise() ||
	    test_error_threshold() || test_rearm_and_reset()) {
		return 1;
	}
	printf("vfoDetectTest: ok\n");
	return 0;
}
