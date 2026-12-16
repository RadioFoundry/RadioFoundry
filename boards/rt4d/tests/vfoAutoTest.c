// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host test for the RT-4D VFO auto-detect handoff controller (vfo_auto.c).
#include <stdio.h>
#include <string.h>

#include "vfo_auto.h"
#include "mode/mode_profile.h"
#include "mode/mode_profile.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

static const uint64_t DMR_SYNC = 0x755FD7DF75F7ULL;
static const uint64_t P25_SYNC = 0x5575F5FF77FFULL;
static const uint64_t NXDN_SYNC = 0xCDF59ULL;

static uint32_t lfsr = 0x12345678u;
static uint8_t next_byte(void)
{
	lfsr ^= lfsr << 13;
	lfsr ^= lfsr >> 17;
	lfsr ^= lfsr << 5;
	return (uint8_t)lfsr;
}

static void sym_put(uint8_t *p, uint16_t i, uint8_t d)
{
	unsigned sh = 6u - 2u * (i & 3u);
	p[i >> 2] = (uint8_t)((p[i >> 2] & ~(3u << sh)) | ((d & 3u) << sh));
}

static uint8_t sym_get(const uint8_t *p, uint16_t i)
{
	return (uint8_t)((p[i >> 2] >> (6u - 2u * (i & 3u))) & 3u);
}

static void make_slot(uint8_t chunk[36], bool sync, unsigned flips)
{
	for (unsigned i = 0; i < 36; i++) {
		chunk[i] = next_byte();
	}
	if (!sync) {
		return;
	}
	for (unsigned k = 0; k < 24; k++) {
		uint8_t d = (uint8_t)((DMR_SYNC >> (46u - 2u * k)) & 3u);
		if (k < flips) {
			d ^= 1u;
		}
		sym_put(chunk, (uint16_t)(54u + k), d);
	}
}

static void stream_fill(uint8_t *s, uint16_t nsyms)
{
	uint16_t bytes = (uint16_t)((nsyms + 3u) / 4u);
	for (uint16_t i = 0; i < bytes; i++) {
		s[i] = next_byte();
	}
}

static void stream_put_sync(uint8_t *s, uint16_t start, unsigned syms, uint64_t pat)
{
	for (unsigned k = 0; k < syms; k++) {
		sym_put(s, (uint16_t)(start + k), (uint8_t)((pat >> (2u * (syms - 1u - k))) & 3u));
	}
}

// Extract nsyms packed symbols starting at absolute symbol offset off into a fresh chunk.
static void stream_chunk(const uint8_t *s, uint16_t off, uint16_t nsyms, uint8_t out[36])
{
	memset(out, 0, 36);
	for (uint16_t i = 0; i < nsyms; i++) {
		sym_put(out, i, sym_get(s, (uint16_t)(off + i)));
	}
}

// Fake board seam: records callbacks in order and keeps the state a test checks.
typedef struct {
	int calls[64];
	int ncalls;
	int start_cal_count, stop_cal_count;
	int enter_dmr_count, leave_dmr_count;
	int enter_p25_count, enter_nxdn_count, leave_digital_count;
	int fm_on_count, fm_off_count;
	bool fm_on;
	bool enter_dmr_ok, enter_p25_ok, enter_nxdn_ok;
	uint32_t hz, rate;
	rt4d_vfo_dmr_hint_t hint;
} fake_t;

enum { C_START_CAL, C_STOP_CAL, C_ENTER_DMR, C_LEAVE_DMR, C_ENTER_P25, C_ENTER_NXDN,
       C_LEAVE_DIGITAL, C_FM_ON, C_FM_OFF };

static void rec(fake_t *f, int c)
{
	if (f->ncalls < (int)(sizeof(f->calls) / sizeof(f->calls[0]))) {
		f->calls[f->ncalls++] = c;
	}
}

static bool f_start_cal(void *ctx)
{
	fake_t *f = ctx;
	f->start_cal_count++;
	rec(f, C_START_CAL);
	return true;
}

static void f_stop_cal(void *ctx)
{
	fake_t *f = ctx;
	f->stop_cal_count++;
	rec(f, C_STOP_CAL);
}

static bool f_enter_dmr(uint32_t hz, const rt4d_vfo_dmr_hint_t *hint, void *ctx)
{
	fake_t *f = ctx;
	f->enter_dmr_count++;
	f->hz = hz;
	f->hint = *hint;
	rec(f, C_ENTER_DMR);
	return f->enter_dmr_ok;
}

static void f_leave_dmr(void *ctx)
{
	fake_t *f = ctx;
	f->leave_dmr_count++;
	rec(f, C_LEAVE_DMR);
}

static bool f_enter_p25(uint32_t hz, uint32_t rate, void *ctx)
{
	fake_t *f = ctx;
	f->enter_p25_count++;
	f->hz = hz;
	f->rate = rate;
	rec(f, C_ENTER_P25);
	return f->enter_p25_ok;
}

static bool f_enter_nxdn(uint32_t hz, uint32_t rate, void *ctx)
{
	fake_t *f = ctx;
	f->enter_nxdn_count++;
	f->hz = hz;
	f->rate = rate;
	rec(f, C_ENTER_NXDN);
	return f->enter_nxdn_ok;
}

static void f_leave_digital(void *ctx)
{
	fake_t *f = ctx;
	f->leave_digital_count++;
	rec(f, C_LEAVE_DIGITAL);
}

static void f_fm(bool on, void *ctx)
{
	fake_t *f = ctx;
	f->fm_on = on;
	if (on) {
		f->fm_on_count++;
		rec(f, C_FM_ON);
	} else {
		f->fm_off_count++;
		rec(f, C_FM_OFF);
	}
}

static rt4d_vfo_auto_ops_t ops_for(fake_t *f)
{
	f->enter_dmr_ok = f->enter_p25_ok = f->enter_nxdn_ok = true;
	rt4d_vfo_auto_ops_t ops = {
		.start_cal_rx = f_start_cal,
		.stop_cal_rx = f_stop_cal,
		.enter_dmr = f_enter_dmr,
		.leave_dmr = f_leave_dmr,
		.enter_p25 = f_enter_p25,
		.enter_nxdn = f_enter_nxdn,
		.leave_digital = f_leave_digital,
		.fm_listen = f_fm,
	};
	return ops;
}

static int test_dmr_handoff_hold_and_rearm(void)
{
	fake_t f = {0};
	rt4d_vfo_auto_ops_t ops = ops_for(&f);
	rt4d_vfo_auto_config_t cfg = {
		.hold_ms = 10000,
		.dwell_ms = 2000,
		.dmr = { .cc = 7, .slot = 2, .talkgroup = 91 },
	};
	rt4d_vfo_auto_t a;
	rt4d_vfo_auto_event_t ev;
	uint8_t chunk[36];

	CHECK(rt4d_vfo_auto_init(&a, &ops, &f, &cfg));
	CHECK(rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_ACQUIRE);
	CHECK(!rt4d_vfo_auto_locked(&a));
	CHECK(rt4d_vfo_auto_mode(&a) == RT4D_VFO_MODE_NONE);
	CHECK(rt4d_vfo_auto_tune(&a, 433500000u, 1000, &ev) == RT4D_VFO_AUTO_EV_RETUNE);
	CHECK(ev.hz == 433500000u && f.start_cal_count == 1 && !f.fm_on);
	CHECK(rt4d_vfo_auto_hz(&a) == 433500000u);

	// One sync is a candidate only; the second slot's sync confirms and hands off.
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 1030, &ev) == 0);
	CHECK(rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_ACQUIRE && f.enter_dmr_count == 0);
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 1060, &ev) == RT4D_VFO_AUTO_EV_LOCK_DMR);
	CHECK(ev.mode == RT4D_VFO_MODE_DMR && ev.events == RT4D_VFO_AUTO_EV_LOCK_DMR);
	CHECK(rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_LOCK_DMR);
	CHECK(rt4d_vfo_auto_locked(&a) && rt4d_vfo_auto_mode(&a) == RT4D_VFO_MODE_DMR);
	CHECK(f.enter_dmr_count == 1 && f.hz == 433500000u);
	CHECK(f.hint.cc == 7 && f.hint.slot == 2 && f.hint.talkgroup == 91);
	// Calibration stream must stop before stock DMR entry.
	CHECK(f.stop_cal_count == 1 && f.ncalls >= 3);
	CHECK(f.calls[f.ncalls - 2] == C_STOP_CAL && f.calls[f.ncalls - 1] == C_ENTER_DMR);
	CHECK(!f.fm_on && !rt4d_vfo_auto_fm_fallback(&a));

	// While stock DMR is active the calibration symbol stream is not fed.
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 1100, &ev) == 0);
	CHECK(f.enter_dmr_count == 1);

	// Hold expires 10 s after lock; call activity refreshes it.
	CHECK(rt4d_vfo_auto_tick(&a, 11059, &ev) == 0);
	rt4d_vfo_auto_activity(&a, 5000);
	CHECK(rt4d_vfo_auto_tick(&a, 14999, &ev) == 0);
	CHECK(rt4d_vfo_auto_locked(&a));
	CHECK(rt4d_vfo_auto_tick(&a, 15000, &ev) == RT4D_VFO_AUTO_EV_REARM);
	CHECK(ev.mode == RT4D_VFO_MODE_DMR && ev.events == RT4D_VFO_AUTO_EV_REARM);
	CHECK(rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_ACQUIRE);
	CHECK(!rt4d_vfo_auto_locked(&a) && !f.fm_on);
	CHECK(f.leave_dmr_count == 1 && f.start_cal_count == 2);

	// Re-armed detector needs two fresh syncs; FM fallback restarts its dwell.
	CHECK(rt4d_vfo_auto_tick(&a, 16999, &ev) == 0);
	CHECK(!f.fm_on);
	CHECK(rt4d_vfo_auto_tick(&a, 17000, &ev) == RT4D_VFO_AUTO_EV_FM_FALLBACK);
	CHECK(f.fm_on && rt4d_vfo_auto_fm_fallback(&a));
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 17100, &ev) == 0);
	CHECK(f.enter_dmr_count == 1);
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 17130, &ev) == RT4D_VFO_AUTO_EV_LOCK_DMR);
	CHECK(f.enter_dmr_count == 2 && !f.fm_on && !rt4d_vfo_auto_fm_fallback(&a));
	return 0;
}

static int test_fm_fallback_dwell(void)
{
	fake_t f = {0};
	rt4d_vfo_auto_ops_t ops = ops_for(&f);
	rt4d_vfo_auto_config_t cfg = { .hold_ms = 1000, .dwell_ms = 200 };
	rt4d_vfo_auto_t a;
	rt4d_vfo_auto_event_t ev;
	uint8_t chunk[36];

	CHECK(rt4d_vfo_auto_init(&a, &ops, &f, &cfg));
	CHECK(rt4d_vfo_auto_tune(&a, 145500000u, 0, &ev) == RT4D_VFO_AUTO_EV_RETUNE);
	CHECK(!f.fm_on);
	CHECK(rt4d_vfo_auto_tick(&a, 199, &ev) == 0 && !f.fm_on);
	CHECK(rt4d_vfo_auto_tick(&a, 200, &ev) == RT4D_VFO_AUTO_EV_FM_FALLBACK);
	CHECK(ev.mode == RT4D_VFO_MODE_NONE && f.fm_on && f.fm_on_count == 1);
	CHECK(rt4d_vfo_auto_tick(&a, 500, &ev) == 0 && f.fm_on_count == 1);

	// A digital lock while FM fallback is online switches analog FM off.
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 530, &ev) == 0);
	CHECK(!rt4d_vfo_auto_locked(&a) && f.fm_on);
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 560, &ev) == RT4D_VFO_AUTO_EV_LOCK_DMR);
	CHECK(f.fm_on_count == 1 && f.fm_off_count >= 2 && f.fm_on == false);
	CHECK(f.calls[f.ncalls - 2] == C_STOP_CAL && f.calls[f.ncalls - 1] == C_ENTER_DMR);
	return 0;
}

static int test_handoff_failure_restarts_cal_and_detector(void)
{
	fake_t f = {0};
	rt4d_vfo_auto_ops_t ops = ops_for(&f);
	rt4d_vfo_auto_config_t cfg = { .hold_ms = 1000, .dwell_ms = 100 };
	rt4d_vfo_auto_t a;
	rt4d_vfo_auto_event_t ev;
	uint8_t chunk[36];

	CHECK(rt4d_vfo_auto_init(&a, &ops, &f, &cfg));
	CHECK(rt4d_vfo_auto_tune(&a, 433500000u, 0, &ev) == RT4D_VFO_AUTO_EV_RETUNE);
	f.enter_dmr_ok = false;
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 30, &ev) == 0);
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 60, &ev) == RT4D_VFO_AUTO_EV_HANDOFF_FAIL);
	CHECK(ev.mode == RT4D_VFO_MODE_NONE && ev.events == RT4D_VFO_AUTO_EV_HANDOFF_FAIL);
	CHECK(rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_ACQUIRE && !rt4d_vfo_auto_locked(&a));
	CHECK(f.stop_cal_count == 1 && f.start_cal_count == 2);
	CHECK(f.calls[f.ncalls - 2] == C_START_CAL && f.calls[f.ncalls - 1] == C_FM_OFF);
	CHECK(f.leave_dmr_count == 0 && !f.fm_on);

	// Failed handoff reset the detector: a single sync cannot immediately retry.
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 90, &ev) == 0 && f.enter_dmr_count == 1);
	f.enter_dmr_ok = true;
	make_slot(chunk, true, 0);
	// The candidate from 90 confirms at 120 only if handoff succeeds now.
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 120, &ev) == RT4D_VFO_AUTO_EV_LOCK_DMR);
	CHECK(f.enter_dmr_count == 2 && rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_LOCK_DMR);
	return 0;
}

static int test_p25_keeps_stream_and_refreshes_hold(void)
{
	fake_t f = {0};
	rt4d_vfo_auto_ops_t ops = ops_for(&f);
	rt4d_vfo_auto_config_t cfg = { .hold_ms = 1000, .dwell_ms = 500 };
	rt4d_vfo_auto_t a;
	rt4d_vfo_auto_event_t ev;
	uint8_t stream[512];
	uint8_t chunk[36];

	const uint16_t total = 2000;
	stream_fill(stream, total);
	stream_put_sync(stream, 100, 24, P25_SYNC);
	stream_put_sync(stream, 100 + 864, 24, P25_SYNC);
	stream_put_sync(stream, 100 + 1728, 24, P25_SYNC);

	CHECK(rt4d_vfo_auto_init(&a, &ops, &f, &cfg));
	CHECK(rt4d_vfo_auto_tune(&a, 155520000u, 0, &ev) == RT4D_VFO_AUTO_EV_RETUNE);
	uint32_t lock_ev = 0, sync_ev = 0, lock_now = 0, sync_now = 0;
	for (uint16_t off = 0; off < total; off += 144) {
		uint16_t n = (uint16_t)(total - off < 144 ? total - off : 144);
		stream_chunk(stream, off, n, chunk);
		uint32_t now = 1u + off / 5u;
		uint32_t m = rt4d_vfo_auto_feed(&a, chunk, n, now, &ev);
		if ((m & RT4D_VFO_AUTO_EV_LOCK_P25) != 0 && lock_ev == 0) {
			lock_ev = m;
			lock_now = now;
		}
		if ((m & RT4D_VFO_AUTO_EV_SYNC) != 0) {
			sync_ev |= m;
			sync_now = now;
		}
	}
	CHECK(lock_ev == RT4D_VFO_AUTO_EV_LOCK_P25 && lock_now == 173u);
	CHECK(sync_ev != 0 && sync_now == 346u);
	CHECK(rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_LOCK_P25);
	CHECK(rt4d_vfo_auto_mode(&a) == RT4D_VFO_MODE_P25);
	CHECK(f.enter_p25_count == 1 && f.hz == 155520000u && f.rate == 4800u);
	CHECK(f.stop_cal_count == 0);	// P25 keeps the calibration symbol stream running
	CHECK(f.leave_digital_count == 0);
	CHECK(!f.fm_on);

	// Hold counts from the refreshed sync, not the original lock.
	CHECK(rt4d_vfo_auto_tick(&a, 1345, &ev) == 0);
	CHECK(rt4d_vfo_auto_tick(&a, 1346, &ev) == RT4D_VFO_AUTO_EV_REARM);
	CHECK(ev.mode == RT4D_VFO_MODE_P25 && ev.events == RT4D_VFO_AUTO_EV_REARM);
	CHECK(f.leave_digital_count == 1 && f.start_cal_count == 2);
	CHECK(rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_ACQUIRE && !rt4d_vfo_auto_locked(&a));
	return 0;
}

static int test_nxdn2400_and_air_handoff_failure(void)
{
	fake_t f = {0};
	rt4d_vfo_auto_ops_t ops = ops_for(&f);
	rt4d_vfo_auto_config_t cfg = { .hold_ms = 500, .dwell_ms = 100, .rate_hz = 2400u };
	rt4d_vfo_auto_t a;
	rt4d_vfo_auto_event_t ev;
	uint8_t stream[256];
	uint8_t chunk[36];

	const uint16_t total = 600;
	stream_fill(stream, total);
	stream_put_sync(stream, 40, 10, NXDN_SYNC);
	stream_put_sync(stream, 40 + 192, 10, NXDN_SYNC);
	stream_put_sync(stream, 40 + 384, 10, NXDN_SYNC);
	CHECK(rt4d_vfo_auto_init(&a, &ops, &f, &cfg));
	CHECK(rt4d_vfo_auto_tune(&a, 446000000u, 0, &ev) == RT4D_VFO_AUTO_EV_RETUNE);

	uint32_t lock_ev = 0;
	for (uint16_t off = 0; off < total; off += 144) {
		uint16_t n = (uint16_t)(total - off < 144 ? total - off : 144);
		stream_chunk(stream, off, n, chunk);
		uint32_t m = rt4d_vfo_auto_feed(&a, chunk, n, 1u + off, &ev);
		if ((m & RT4D_VFO_AUTO_EV_LOCK_NXDN) != 0) {
			lock_ev = m;
		}
	}
	CHECK(lock_ev == RT4D_VFO_AUTO_EV_LOCK_NXDN);
	CHECK(rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_LOCK_NXDN);
	CHECK(rt4d_vfo_auto_mode(&a) == RT4D_VFO_MODE_NXDN);
	CHECK(f.enter_nxdn_count == 1 && f.hz == 446000000u && f.rate == 2400u);
	CHECK(f.enter_p25_count == 0 && f.enter_dmr_count == 0 && f.stop_cal_count == 0);

	// Air handoff failure keeps calibration running, mutes FM and resets the detector.
	fake_t g = {0};
	rt4d_vfo_auto_ops_t gops = ops_for(&g);
	rt4d_vfo_auto_config_t gcfg = { .hold_ms = 500, .dwell_ms = 100, .rate_hz = 4800u };
	rt4d_vfo_auto_t b;
	stream_fill(stream, 1000);
	stream_put_sync(stream, 100, 24, P25_SYNC);
	stream_put_sync(stream, 100 + 864, 24, P25_SYNC);
	CHECK(rt4d_vfo_auto_init(&b, &gops, &g, &gcfg));
	CHECK(rt4d_vfo_auto_tune(&b, 155520000u, 0, &ev) == RT4D_VFO_AUTO_EV_RETUNE);
	g.enter_p25_ok = false;
	uint32_t fail_ev = 0;
	for (uint16_t off = 0; off < 1000 && fail_ev == 0; off += 144) {
		uint16_t n = (uint16_t)(1000 - off < 144 ? 1000 - off : 144);
		stream_chunk(stream, off, n, chunk);
		uint32_t m = rt4d_vfo_auto_feed(&b, chunk, n, 1u + off / 5u, &ev);
		if ((m & RT4D_VFO_AUTO_EV_HANDOFF_FAIL) != 0) {
			fail_ev = m;
		}
	}
	CHECK(fail_ev == RT4D_VFO_AUTO_EV_HANDOFF_FAIL);
	CHECK(g.enter_p25_count == 1 && g.stop_cal_count == 0 && g.start_cal_count == 1);
	CHECK(rt4d_vfo_auto_state(&b) == RT4D_VFO_AUTO_ACQUIRE && !g.fm_on);
	return 0;
}

static int test_manual_retune_resets_immediately(void)
{
	fake_t f = {0};
	rt4d_vfo_auto_ops_t ops = ops_for(&f);
	rt4d_vfo_auto_config_t cfg = { .hold_ms = 1000, .dwell_ms = 300 };
	rt4d_vfo_auto_t a;
	rt4d_vfo_auto_event_t ev;
	uint8_t chunk[36];

	CHECK(rt4d_vfo_auto_init(&a, &ops, &f, &cfg));
	CHECK(rt4d_vfo_auto_tune(&a, 433500000u, 0, &ev) == RT4D_VFO_AUTO_EV_RETUNE);
	// One candidate then a retune: the candidate must not carry across the tune.
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 30, &ev) == 0);
	CHECK(rt4d_vfo_auto_tune(&a, 446000000u, 40, &ev) == RT4D_VFO_AUTO_EV_RETUNE);
	CHECK(ev.hz == 446000000u && rt4d_vfo_auto_hz(&a) == 446000000u);
	CHECK(f.start_cal_count == 2 && f.enter_dmr_count == 0);
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 70, &ev) == 0);
	CHECK(f.enter_dmr_count == 0);

	// Lock, then manual retune drops the lock and needs two fresh syncs at the new frequency.
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 100, &ev) == RT4D_VFO_AUTO_EV_LOCK_DMR);
	CHECK(f.enter_dmr_count == 1 && f.hz == 446000000u);
	CHECK(rt4d_vfo_auto_tune(&a, 145500000u, 200, &ev) == RT4D_VFO_AUTO_EV_RETUNE);
	CHECK(f.leave_dmr_count == 1 && f.leave_digital_count == 0);
	CHECK(rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_ACQUIRE && !rt4d_vfo_auto_locked(&a));
	CHECK(ev.hz == 145500000u && ev.mode == RT4D_VFO_MODE_NONE);
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 230, &ev) == 0);
	CHECK(f.enter_dmr_count == 1);
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 260, &ev) == RT4D_VFO_AUTO_EV_LOCK_DMR);
	CHECK(f.enter_dmr_count == 2 && f.hz == 145500000u);
	return 0;
}

static int test_noise_and_analog_do_not_lock(void)
{
	fake_t f = {0};
	rt4d_vfo_auto_ops_t ops = ops_for(&f);
	rt4d_vfo_auto_config_t cfg = { .hold_ms = 1000, .dwell_ms = 300 };
	rt4d_vfo_auto_t a;
	rt4d_vfo_auto_event_t ev;
	uint8_t chunk[36];

	CHECK(rt4d_vfo_auto_init(&a, &ops, &f, &cfg));
	CHECK(rt4d_vfo_auto_tune(&a, 145500000u, 0, &ev) == RT4D_VFO_AUTO_EV_RETUNE);
	uint32_t events = 0;
	for (unsigned k = 0; k < 300; k++) {
		make_slot(chunk, false, 0);
		events |= rt4d_vfo_auto_feed(&a, chunk, 144, 30u * k, &ev);
		events |= rt4d_vfo_auto_tick(&a, 30u * k, &ev);
		CHECK(f.enter_dmr_count == 0 && f.enter_p25_count == 0 && f.enter_nxdn_count == 0);
	}
	CHECK((events & RT4D_VFO_AUTO_EV_FM_FALLBACK) != 0);
	CHECK(f.fm_on && rt4d_vfo_auto_fm_fallback(&a));
	CHECK(rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_ACQUIRE && !rt4d_vfo_auto_locked(&a));
	CHECK(f.stop_cal_count == 0 && f.start_cal_count == 1);

	// Stop while locked leaves the digital engine and calibration stream.
	make_slot(chunk, true, 0);
	(void)rt4d_vfo_auto_feed(&a, chunk, 144, 9000, &ev);
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 9030, &ev) == RT4D_VFO_AUTO_EV_LOCK_DMR);
	rt4d_vfo_auto_stop(&a);
	CHECK(!rt4d_vfo_auto_locked(&a) && f.leave_dmr_count == 1 && f.stop_cal_count == 2);
	CHECK(rt4d_vfo_auto_tick(&a, 20000, &ev) == 0);
	return 0;
}

static int test_profile_policy(void)
{
	fake_t f = {0};
	rt4d_vfo_auto_ops_t ops = ops_for(&f);
	rt4d_vfo_auto_config_t cfg = { .hold_ms = 1000, .dwell_ms = 300, .profile = MODE_PROFILE_RADIO1 };
	rt4d_vfo_auto_t a;
	rt4d_vfo_auto_event_t ev;
	uint8_t stream[256];
	uint8_t chunk[36];
	const uint16_t total = 720;
	const uint64_t YSF_SYNC = 0xD471C9634DULL;

	// Radio 1 ignores extended detections and keeps the FM fallback dwell running.
	CHECK(rt4d_vfo_auto_init(&a, &ops, &f, &cfg));
	CHECK(rt4d_vfo_auto_profile(&a) == MODE_PROFILE_RADIO1);
	CHECK(rt4d_vfo_auto_tune(&a, 145550000u, 0, &ev) == RT4D_VFO_AUTO_EV_RETUNE);
	stream_fill(stream, total);
	stream_put_sync(stream, 100, 20, YSF_SYNC);
	stream_put_sync(stream, 580, 20, YSF_SYNC);
	uint32_t events = 0;
	for (uint16_t off = 0; off < total; off += 144) {
		uint16_t n = (uint16_t)(total - off < 144 ? total - off : 144);
		stream_chunk(stream, off, n, chunk);
		events |= rt4d_vfo_auto_feed(&a, chunk, n, 30u * (uint32_t)(off / 144u), &ev);
	}
	CHECK((events & (RT4D_VFO_AUTO_EV_DETECT | RT4D_VFO_AUTO_EV_LOCK_DMR)) == 0u);
	CHECK(rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_ACQUIRE && !rt4d_vfo_auto_locked(&a));
	CHECK(f.enter_dmr_count == 0 && f.enter_p25_count == 0 && f.enter_nxdn_count == 0);
	CHECK(f.stop_cal_count == 0 && f.start_cal_count == 1);
	CHECK(rt4d_vfo_auto_tick(&a, 300, &ev) == RT4D_VFO_AUTO_EV_FM_FALLBACK);
	CHECK(f.fm_on && rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_ACQUIRE);

	// Switch to Radio 2: leaves the FM fallback muted, re-acquires, ignores DMR, detects YSF.
	CHECK(rt4d_vfo_auto_set_profile(&a, MODE_PROFILE_RADIO2, 400, &ev) == RT4D_VFO_AUTO_EV_PROFILE);
	CHECK(ev.mode == RT4D_VFO_MODE_NONE && rt4d_vfo_auto_profile(&a) == MODE_PROFILE_RADIO2);
	CHECK(rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_ACQUIRE && !f.fm_on);
	CHECK(rt4d_vfo_auto_set_profile(&a, MODE_PROFILE_RADIO2, 410, &ev) == 0u);
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 430, &ev) == 0);
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 460, &ev) == 0);
	CHECK(f.enter_dmr_count == 0 && rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_ACQUIRE);

	stream_fill(stream, total);
	stream_put_sync(stream, 100, 20, YSF_SYNC);
	stream_put_sync(stream, 580, 20, YSF_SYNC);
	uint32_t detect = 0;
	uint8_t detect_mode = 0;
	CHECK(rt4d_vfo_auto_tune(&a, 145550000u, 1000, &ev) == RT4D_VFO_AUTO_EV_RETUNE);
	for (uint16_t off = 0; off < total; off += 144) {
		uint16_t n = (uint16_t)(total - off < 144 ? total - off : 144);
		stream_chunk(stream, off, n, chunk);
		uint32_t m = rt4d_vfo_auto_feed(&a, chunk, n, 1000u + 30u * (uint32_t)(off / 144u), &ev);
		if ((m & RT4D_VFO_AUTO_EV_DETECT) != 0u) {
			detect = m;
			detect_mode = ev.mode;
		}
	}
	CHECK(detect == RT4D_VFO_AUTO_EV_DETECT && detect_mode == RT4D_VFO_MODE_YSF);
	CHECK(rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_DETECTED);

	// Switching to Radio 1 while DETECTED re-arms without restarting the already-running stream.
	CHECK(rt4d_vfo_auto_set_profile(&a, MODE_PROFILE_RADIO1, 1500, &ev) == RT4D_VFO_AUTO_EV_PROFILE);
	CHECK(rt4d_vfo_auto_profile(&a) == MODE_PROFILE_RADIO1 && rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_ACQUIRE);
	CHECK(f.stop_cal_count == 0 && f.start_cal_count == 2);	// tune() restarted once after the Radio 2 switch
	CHECK(rt4d_vfo_auto_mode(&a) == RT4D_VFO_MODE_NONE);

	// Invalid values normalize to AUTO, which allows both classes; same profile is a no-op.
	CHECK(rt4d_vfo_auto_set_profile(&a, 0xEEu, 1600, &ev) == RT4D_VFO_AUTO_EV_PROFILE);
	CHECK(rt4d_vfo_auto_profile(&a) == MODE_PROFILE_AUTO);
	CHECK(rt4d_vfo_auto_set_profile(&a, 0xEEu, 1610, &ev) == 0u);
	return 0;
}

static int test_profile_switch_releases_lock(void)
{
	fake_t f = {0};
	rt4d_vfo_auto_ops_t ops = ops_for(&f);
	rt4d_vfo_auto_config_t cfg = { .hold_ms = 1000, .dwell_ms = 300 };
	rt4d_vfo_auto_t a;
	rt4d_vfo_auto_event_t ev;
	uint8_t chunk[36];

	CHECK(rt4d_vfo_auto_init(&a, &ops, &f, &cfg));
	CHECK(rt4d_vfo_auto_profile(&a) == MODE_PROFILE_AUTO);
	CHECK(rt4d_vfo_auto_tune(&a, 433500000u, 0, &ev) == RT4D_VFO_AUTO_EV_RETUNE);
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 30, &ev) == 0);
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 60, &ev) == RT4D_VFO_AUTO_EV_LOCK_DMR);
	CHECK(rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_LOCK_DMR && f.enter_dmr_count == 1);
	CHECK(f.stop_cal_count == 1 && f.start_cal_count == 1);

	// Auto -> Radio 2 while stock DMR is locked: leave DMR, restart calibration, re-acquire.
	CHECK(rt4d_vfo_auto_set_profile(&a, MODE_PROFILE_RADIO2, 70, &ev) == RT4D_VFO_AUTO_EV_PROFILE);
	CHECK(ev.mode == RT4D_VFO_MODE_DMR && rt4d_vfo_auto_profile(&a) == MODE_PROFILE_RADIO2);
	CHECK(f.leave_dmr_count == 1 && f.stop_cal_count == 1 && f.start_cal_count == 2);
	CHECK(rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_ACQUIRE && !rt4d_vfo_auto_locked(&a));

	// Back to AUTO while in Radio 2 re-acquires with all classes allowed.
	CHECK(rt4d_vfo_auto_set_profile(&a, MODE_PROFILE_AUTO, 80, &ev) == RT4D_VFO_AUTO_EV_PROFILE);
	CHECK(rt4d_vfo_auto_profile(&a) == MODE_PROFILE_AUTO && rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_ACQUIRE);
	CHECK(f.leave_dmr_count == 1 && f.start_cal_count == 2);
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 110, &ev) == 0);
	make_slot(chunk, true, 0);
	CHECK(rt4d_vfo_auto_feed(&a, chunk, 144, 140, &ev) == RT4D_VFO_AUTO_EV_LOCK_DMR);
	CHECK(f.enter_dmr_count == 2);
	return 0;
}

static int test_extended_detection_does_not_swap(void)
{
	fake_t f = {0};
	rt4d_vfo_auto_ops_t ops = ops_for(&f);
	rt4d_vfo_auto_config_t cfg = { .hold_ms = 1000, .dwell_ms = 300 };
	rt4d_vfo_auto_t a;
	rt4d_vfo_auto_event_t ev;
	uint8_t stream[256];
	uint8_t chunk[36];
	const uint16_t total = 720;
	const uint64_t YSF_SYNC = 0xD471C9634DULL;

	stream_fill(stream, total);
	stream_put_sync(stream, 100, 20, YSF_SYNC);
	stream_put_sync(stream, 580, 20, YSF_SYNC);
	CHECK(rt4d_vfo_auto_init(&a, &ops, &f, &cfg));
	CHECK(rt4d_vfo_auto_tune(&a, 433500000u, 1000, &ev) == RT4D_VFO_AUTO_EV_RETUNE);
	uint32_t detect = 0, detect_ms = 0;
	uint8_t detect_mode = 0;
	for (uint16_t off = 0; off < total; off += 144) {
		uint16_t n = (uint16_t)(total - off < 144 ? total - off : 144);
		stream_chunk(stream, off, n, chunk);
		uint32_t now = 1000u + 30u * (uint32_t)(off / 144u);
		uint32_t m = rt4d_vfo_auto_feed(&a, chunk, n, now, &ev);
		if ((m & RT4D_VFO_AUTO_EV_DETECT) != 0u) {
			detect = m;
			detect_ms = now;
			detect_mode = ev.mode;
		}
	}
	CHECK(detect == RT4D_VFO_AUTO_EV_DETECT && detect_mode == RT4D_VFO_MODE_YSF);
	CHECK(detect_ms == 1120u);
	CHECK(rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_DETECTED);
	CHECK(rt4d_vfo_auto_mode(&a) == RT4D_VFO_MODE_YSF);
	// No handoff: DMR/P25/NXDN entry callbacks untouched, calibration stream stays running.
	CHECK(f.enter_dmr_count == 0 && f.enter_p25_count == 0 && f.enter_nxdn_count == 0);
	CHECK(f.stop_cal_count == 0 && f.start_cal_count == 1);
	CHECK(!f.fm_on && f.fm_on_count == 0 && f.fm_off_count >= 1);

	// While a prompt is pending (DETECTED) the normal FM-fallback dwell does not fire.
	CHECK(rt4d_vfo_auto_tick(&a, 1400, &ev) == 0);
	CHECK(!f.fm_on && rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_DETECTED);
	// Hold expiry re-arms detection without restarting the already-running calibration stream.
	CHECK(rt4d_vfo_auto_tick(&a, detect_ms + 999u, &ev) == 0);
	CHECK(rt4d_vfo_auto_tick(&a, detect_ms + 1000u, &ev) == RT4D_VFO_AUTO_EV_REARM);
	CHECK(ev.mode == RT4D_VFO_MODE_YSF && ev.events == RT4D_VFO_AUTO_EV_REARM);
	CHECK(rt4d_vfo_auto_state(&a) == RT4D_VFO_AUTO_ACQUIRE && !rt4d_vfo_auto_locked(&a));
	CHECK(f.start_cal_count == 1 && f.stop_cal_count == 0);
	// After re-arm, analog FM fallback starts a fresh dwell from the re-arm time.
	CHECK(rt4d_vfo_auto_tick(&a, detect_ms + 1000u + 299u, &ev) == 0);
	CHECK(rt4d_vfo_auto_tick(&a, detect_ms + 1000u + 300u, &ev) == RT4D_VFO_AUTO_EV_FM_FALLBACK);
	CHECK(f.fm_on && rt4d_vfo_auto_fm_fallback(&a));
	return 0;
}

int main(void)
{
	if (test_dmr_handoff_hold_and_rearm() || test_fm_fallback_dwell() ||
	    test_handoff_failure_restarts_cal_and_detector() || test_p25_keeps_stream_and_refreshes_hold() ||
	    test_nxdn2400_and_air_handoff_failure() || test_manual_retune_resets_immediately() ||
	    test_noise_and_analog_do_not_lock() || test_extended_detection_does_not_swap() ||
	    test_profile_policy() || test_profile_switch_releases_lock()) {
		return 1;
	}
	printf("vfoAutoTest: ok\n");
	return 0;
}
