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

static uint8_t sym_get(const uint8_t *p, uint16_t i)
{
	return (uint8_t)((p[i >> 2] >> (6u - 2u * (i & 3u))) & 3u);
}

// Feed a packed symbol stream in 36-byte/144-symbol HF6853 tap chunks, 30 ms per chunk (4800 sym/s).
// *now_io advances; ev_out keeps the last non-empty event.
static uint32_t feed_all(rt4d_vfo_detect_t *d, const uint8_t *all, uint16_t total,
			 uint32_t *now_io, uint32_t ms_per_chunk, rt4d_vfo_event_t *ev_out)
{
	uint32_t events = 0;
	uint16_t off = 0;

	while (off < total) {
		uint16_t n = (uint16_t)(total - off < 144u ? total - off : 144u);
		uint8_t chunk[36];
		memset(chunk, 0, sizeof(chunk));
		for (uint16_t i = 0; i < n; i++) {
			sym_put(chunk, i, sym_get(all, (uint16_t)(off + i)));
		}
		rt4d_vfo_event_t ev;
		uint32_t m = rt4d_vfo_detect_feed(d, chunk, n, *now_io, &ev);
		events |= m;
		if (m != 0u && ev_out != NULL) {
			*ev_out = ev;
		}
		*now_io += ms_per_chunk;
		off = (uint16_t)(off + n);
	}
	return events;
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


static void fill_random(uint8_t *buf, uint16_t nsyms)
{
	uint16_t bytes = (uint16_t)((nsyms + 3u) / 4u);
	for (uint16_t i = 0; i < bytes; i++) {
		buf[i] = next_byte();
	}
}

static void put_sync(uint8_t *buf, uint16_t start, uint32_t syms, uint64_t pat, unsigned errs)
{
	for (unsigned k = 0; k < syms; k++) {
		uint8_t d = (uint8_t)((pat >> (2u * (syms - 1u - k))) & 3u);
		if (k < errs) {
			d ^= 1u;
		}
		sym_put(buf, (uint16_t)(start + k), d);
	}
}

static int test_p25_and_nxdn(void)
{
	rt4d_vfo_detect_t d;
	rt4d_vfo_event_t ev;
	// P25 Phase 1: 24-symbol frame sync, confirm at 864 symbols (180 ms).
	static const uint64_t P25 = 0x5575F5FF77FFULL;
	const uint16_t p25_syms = 1000;
	uint32_t events = 0;
	rt4d_vfo_detect_init(&d, 0);
	uint8_t all[256];
	fill_random(all, p25_syms);
	put_sync(all, 100, 24, P25, 0);
	put_sync(all, 100 + 864, 24, P25, 0);
	events = 0;
	for (uint16_t off = 0; off < p25_syms; off += 144) {
		uint16_t n = (uint16_t)(p25_syms - off < 144 ? p25_syms - off : 144);
		uint8_t chunk[36];
		memset(chunk, 0, sizeof(chunk));
		for (uint16_t i = 0; i < n; i++) {
			uint8_t db = (uint8_t)((all[(off + i) >> 2] >> (6u - 2u * ((off + i) & 3u))) & 3u);
			sym_put(chunk, i, db);
		}
		events |= rt4d_vfo_detect_feed(&d, chunk, n, 1 + off / 5, &ev);
	}
	CHECK((events & RT4D_VFO_EV_LOCK) != 0 && ev.mode == RT4D_VFO_MODE_P25);
	CHECK(rt4d_vfo_detect_mode(&d) == RT4D_VFO_MODE_P25);

	// P25 4 symbol errors on second sync still locks; 5 rejects.
	for (unsigned errs = 4; errs <= 5; errs += 1) {
		uint8_t mixed[256];
		fill_random(mixed, p25_syms);
		put_sync(mixed, 100, 24, P25, 0);
		put_sync(mixed, 100 + 864, 24, P25, errs);
		rt4d_vfo_detect_init(&d, 0);
		events = 0;
		for (uint16_t off = 0; off < p25_syms; off += 144) {
			uint16_t n = (uint16_t)(p25_syms - off < 144 ? p25_syms - off : 144);
			uint8_t chunk[36];
			memset(chunk, 0, sizeof(chunk));
			for (uint16_t i = 0; i < n; i++) {
				uint8_t db = (uint8_t)((mixed[(off + i) >> 2] >> (6u - 2u * ((off + i) & 3u))) & 3u);
				sym_put(chunk, i, db);
			}
			events |= rt4d_vfo_detect_feed(&d, chunk, n, 1 + off / 5, &ev);
		}
		if (errs == 4) {
			CHECK((events & RT4D_VFO_EV_LOCK) != 0 && ev.sync_errors == 4);
		} else {
			CHECK(!rt4d_vfo_detect_locked(&d));
		}
	}

	// NXDN FSW 10 symbols: 3 frames at 192 symbols; works at 4800 and 2400.
	static const uint64_t NXDN = 0xCDF59ULL;
	for (unsigned ri = 0; ri < 2; ri++) {
		const uint32_t rate = ri == 0 ? 4800u : 2400u;
		const uint16_t total = 472;
		uint8_t nx[128];
		fill_random(nx, total);
		put_sync(nx, 40, 10, NXDN, 0);
		put_sync(nx, 40 + 192, 10, NXDN, 0);
		put_sync(nx, 40 + 384, 10, NXDN, 0);
		rt4d_vfo_detect_init_rate(&d, 0, rate);
		events = 0;
		for (uint16_t off = 0; off < total; off += 144) {
			uint16_t n = (uint16_t)(total - off < 144 ? total - off : 144);
			uint8_t chunk[36];
			memset(chunk, 0, sizeof(chunk));
			for (uint16_t i = 0; i < n; i++) {
				uint8_t db = (uint8_t)((nx[(off + i) >> 2] >> (6u - 2u * ((off + i) & 3u))) & 3u);
				sym_put(chunk, i, db);
			}
			events |= rt4d_vfo_detect_feed(&d, chunk, n, 1 + off, &ev);
		}
		CHECK((events & RT4D_VFO_EV_LOCK) != 0 && ev.mode == RT4D_VFO_MODE_NXDN);
		CHECK(rt4d_vfo_detect_mode(&d) == RT4D_VFO_MODE_NXDN);
	}

	// Noise at 2400 sym/s must not lock.
	rt4d_vfo_detect_init_rate(&d, 0, 2400u);
	for (unsigned k = 0; k < 300; k++) {
		uint8_t chunk[36];
		for (unsigned i = 0; i < 36; i++) {
			chunk[i] = next_byte();
		}
		CHECK(rt4d_vfo_detect_feed(&d, chunk, 144, k * 60u, &ev) == 0);
	}
	CHECK(!rt4d_vfo_detect_locked(&d));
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

static int test_ysf_detection(void)
{
	rt4d_vfo_detect_t d;
	rt4d_vfo_event_t ev;
	uint8_t all[1024];
	uint32_t now = 0;

	// 40-bit frame sync at 480-symbol (100 ms) spacing; two frames confirm.
	const uint64_t YSF = 0xD471C9634DULL;
	fill_random(all, 1200);
	put_sync(all, 100, 20, YSF, 0);
	put_sync(all, 580, 20, YSF, 0);
	put_sync(all, 1060, 20, YSF, 0);
	rt4d_vfo_detect_init(&d, 0);
	uint32_t events = feed_all(&d, all, 1200, &now, 30, &ev);
	CHECK((events & RT4D_VFO_EV_LOCK) != 0 && ev.mode == RT4D_VFO_MODE_YSF);
	CHECK(rt4d_vfo_detect_mode(&d) == RT4D_VFO_MODE_YSF);
	CHECK((events & RT4D_VFO_EV_SYNC) != 0);
	CHECK(ev.sync_errors == 0);

	// Four bit errors on the confirming sync lock; five reject.
	for (unsigned errs = 4; errs <= 5; errs++) {
		fill_random(all, 700);
		put_sync(all, 100, 20, YSF, 0);
		put_sync(all, 580, 20, YSF, errs);
		rt4d_vfo_detect_init(&d, 0);
		now = 0;
		events = feed_all(&d, all, 700, &now, 30, &ev);
		if (errs == 4) {
			CHECK((events & RT4D_VFO_EV_LOCK) != 0 && ev.mode == RT4D_VFO_MODE_YSF &&
			      ev.sync_errors == 4);
		} else {
			CHECK(!rt4d_vfo_detect_locked(&d));
		}
	}

	// Wrong spacing (485 symbols) does not confirm.
	fill_random(all, 700);
	put_sync(all, 100, 20, YSF, 0);
	put_sync(all, 585, 20, YSF, 0);
	rt4d_vfo_detect_init(&d, 0);
	now = 0;
	(void)feed_all(&d, all, 700, &now, 30, &ev);
	CHECK(!rt4d_vfo_detect_locked(&d));
	return 0;
}

static void m17_put_preamble(uint8_t *all, uint16_t start, uint16_t nsyms)
{
	for (uint16_t i = 0; i < nsyms; i++) {
		sym_put(all, (uint16_t)(start + i), (i & 1u) ? 3u : 1u);	// +3,-3 alternating
	}
}

static int test_m17_detection(void)
{
	rt4d_vfo_detect_t d;
	rt4d_vfo_event_t ev;
	uint8_t all[1024];
	uint32_t now = 0, events = 0;
	const uint16_t pre = 50;
	const uint16_t lsf = (uint16_t)(pre + 192);
	const uint16_t str = (uint16_t)(lsf + 192);
	const uint16_t str2 = (uint16_t)(str + 192);

	// Preamble (192 alternating outer symbols) + LSF sync + stream frames every 192 symbols.
	fill_random(all, 900);
	m17_put_preamble(all, pre, 192);
	put_sync(all, lsf, 8, 0x55F7ULL, 0);
	put_sync(all, str, 8, 0xFF5DULL, 0);
	put_sync(all, str2, 8, 0xFF5DULL, 0);
	rt4d_vfo_detect_init(&d, 10000);
	events = feed_all(&d, all, str2 + 8, &now, 30, &ev);
	CHECK((events & RT4D_VFO_EV_LOCK) != 0 && ev.mode == RT4D_VFO_MODE_M17);
	CHECK(rt4d_vfo_detect_mode(&d) == RT4D_VFO_MODE_M17);
	CHECK((events & RT4D_VFO_EV_SYNC) != 0);

	// Stream sync with one symbol error still locks; two errors reject.
	for (unsigned errs = 1; errs <= 2; errs++) {
		fill_random(all, 700);
		m17_put_preamble(all, pre, 192);
		put_sync(all, lsf, 8, 0x55F7ULL, 0);
		put_sync(all, str, 8, 0xFF5DULL, errs);
		rt4d_vfo_detect_init(&d, 0);
		now = 0;
		events = feed_all(&d, all, str + 8, &now, 30, &ev);
		CHECK((events & RT4D_VFO_EV_LOCK) != 0 ? errs == 1 : errs == 2);
	}

	// Bare stream syncs without the preamble/LSF signature must not lock (payload false positive).
	fill_random(all, 700);
	put_sync(all, 100, 8, 0xFF5DULL, 0);
	put_sync(all, 292, 8, 0xFF5DULL, 0);
	rt4d_vfo_detect_init(&d, 0);
	now = 0;
	events = feed_all(&d, all, 700, &now, 30, &ev);
	CHECK(events == 0u && !rt4d_vfo_detect_locked(&d));

	// LSF without a following frame sync does not lock.
	fill_random(all, 500);
	m17_put_preamble(all, pre, 192);
	put_sync(all, lsf, 8, 0x55F7ULL, 0);
	rt4d_vfo_detect_init(&d, 0);
	now = 0;
	(void)feed_all(&d, all, 500, &now, 30, &ev);
	CHECK(!rt4d_vfo_detect_locked(&d));
	return 0;
}

static void gmsk_put_bit(uint8_t *all, uint16_t pos, uint8_t bit, bool invert)
{
	// Protocol bit 1 -> positive deviation (dibit 01); bit 0 -> negative (dibit 11).
	// invert flips the mapping to exercise the detector's polarity handling.
	uint8_t positive = invert ? (uint8_t)!bit : bit;
	sym_put(all, pos, positive ? 1u : 3u);
}

static void gmsk_put_word(uint8_t *all, uint16_t pos, uint32_t word, uint8_t nbits, bool invert)
{
	for (uint8_t k = 0; k < nbits; k++) {
		gmsk_put_bit(all, (uint16_t)(pos + k), (uint8_t)((word >> (nbits - 1u - k)) & 1u), invert);
	}
}

static int test_dstar_detection(void)
{
	rt4d_vfo_detect_t d;
	rt4d_vfo_event_t ev;
	uint8_t all[2048];
	uint32_t now = 0;

	// JARL bit-sync preamble (64 alternating bits) + 15-bit frame sync 111011001010000.
	for (unsigned inv = 0; inv < 2; inv++) {
		fill_random(all, 320);
		uint16_t pos = 50;
		for (unsigned k = 0; k < 64u; k++) {
			gmsk_put_bit(all, (uint16_t)(pos + k), (uint8_t)((k & 1u) ? 0u : 1u), inv != 0u);
		}
		gmsk_put_word(all, (uint16_t)(pos + 64), 0x7650u, 15, inv != 0u);
		rt4d_vfo_detect_init(&d, 10000);
		now = 0;
		uint32_t events = feed_all(&d, all, 320, &now, 30, &ev);
		CHECK((events & RT4D_VFO_EV_LOCK) != 0 && ev.mode == RT4D_VFO_MODE_DSTAR);
		CHECK(rt4d_vfo_detect_mode(&d) == RT4D_VFO_MODE_DSTAR);
	}

	// Preamble alone, or preamble with a wrong frame sync, does not lock.
	fill_random(all, 200);
	for (unsigned k = 0; k < 64u; k++) {
		gmsk_put_bit(all, (uint16_t)(50 + k), (uint8_t)((k & 1u) ? 0u : 1u), false);
	}
	rt4d_vfo_detect_init(&d, 0);
	now = 0;
	(void)feed_all(&d, all, 200, &now, 30, &ev);
	CHECK(!rt4d_vfo_detect_locked(&d));

	fill_random(all, 200);
	for (unsigned k = 0; k < 64u; k++) {
		gmsk_put_bit(all, (uint16_t)(50 + k), (uint8_t)((k & 1u) ? 0u : 1u), false);
	}
	gmsk_put_word(all, 114, 0x1234u, 15, false);
	rt4d_vfo_detect_init(&d, 0);
	now = 0;
	(void)feed_all(&d, all, 200, &now, 30, &ev);
	CHECK(!rt4d_vfo_detect_locked(&d));

	// Resync words 2016 bits apart refresh the hold; one resync alone does not.
	const uint16_t total = 3200;
	const uint16_t rs1 = 700;
	const uint16_t rs2 = (uint16_t)(rs1 + RT4D_VFO_DSTAR_RESYNC_BITS);
	fill_random(all, total);
	for (unsigned k = 0; k < 64u; k++) {
		gmsk_put_bit(all, (uint16_t)(50 + k), (uint8_t)((k & 1u) ? 0u : 1u), false);
	}
	gmsk_put_word(all, 114, 0x7650u, 15, false);
	gmsk_put_word(all, rs1, 0x552D16u, 24, false);
	gmsk_put_word(all, rs2, 0x552D16u, 24, false);
	rt4d_vfo_detect_init(&d, 1000);
	now = 0;
	uint32_t sync_ms = 0, all_ms = 0;
	uint16_t off = 0;
	uint32_t events = 0;
	while (off < total) {
		uint16_t n = (uint16_t)(total - off < 144u ? total - off : 144u);
		uint8_t chunk[36];
		memset(chunk, 0, sizeof(chunk));
		for (uint16_t i = 0; i < n; i++) {
			sym_put(chunk, i, sym_get(all, (uint16_t)(off + i)));
		}
		rt4d_vfo_event_t e;
		uint32_t m = rt4d_vfo_detect_feed(&d, chunk, n, now, &e);
		events |= m;
		if ((m & RT4D_VFO_EV_LOCK) != 0u) {
			CHECK(e.mode == RT4D_VFO_MODE_DSTAR);
		}
		if ((m & RT4D_VFO_EV_SYNC) != 0u) {
			CHECK(e.mode == RT4D_VFO_MODE_DSTAR);
			sync_ms = now;
		}
		now += 30;
		all_ms = now;
		off = (uint16_t)(off + n);
	}
	CHECK((events & RT4D_VFO_EV_LOCK) != 0 && (events & RT4D_VFO_EV_SYNC) != 0);
	CHECK(sync_ms != 0 && sync_ms + 1000u > all_ms);
	CHECK(rt4d_vfo_detect_tick(&d, sync_ms + 999u, &ev) == 0);
	CHECK(rt4d_vfo_detect_tick(&d, sync_ms + 1000u, &ev) == RT4D_VFO_EV_REARM);
	CHECK(ev.mode == RT4D_VFO_MODE_DSTAR && ev.events == RT4D_VFO_EV_REARM);
	return 0;
}

int main(void)
{
	if (test_lock_spacing_144() || test_lock_spacing_288() || test_lone_sync_and_noise() ||
	    test_error_threshold() || test_rearm_and_reset() || test_p25_and_nxdn() ||
	    test_ysf_detection() || test_m17_detection() || test_dstar_detection()) {
		return 1;
	}
	printf("vfoDetectTest: ok\n");
	return 0;
}
