// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Crossband repeat's decisions (xband.h)
#include "xband.h"
#include <string.h>

// Not strong for this long before it was lost: a fading signal, not one that ended
#define XBAND_WEAK_MS	400u

// Wraps with the clock: only differences are compared
static bool past(uint32_t now, uint32_t from, uint32_t ms)
{
	return now - from >= ms;
}

static void settle(xband_t *x, uint32_t now)
{
	x->settling = true;
	x->settle_from = now;
	x->ch[0].heard = x->ch[1].heard = false;
}

bool xband_start(xband_t *x, const xband_cfg_t *cfg, uint32_t now)
{
	memset(x, 0, sizeof(*x));
	if (cfg->tot_ms == 0) {
		return false;
	}
	x->cfg = *cfg;
	x->state = XBAND_IDLE;
	settle(x, now);
	return true;
}

static xband_act_t end(xband_t *x, xband_end_t why, uint32_t now)
{
	uint8_t dst = x->src ^ 1u;

	x->state = XBAND_IDLE;
	x->last_end = why;
	x->ch[dst].guarded = true;
	x->ch[dst].guard_from = now;
	if (why == XBAND_END_TIMEOUT) {
		x->ch[x->src].locked = true;
	}
	settle(x, now);
	return XBAND_UNKEY;
}

// Idle: whether channel i may be relayed now
static bool ready(xband_t *x, uint8_t i, bool heard, bool strong, uint32_t now)
{
	const xband_ch_cfg_t *c = &x->cfg.ch[i];

	if (x->ch[i].locked) {
		// `heard` runs over the quiet here
		if (heard) {
			x->ch[i].heard = false;
			return false;
		}
		if (!x->ch[i].heard) {
			x->ch[i].heard = true;
			x->ch[i].since = now;
		}
		if (past(now, x->ch[i].since, c->clear_ms)) {
			x->ch[i].locked = false;
			x->ch[i].heard = false;
		}
		return false;
	}
	if (x->ch[i].guarded) {
		if (!past(now, x->ch[i].guard_from, c->guard_ms)) {
			return false;
		}
		x->ch[i].guarded = false;
	}
	if (!heard) {
		x->ch[i].heard = false;
		return false;
	}
	if (!x->ch[i].heard) {
		x->ch[i].heard = true;
		x->ch[i].since = now;
	}
	return past(now, x->ch[i].since, strong || c->attack_weak_ms < c->attack_ms ? c->attack_ms : c->attack_weak_ms);
}

xband_act_t xband_step(xband_t *x, const bool heard[2], const bool strong[2], uint32_t now)
{
	if (x->state == XBAND_OFF) {
		return XBAND_NONE;
	}
	if (xband_keyed(x) && past(now, x->key_ms, x->cfg.tot_ms)) {
		return end(x, XBAND_END_TIMEOUT, now);
	}
	if (x->settling) {
		if (!past(now, x->settle_from, x->cfg.settle_ms)) {
			return XBAND_NONE;
		}
		x->settling = false;
	}
	if (x->state == XBAND_IDLE) {
		bool r0 = ready(x, 0, heard[0], strong[0], now), r1 = ready(x, 1, heard[1], strong[1], now);

		if (!r0 && !r1) {
			return XBAND_NONE;
		}
		// Both: the one heard first, channel 0 when they came together
		x->src = r0 && r1 ? (int32_t)(x->ch[1].since - x->ch[0].since) < 0 : r1;
		x->state = XBAND_RELAY;
		x->key_ms = now;
		x->strong_ms = strong[x->src] ? now : now - XBAND_WEAK_MS;
		settle(x, now);
		return XBAND_KEY;
	}
	if (heard[x->src] && strong[x->src]) {
		x->strong_ms = now;
	}
	if (heard[x->src]) {
		x->state = XBAND_RELAY;
		return XBAND_NONE;
	}
	if (x->state == XBAND_RELAY) {
		x->state = XBAND_HANG;
		x->lost_ms = now;
	}
	// It faded away (not strong for a while before it went), or it ended
	const xband_ch_cfg_t *c = &x->cfg.ch[x->src];
	bool weak = x->lost_ms - x->strong_ms >= XBAND_WEAK_MS && c->hang_weak_ms > c->hang_ms;
	return past(now, x->lost_ms, weak ? c->hang_weak_ms : c->hang_ms) ? end(x, XBAND_END_SOURCE, now) : XBAND_NONE;
}

void xband_sent(xband_t *x, uint8_t dst, uint32_t now)
{
	if (x->state != XBAND_IDLE) {
		return;
	}
	x->ch[dst & 1u].guarded = true;
	x->ch[dst & 1u].guard_from = now;
	settle(x, now);
}

void xband_refused(xband_t *x, uint32_t now)
{
	if (!xband_keyed(x)) {
		return;
	}
	x->state = XBAND_IDLE;
	x->last_end = XBAND_END_REFUSED;
	x->ch[x->src].locked = true;
	settle(x, now);
}

xband_act_t xband_stop(xband_t *x)
{
	bool keyed = xband_keyed(x);

	if (x->state != XBAND_OFF) {
		x->last_end = XBAND_END_STOPPED;
	}
	x->state = XBAND_OFF;
	return keyed ? XBAND_UNKEY : XBAND_NONE;
}
