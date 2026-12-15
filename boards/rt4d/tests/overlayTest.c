// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Host test for the RT-4D voice-memory overlay state machine (voice_overlay.c).
#include <stdio.h>
#include <string.h>

#include "voice_overlay.h"

#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); return 1; } } while (0)

typedef struct {
	uint8_t buf[RT4D_OVERLAY_BYTES];
	bool taken;
	bool active;
	bool fail_acquire;
	int acquire_calls, release_calls, stop_calls;
} fake_t;

static uint8_t *fake_acquire(void *ctx)
{
	fake_t *f = ctx;
	f->acquire_calls++;
	if (f->fail_acquire || f->taken) {
		return NULL;
	}
	f->taken = true;
	return f->buf;
}

static void fake_release(void *ctx)
{
	fake_t *f = ctx;
	f->release_calls++;
	f->taken = false;
}

static bool fake_active(void *ctx)
{
	return ((fake_t *)ctx)->active;
}

static void fake_stop(void *ctx)
{
	((fake_t *)ctx)->stop_calls++;
}

int main(void)
{
	rt4d_voice_overlay_t o;
	rt4d_overlay_ops_t ops_empty = {0};
	CHECK(!rt4d_overlay_init(NULL, &ops_empty, NULL));
	CHECK(!rt4d_overlay_init(&o, NULL, NULL));

	fake_t f;
	memset(&f, 0, sizeof(f));
	rt4d_overlay_ops_t ops = {
		.acquire = fake_acquire,
		.release = fake_release,
		.voice_active = fake_active,
		.voice_stop = fake_stop,
	};
	CHECK(rt4d_overlay_init(&o, &ops, &f));
	CHECK(rt4d_overlay_state(&o) == RT4D_OVERLAY_IDLE);
	CHECK(!rt4d_overlay_held(&o) && rt4d_overlay_mem(&o) == NULL);
	// Idle power-off is ready immediately, no ops.
	CHECK(rt4d_overlay_power_off(&o, 1000) == RT4D_OVERLAY_POWER_OFF_READY);
	CHECK(f.acquire_calls == 0 && f.release_calls == 0 && f.stop_calls == 0);

	// Borrow / idempotent borrow / return / idempotent return.
	CHECK(rt4d_overlay_acquire(&o));
	CHECK(rt4d_overlay_held(&o) && rt4d_overlay_state(&o) == RT4D_OVERLAY_HELD);
	CHECK(rt4d_overlay_mem(&o) == f.buf && f.taken && f.acquire_calls == 1);
	CHECK(rt4d_overlay_acquire(&o));
	CHECK(f.acquire_calls == 1);
	CHECK(rt4d_overlay_release(&o));
	CHECK(!rt4d_overlay_held(&o) && rt4d_overlay_mem(&o) == NULL && !f.taken);
	CHECK(f.release_calls == 1);
	CHECK(rt4d_overlay_release(&o) && f.release_calls == 1);

	// Refused borrow (buffer busy): reports failure and leaves the state idle.
	f.fail_acquire = true;
	CHECK(!rt4d_overlay_acquire(&o) && !rt4d_overlay_held(&o) && o.stats.acquire_fails == 1);
	f.fail_acquire = false;
	CHECK(rt4d_overlay_acquire(&o) && o.stats.acquires == 2);
	CHECK(rt4d_overlay_release(&o));

	// Held but voice already inactive: power-off releases immediately, no stop request.
	CHECK(rt4d_overlay_acquire(&o));
	f.active = false;
	CHECK(rt4d_overlay_power_off(&o, 1000) == RT4D_OVERLAY_POWER_OFF_READY);
	CHECK(!rt4d_overlay_held(&o) && f.release_calls == 3 && f.stop_calls == 0);
	CHECK(rt4d_overlay_power_off(&o, 1100) == RT4D_OVERLAY_POWER_OFF_READY);
	CHECK(f.release_calls == 3);

	// Power-off while voice is active: request stop once, wait for drain, then release.
	CHECK(rt4d_overlay_acquire(&o));
	f.active = true;
	CHECK(rt4d_overlay_power_off(&o, 2000) == RT4D_OVERLAY_POWER_OFF_DRAIN);
	CHECK(f.stop_calls == 1 && f.release_calls == 3 && f.taken);
	CHECK(rt4d_overlay_state(&o) == RT4D_OVERLAY_DRAINING && rt4d_overlay_held(&o));
	// New voice users are refused while draining; release is owned by power-off.
	CHECK(!rt4d_overlay_acquire(&o));
	CHECK(!rt4d_overlay_release(&o) && f.release_calls == 3);
	CHECK(rt4d_overlay_power_off(&o, 2200) == RT4D_OVERLAY_POWER_OFF_DRAIN);
	CHECK(f.stop_calls == 1);
	// Voice finishes draining: the next poll releases the buffer.
	f.active = false;
	CHECK(rt4d_overlay_power_off(&o, 2300) == RT4D_OVERLAY_POWER_OFF_READY);
	CHECK(!rt4d_overlay_held(&o) && !f.taken && f.release_calls == 4);
	CHECK(o.stats.stops == 1 && o.stats.power_off_polls == 2);

	// Drain timeout never frees memory under a still-active voice; a late drain does.
	CHECK(rt4d_overlay_acquire(&o));
	f.active = true;
	CHECK(rt4d_overlay_power_off(&o, 3000) == RT4D_OVERLAY_POWER_OFF_DRAIN);
	CHECK(f.stop_calls == 2 && f.release_calls == 4);
	CHECK(rt4d_overlay_power_off(&o, 3499) == RT4D_OVERLAY_POWER_OFF_DRAIN);
	CHECK(rt4d_overlay_power_off(&o, 3500) == RT4D_OVERLAY_POWER_OFF_TIMEOUT);
	CHECK(rt4d_overlay_held(&o) && rt4d_overlay_mem(&o) == f.buf && f.taken);
	CHECK(f.release_calls == 4 && f.stop_calls == 2);
	CHECK(o.stats.timeouts == 1);
	CHECK(rt4d_overlay_power_off(&o, 3600) == RT4D_OVERLAY_POWER_OFF_TIMEOUT);
	CHECK(o.stats.timeouts == 2 && f.release_calls == 4);
	// Drain completes after the timeout: release now, without sending stop again.
	f.active = false;
	CHECK(rt4d_overlay_power_off(&o, 3700) == RT4D_OVERLAY_POWER_OFF_READY);
	CHECK(!rt4d_overlay_held(&o) && !f.taken && f.release_calls == 5);
	CHECK(f.stop_calls == 2 && f.acquire_calls == 6);

	rt4d_overlay_stats_t st;
	rt4d_overlay_get_stats(&o, &st);
	CHECK(st.acquires == 5u && st.acquire_fails == 1u && st.releases == 5u);
	CHECK(st.stops == 2u && st.timeouts == 2u);
	puts("overlayTest: ok");
	return 0;
}
