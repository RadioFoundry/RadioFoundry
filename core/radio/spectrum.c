// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The spectrum sweep (spectrum.h). The radio task owns the receiver and the sweep's own state; the UI task writes a
// new set-up, a skip and the blacklist, and reads the levels. Levels are bytes, written one at a time, so a reader sees
// each point whole; the set-up goes across under a critical section.
#include "config.h"
#if CONFIG_SPECTRUM
#include <string.h>
#include "radio/spectrum.h"
#include "board.h"
#include "FreeRTOS.h"
#include "task.h"

#define SPEC_HYST_DB	3	// a signal being played is quiet once it drops this far under the threshold

static spec_cfg_t pending;		// UI -> radio task, under the critical section
static volatile uint32_t pending_seq;
static uint32_t seen_seq;		// radio task
static spec_cfg_t cfg;			// radio task: the set-up in force
static volatile bool skip_req;
static uint32_t bl[SPEC_BL_MAX];	// UI writes, the radio task reads: a word at a time
static volatile uint8_t bl_n;

// Shared, written by the radio task
static uint8_t lvl[SPEC_POINTS_MAX];
static volatile spec_state_t st;

// Radio task only
static uint8_t cur_bw = 0xFF;		// the filter rx() last set (0xFF: none yet)
static uint32_t loud_ms;		// while listening: the last reading over the threshold
static bool first_pass;			// the sweep (re)started: its first wrap to point 0 completes no sweep

static uint32_t point_hz(uint16_t i)
{
	return cfg.start_hz + (uint32_t)i * cfg.step_hz;
}

void spectrum_set(const spec_cfg_t *c)
{
	taskENTER_CRITICAL();
	pending = *c;
	if (pending.points > SPEC_POINTS_MAX)
		pending.points = SPEC_POINTS_MAX;
	if (pending.points < 2)
		pending.points = 2;
	pending_seq++;
	taskEXIT_CRITICAL();
}

void spectrum_get(spec_state_t *s, uint8_t *out, uint16_t n)
{
	taskENTER_CRITICAL();
	s->sweeps = st.sweeps;
	s->pos = st.pos;
	s->listen_hz = st.listen_hz;
	s->listen_dbm = st.listen_dbm;
	s->running = st.running;
	taskEXIT_CRITICAL();
	if (n > SPEC_POINTS_MAX)
		n = SPEC_POINTS_MAX;
	memcpy(out, lvl, n);
}

void spectrum_skip(void)
{
	skip_req = true;
}

static bool blacklisted(uint32_t hz, uint32_t tol)
{
	uint8_t n = bl_n;
	for (uint8_t i = 0; i < n && i < SPEC_BL_MAX; i++) {
		uint32_t b = bl[i];
		if ((hz > b ? hz - b : b - hz) <= tol)
			return true;
	}
	return false;
}

bool spectrum_blacklist(uint32_t hz)
{
	if (hz == 0 || blacklisted(hz, 0))
		return true;
	if (bl_n >= SPEC_BL_MAX)
		return false;
	bl[bl_n] = hz;
	bl_n = (uint8_t)(bl_n + 1u);	// after the word: the radio task never reads a slot not yet written
	return true;
}

void spectrum_blacklist_clear(void)
{
	bl_n = 0;
}

uint8_t spectrum_blacklist_count(void)
{
	return bl_n;
}

static uint8_t enc(int16_t dbm)
{
	int v = dbm + 160;
	return (uint8_t)(v < 1 ? 1 : v > 255 ? 255 : v);
}

static void speaker(bool on)
{
	if (board.radio->rx_open != NULL && on)
		board.radio->rx_open(true);
	board.radio->audio(on);
	if (board.radio->rx_open != NULL && !on)
		board.radio->rx_open(false);
}

// The receiver set up whole (filter, FM path) on the first point in band, then only its frequency moves
static void setup(void)
{
	static const subtone_t none = { TONE_NONE, 0 };
	for (uint16_t i = 0; i < cfg.points; i++) {
		if (board.radio->rx(point_hz(i), (radio_bw_t)cfg.bw, &none)) {
			cur_bw = cfg.bw;
			return;
		}
	}
	cur_bw = 0xFF;
}

// Tune point pos; false when the board can't (out of band): the point has no reading
static bool tune(uint16_t pos)
{
	return cur_bw != 0xFF && board.radio->sweep_tune(point_hz(pos));
}

static void listen_end(void)
{
	speaker(false);
	st.listen_hz = 0;
	skip_req = false;
}

// On from the point being read to the next one the board tunes. Returns the wait before its reading
static uint32_t advance(void)
{
	for (uint16_t tries = 0; tries < cfg.points; tries++) {
		uint16_t p = (uint16_t)(st.pos + 1u);
		if (p >= cfg.points) {
			p = 0;
			if (!first_pass)
				st.sweeps++;
			first_pass = false;
		}
		st.pos = p;
		if (tune(p))
			return cfg.settle_ms;
		lvl[p] = SPEC_LVL_NONE;
	}
	return 50;	// nothing in band: look again later
}

static void restart(void)
{
	taskENTER_CRITICAL();
	cfg = pending;
	seen_seq = pending_seq;
	taskEXIT_CRITICAL();
	if (st.listen_hz != 0)
		listen_end();
	memset(lvl, SPEC_LVL_NONE, sizeof lvl);
	if (cur_bw != cfg.bw)
		setup();
	st.pos = (uint16_t)(cfg.points - 1u);	// advance() goes on to point 0
	first_pass = true;
}

void spectrum_begin(uint32_t now_ms)
{
	(void)now_ms;
	cur_bw = 0xFF;
	st.sweeps = 0;
	st.listen_hz = 0;
	skip_req = false;
	seen_seq = pending_seq - 1u;	// spectrum_run starts with the set-up in pending
	st.running = true;
	speaker(false);
}

void spectrum_end(void)
{
	if (!st.running)
		return;
	if (st.listen_hz != 0)
		listen_end();
	st.running = false;
	cur_bw = 0xFF;
}

uint32_t spectrum_run(uint32_t now_ms)
{
	if (!st.running)
		return 100;
	if (seen_seq != pending_seq) {
		restart();
		return advance();
	}
	radio_status_t rs;
	board.radio->status(&rs);
	uint16_t pos = st.pos;
	lvl[pos] = enc(rs.rssi_dbm);
	if (st.listen_hz != 0) {
		st.listen_dbm = rs.rssi_dbm;
		if (rs.rssi_dbm >= cfg.sq_dbm - SPEC_HYST_DB)
			loud_ms = now_ms;
		if (skip_req || !cfg.listen || blacklisted(st.listen_hz, 0) || now_ms - loud_ms >= cfg.hold_ms) {
			listen_end();
			return advance();
		}
		return SPEC_LISTEN_POLL_MS;
	}
	uint32_t hz = point_hz(pos);
	if (cfg.listen && rs.rssi_dbm >= cfg.sq_dbm && !blacklisted(hz, cfg.step_hz / 2u)) {
		st.listen_hz = hz;
		st.listen_dbm = rs.rssi_dbm;
		loud_ms = now_ms;
		skip_req = false;
		speaker(true);
		return SPEC_LISTEN_POLL_MS;
	}
	return advance();
}
#endif
