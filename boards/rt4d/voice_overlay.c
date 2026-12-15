// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D voice-memory overlay state machine (host-testable).
#include "voice_overlay.h"

#include <string.h>

static uint32_t timeout_of(const rt4d_voice_overlay_t *o)
{
	return o->timeout_ms != 0u ? o->timeout_ms : RT4D_OVERLAY_POWER_OFF_TIMEOUT_MS;
}

static bool voice_active(const rt4d_voice_overlay_t *o)
{
	return o->ops.voice_active != NULL && o->ops.voice_active(o->ctx);
}

static void release_buffer(rt4d_voice_overlay_t *o)
{
	if (o->ops.release != NULL) {
		o->ops.release(o->ctx);
	}
	o->mem = NULL;
	o->stop_sent = false;
	o->state = RT4D_OVERLAY_IDLE;
	o->stats.releases++;
}

bool rt4d_overlay_init(rt4d_voice_overlay_t *o, const rt4d_overlay_ops_t *ops, void *ctx)
{
	if (o == NULL || ops == NULL || ops->acquire == NULL) {
		return false;
	}
	memset(o, 0, sizeof(*o));
	o->ops = *ops;
	o->ctx = ctx;
	o->timeout_ms = RT4D_OVERLAY_POWER_OFF_TIMEOUT_MS;
	return true;
}

bool rt4d_overlay_acquire(rt4d_voice_overlay_t *o)
{
	if (o == NULL) {
		return false;
	}
	if (o->state == RT4D_OVERLAY_HELD) {
		return true;
	}
	if (o->state == RT4D_OVERLAY_DRAINING) {
		return false;	// power-off owns it: not safe to start a new voice user
	}
	uint8_t *mem = o->ops.acquire(o->ctx);
	if (mem == NULL) {
		o->stats.acquire_fails++;
		return false;
	}
	o->mem = mem;
	o->state = RT4D_OVERLAY_HELD;
	o->stop_sent = false;
	o->stats.acquires++;
	return true;
}

bool rt4d_overlay_release(rt4d_voice_overlay_t *o)
{
	if (o == NULL) {
		return false;
	}
	if (o->state == RT4D_OVERLAY_IDLE) {
		return true;
	}
	if (o->state == RT4D_OVERLAY_DRAINING) {
		return false;	// finish power-off drain first
	}
	release_buffer(o);
	return true;
}

bool rt4d_overlay_held(const rt4d_voice_overlay_t *o)
{
	return o != NULL && o->state != RT4D_OVERLAY_IDLE;
}

uint8_t *rt4d_overlay_mem(const rt4d_voice_overlay_t *o)
{
	return o != NULL ? o->mem : NULL;
}

rt4d_overlay_state_t rt4d_overlay_state(const rt4d_voice_overlay_t *o)
{
	return o == NULL ? RT4D_OVERLAY_IDLE : (rt4d_overlay_state_t)o->state;
}

rt4d_overlay_power_off_t rt4d_overlay_power_off(rt4d_voice_overlay_t *o, uint32_t now_ms)
{
	if (o == NULL || o->state == RT4D_OVERLAY_IDLE) {
		return RT4D_OVERLAY_POWER_OFF_READY;
	}
	if (!voice_active(o)) {
		release_buffer(o);
		return RT4D_OVERLAY_POWER_OFF_READY;
	}
	o->stats.power_off_polls++;
	if (!o->stop_sent) {
		if (o->ops.voice_stop != NULL) {
			o->ops.voice_stop(o->ctx);
		}
		o->stop_sent = true;
		o->drain_start_ms = now_ms;
		o->state = RT4D_OVERLAY_DRAINING;
		o->stats.stops++;
	}
	if ((uint32_t)(now_ms - o->drain_start_ms) >= timeout_of(o)) {
		o->stats.timeouts++;
		return RT4D_OVERLAY_POWER_OFF_TIMEOUT;
	}
	return RT4D_OVERLAY_POWER_OFF_DRAIN;
}

void rt4d_overlay_get_stats(const rt4d_voice_overlay_t *o, rt4d_overlay_stats_t *out)
{
	if (out == NULL) {
		return;
	}
	if (o == NULL) {
		memset(out, 0, sizeof(*out));
		return;
	}
	*out = o->stats;
}
