// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D voice-memory overlay state (Task 09, host-testable): lend the 4 KB
// storage.c sector buffer to the P25/NXDN voice state while active, keep it
// borrowed through a power-off drain, and only release it after the voice path
// has stopped so settings_flush()/storage jobs see a free, intact buffer.
#ifndef RFOUNDRY_RT4D_VOICE_OVERLAY_H
#define RFOUNDRY_RT4D_VOICE_OVERLAY_H

#include <stdbool.h>
#include <stdint.h>

#define RT4D_OVERLAY_BYTES		4096u	// storage.c sector buffer lend
#define RT4D_OVERLAY_POWER_OFF_TIMEOUT_MS	500u	// voice drain timeout

typedef struct {
	// Borrow the 4 KB buffer (storage_buffer_acquire in the firmware); NULL if unavailable.
	uint8_t *(*acquire)(void *ctx);
	// Return the buffer (storage_buffer_release).
	void (*release)(void *ctx);
	// True while the voice engine still runs on the borrowed memory.
	bool (*voice_active)(void *ctx);
	// Ask the voice engine to stop (idempotent; it drains asynchronously).
	void (*voice_stop)(void *ctx);
} rt4d_overlay_ops_t;

typedef enum {
	RT4D_OVERLAY_IDLE = 0,		// buffer not held
	RT4D_OVERLAY_HELD,		// voice owns the buffer
	RT4D_OVERLAY_DRAINING,		// power-off asked voice to stop; buffer still held
} rt4d_overlay_state_t;

typedef enum {
	RT4D_OVERLAY_POWER_OFF_READY = 0,	// buffer free; settings_flush() may run
	RT4D_OVERLAY_POWER_OFF_DRAIN,		// voice still draining; call again later
	RT4D_OVERLAY_POWER_OFF_TIMEOUT,		// drain timeout; buffer still held, voice not safe to free
} rt4d_overlay_power_off_t;

typedef struct {
	uint32_t acquires;		// successful borrows
	uint32_t acquire_fails;		// borrow refused (buffer busy)
	uint32_t releases;		// returns to storage
	uint32_t stops;			// voice_stop requests sent on power-off
	uint32_t power_off_polls;	// power_off calls while held
	uint32_t timeouts;		// power_off timeout replies
} rt4d_overlay_stats_t;

typedef struct {
	rt4d_overlay_ops_t ops;
	void *ctx;
	uint8_t *mem;
	uint32_t drain_start_ms;
	uint32_t timeout_ms;		// 0 = RT4D_OVERLAY_POWER_OFF_TIMEOUT_MS
	uint8_t state;			// rt4d_overlay_state_t
	bool stop_sent;
	rt4d_overlay_stats_t stats;
} rt4d_voice_overlay_t;

bool rt4d_overlay_init(rt4d_voice_overlay_t *o, const rt4d_overlay_ops_t *ops, void *ctx);
// Borrow the shared buffer (idempotent while held). False if unavailable/refused.
bool rt4d_overlay_acquire(rt4d_voice_overlay_t *o);
// Return the buffer when voice is idle. False while draining (power-off owns it).
bool rt4d_overlay_release(rt4d_voice_overlay_t *o);
// True while the buffer is lent (HELD or DRAINING).
bool rt4d_overlay_held(const rt4d_voice_overlay_t *o);
// The borrowed 4 KB buffer, or NULL when idle.
uint8_t *rt4d_overlay_mem(const rt4d_voice_overlay_t *o);
rt4d_overlay_state_t rt4d_overlay_state(const rt4d_voice_overlay_t *o);
// Power-off gate: if voice still uses the buffer, request stop once and wait
// for it to drain; releases the buffer and returns READY only once inactive.
rt4d_overlay_power_off_t rt4d_overlay_power_off(rt4d_voice_overlay_t *o, uint32_t now_ms);
void rt4d_overlay_get_stats(const rt4d_voice_overlay_t *o, rt4d_overlay_stats_t *out);

#endif
