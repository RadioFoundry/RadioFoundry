// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// An air interface provider for an SCT3288 board (sct_air.h)
#include <string.h>
#include "config.h"
#include "sct_air.h"

// The demodulator gain that puts the outer symbols on the chip's fixed slicer at 1800 Hz outer deviation (measured:
// levels balanced from 0x4800 to 0x6C00 at P25's deviation); it scales with the deviation's inverse, up to the
// largest value the chip takes
#define GAIN_REF	0x5A00u
#define GAIN_REF_HZ	1800u
#define GAIN_MAX	0x7F00u
#define LEAD_SYMS_MIN	24u
// Symbols a chunk carries: small, so the poll's buffers stay off the session's deepest stack
#define CHUNK_SYMS	64u
// The longest a transmission may take from tx_begin to the air before the ring resumes without it
#define TX_START_US	2000000u
// A session on the base because the ring couldn't start (the chip still booting): how often to try the ring again
#define LATE_RETRY_US	250000u

hal_air_t sct_air;
static const sct_air_cfg_t *cfg;
static bool base_open;			// the base is open too (it takes the profile: transmit, or the tap's receive)
static bool ring_ok = true;		// sct_air_ring_enable
static volatile bool ring_on;		// a session receives from the ring
static bool ring_paused;		// stopped while the base transmits
static bool ring_wait;			// a paused transmission not on the air yet, until ring_wait_us
static uint32_t ring_wait_us;
static uint16_t ring_rate, ring_gain;
static const air_sync_t *ring_lead;
static air_event_cb_t cb;
static void *cb_ctx;
static bool was_tx;			// the base transmitted at the last poll
static bool have_next;
static uint32_t next_us;		// where the next chunk should start
static uint32_t sym_q16;		// microseconds a symbol, x 65536
static air_rx_counts_t counts;
static const air_profile_t *late_p;	// the session receives on the base until the ring starts
static air_event_cb_t late_cb;
static void *late_ctx;
static uint32_t late_us;
static bool late_gap;			// the first ring chunk after the move from the base: the framer drops its count

static void lock(void)
{
	if (cfg->lock != NULL) {
		cfg->lock();
	}
}

static void unlock(void)
{
	if (cfg->unlock != NULL) {
		cfg->unlock();
	}
}

uint16_t sct_air_gain(uint16_t gain_1800, uint16_t dev_outer_hz, air_shape_t shape)
{
	uint32_t ref = gain_1800 != 0u ? gain_1800 : GAIN_REF;
	uint32_t g = dev_outer_hz != 0u ? ref * GAIN_REF_HZ / dev_outer_hz : ref;

	// A root raised cosine pulse decodes best 4/3 higher than C4FM at the same deviation (NXDN, both rates)
	if (shape == AIR_SHAPE_RRC) {
		g = g * 4u / 3u;
	}

	return (uint16_t)(g > GAIN_MAX ? GAIN_MAX : g);
}

static bool ring_fits(const air_profile_t *p)
{
	return ring_ok && cfg->ring_start != NULL && p->levels == 4u && p->timing == AIR_TIMING_CONTINUOUS &&
	       (p->sym_rate == 4800u || p->sym_rate == 2400u) && (p->shape == AIR_SHAPE_RRC || p->shape == AIR_SHAPE_C4FM);
}

static uint32_t fit(const air_profile_t *p)
{
	uint32_t f = cfg->base->fit(p);

	if (ring_fits(p)) {
		f = (f | AIR_FIT_RX) & ~(uint32_t)AIR_FIT_SOFT;
	}
	return f;
}

// The pattern that opens a transmission: a preamble's tail and the first sync, or a frame sync long enough that noise
// doesn't match it
static const air_sync_t *lead_sync(const air_profile_t *p)
{
	for (uint8_t i = 0; i < p->nsyncs; i++) {
		if (p->sync[i].flags & AIR_SYNC_START_ONLY) {
			return &p->sync[i];
		}
	}
	return p->nsyncs != 0u && p->sync[0].nsyms >= LEAD_SYMS_MIN ? &p->sync[0] : NULL;
}

// A ring session's state for profile p
static void ring_set(const air_profile_t *p, air_event_cb_t event_cb, void *ctx)
{
	cb = event_cb;
	cb_ctx = ctx;
	memset(&counts, 0, sizeof counts);
	have_next = false;
	was_tx = false;
	sym_q16 = (uint32_t)((1000000ull << 16) / p->sym_rate);
	ring_paused = ring_wait = false;
	ring_rate = p->sym_rate;
	ring_gain = sct_air_gain(cfg->gain_1800, p->dev_outer_hz, p->shape);
	ring_lead = lead_sync(p);
	late_gap = false;
}

static bool air_open(const air_profile_t *p, air_event_cb_t event_cb, void *ctx)
{
	if (ring_on || event_cb == NULL) {
		return false;
	}
	if (!ring_fits(p)) {
		return cfg->base->open(p, event_cb, ctx);
	}
	lock();
	cfg->base_rx(false);
	// A base that can't take the profile at all leaves the session receive only, on the ring
	base_open = cfg->base->fit(p) != 0;
	if (base_open && !cfg->base->open(p, event_cb, ctx)) {
		cfg->base_rx(true);
		unlock();
		return false;
	}
	ring_set(p, event_cb, ctx);
	if (!cfg->ring_start(ring_rate, ring_gain, ring_lead)) {
		// The ring can't start now: the base receives on its tap, and the poll moves the session to the ring later
		bool base_ok = base_open;

		if (base_open) {
			cfg->base->close();
		}
		cfg->base_rx(true);
		base_open = false;
		base_ok = base_ok && cfg->base->open(p, event_cb, ctx);
		if (base_ok) {
			late_p = p;
			late_cb = event_cb;
			late_ctx = ctx;
			late_us = cfg->base->now_us() + LATE_RETRY_US;
		}
		unlock();
		return base_ok;
	}
	ring_on = true;
	unlock();
	return true;
}

// From the base's receive to the ring, once the ring starts. Under the lock
static void late_try(void)
{
	const air_profile_t *p = late_p;

	if (cfg->base_transmitting() || (int32_t)(cfg->base->now_us() - late_us) < 0) {
		return;
	}
	late_us = cfg->base->now_us() + LATE_RETRY_US;
	if (!ring_fits(p)) {
		return;
	}
	ring_set(p, late_cb, late_ctx);
	if (!cfg->ring_start(ring_rate, ring_gain, ring_lead)) {
		return;
	}
	late_p = NULL;
	cfg->base->close();
	cfg->base_rx(false);
	base_open = cfg->base->fit(p) != 0 && cfg->base->open(p, late_cb, late_ctx);
	ring_on = true;
	late_gap = true;
}

static void air_close(void)
{
	lock();
	ring_paused = ring_wait = false;
	late_p = NULL;
	if (ring_on) {
		ring_on = false;
		cfg->ring_stop();
		if (base_open) {
			cfg->base->close();
		}
		base_open = false;
		cfg->base_rx(true);
	} else {
		cfg->base->close();
	}
	unlock();
}

static void rx_restart(void)
{
	if (ring_on) {
		cfg->ring_flush();
		have_next = false;
	}
	if (base_open || !ring_on) {
		cfg->base->rx_restart();
	}
}

// Not inlined: its buffers would add to the frame of a caller that also runs the base's poll
__attribute__((noinline)) bool sct_air_poll(void)
{
	uint8_t d[CHUNK_SYMS], packed[CHUNK_SYMS / 4];
	air_chunk_t c;
	uint32_t t;
	uint16_t n;

	if (late_p != NULL) {
		lock();
		if (late_p != NULL) {
			late_try();
		}
		unlock();
	}
	if (!ring_on) {
		return false;
	}
	lock();
	if (!ring_on) {
		unlock();
		return false;
	}
	// Half duplex: the ring is stopped from the transmission's start (tx_begin) to its end
	if (cfg->base_transmitting()) {
		was_tx = true;
		unlock();
		return true;
	}
	if (ring_paused) {
		if (!was_tx && ring_wait && (int32_t)(cfg->base->now_us() - ring_wait_us) < 0) {
			unlock();	// the start's settle: not on the air yet
			return true;
		}
		if (!cfg->ring_start(ring_rate, ring_gain, ring_lead)) {
			unlock();
			return true;	// tried again at the next poll
		}
		ring_paused = false;
	}
	if (was_tx) {
		was_tx = false;
		cfg->ring_flush();
		have_next = false;
	}
	while (ring_on && (n = cfg->ring_read(d, CHUNK_SYMS, &t)) != 0) {
		memset(&c, 0, sizeof c);
		memset(packed, 0, sizeof packed);
		if (late_gap) {
			c.flags |= AIR_CHUNK_GAP;	// the base's symbols end mid-frame
			late_gap = false;
		}
		for (uint16_t i = 0; i < n; i++) {
			packed[i >> 2] |= (uint8_t)(d[i] << (6u - 2u * (i & 3u)));
		}
		int32_t miss = (int32_t)(t - next_us);

		// A chunk that doesn't start where the last ended (half a symbol either way): symbols were lost
		if (have_next && (miss > (int32_t)(sym_q16 >> 17) || miss < -(int32_t)(sym_q16 >> 17))) {
			c.flags |= AIR_CHUNK_GAP;
			counts.overruns++;
		}
		c.t_us = t;
		c.nsyms = n;
		c.sync_at = -1;
		c.hard = packed;
		c.soft = NULL;
		counts.chunks++;
		counts.records++;
		next_us = t + (uint32_t)(((uint64_t)n * sym_q16) >> 16);
		have_next = true;
		air_event_t ev = { .kind = AIR_EV_RX, .t_us = t, .arg = 0, .chunk = &c };

		cb(&ev, cb_ctx);
	}
	unlock();
	return true;
}

static bool rx_load(uint32_t *w, uint32_t *s)
{
	if (ring_on) {
		*w = *s = 0;
		return false;	// the chip demodulates
	}
	return cfg->base->rx_load != NULL && cfg->base->rx_load(w, s);
}

static bool rx_counts(air_rx_counts_t *c)
{
	if (ring_on) {
		*c = counts;
		return true;
	}
	return cfg->base->rx_counts != NULL && cfg->base->rx_counts(c);
}

// The ring stops before the transmission's settle, so its receive work mode is gone before the first symbol: it
// would keep the chip's microphone recorder off (sct_ring.c)
static bool tx_begin(void)
{
	bool ok;

	if (!base_open && ring_on) {
		return false;
	}
	lock();
	if (ring_on && !ring_paused) {
		cfg->ring_stop();
		ring_paused = true;
		was_tx = false;
		ring_wait = true;
		ring_wait_us = cfg->base->now_us() + TX_START_US;
	}
	ok = cfg->base->tx_begin();
	if (!ok) {
		ring_wait = false;	// resumed at the next poll
	} else if (late_p != NULL) {
		// A queued transmission isn't base_transmitting yet: no move to the ring until it is on the air
		late_us = cfg->base->now_us() + TX_START_US;
	}
	unlock();
	return ok;
}

static bool tx_queue(const air_tx_chunk_t *c)
{
	return cfg->base->tx_queue(c);
}

static uint8_t tx_space(void)
{
	return cfg->base->tx_space();
}

static void tx_end(void)
{
	cfg->base->tx_end();
}

static void tx_abort(void)
{
	cfg->base->tx_abort();
}

#if CONFIG_AIR_RAW
static bool tx_signal(const air_tx_signal_t *s)
{
	return (base_open || !ring_on) && cfg->base->tx_signal(s);
}
#endif

static uint32_t now_us(void)
{
	return cfg->base->now_us();
}

void sct_air_setup(const sct_air_cfg_t *c)
{
	cfg = c;
	sct_air = (hal_air_t){
		.fit = fit,
		.open = air_open,
		.close = air_close,
		.rx_restart = rx_restart,
		.tx_begin = tx_begin,
		.tx_queue = tx_queue,
		.tx_space = tx_space,
		.tx_end = tx_end,
		.tx_abort = tx_abort,
		.now_us = now_us,
		.rx_load = rx_load,
		.rx_counts = rx_counts,
#if CONFIG_AIR_RAW
		.tx_signal = c->base->tx_signal != NULL ? tx_signal : NULL,
#endif
		.tx_chunk_syms = c->base->tx_chunk_syms,
		.tx_queue_depth = c->base->tx_queue_depth,
		.tx_lead_ms = c->base->tx_lead_ms,
		.tx_settle_ms = c->base->tx_settle_ms,
		.time_accuracy_us = c->base->time_accuracy_us,
	};
}

void sct_air_ring_enable(bool on)
{
	ring_ok = on;
}
