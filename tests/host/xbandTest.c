// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Crossband repeat's decisions (core/radio/xband.c): when it keys, which way, when it stops, and that neither a stuck
// carrier nor a far repeater's hang time keeps it keying
#include <stdio.h>
#include <stdlib.h>
#include "radio/xband.h"

static int failures;

#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __func__, __LINE__, #c); } } while (0)
#define POLL	10u

static const xband_cfg_t cfg = {
	.ch = { { .attack_ms = 100, .hang_ms = 300, .guard_ms = 1000, .clear_ms = 500 },
		{ .attack_ms = 100, .hang_ms = 300, .guard_ms = 1000, .clear_ms = 500 } },
	.settle_ms = 50, .tot_ms = 10000,
};
static xband_t x;
static uint32_t now;

static void begin(uint32_t at)
{
	now = at;
	CHECK(xband_start(&x, &cfg, now));
}

// Polls with these signals for ms, or up to the first action
static xband_act_t run(bool a, bool b, uint32_t ms, uint32_t *took)
{
	const bool h[2] = { a, b };

	for (uint32_t t = 0; t < ms; t += POLL) {
		now += POLL;
		xband_act_t act = xband_step(&x, h, h, now);
		if (act != XBAND_NONE) {
			if (took != NULL) {
				*took = t + POLL;
			}
			return act;
		}
	}
	return XBAND_NONE;
}

static void test_relay_each_way(void)
{
	for (uint8_t src = 0; src < 2; src++) {
		uint32_t t = 0;

		begin(1000);
		CHECK(run(false, false, 5000, NULL) == XBAND_NONE);
		CHECK(run(src == 0, src == 1, 1000, &t) == XBAND_KEY);
		CHECK(t >= cfg.ch[0].attack_ms && t <= cfg.ch[0].attack_ms + 2 * POLL);
		CHECK(x.src == src && xband_keyed(&x));
		CHECK(run(src == 0, src == 1, 3000, NULL) == XBAND_NONE);
		CHECK(run(false, false, 1000, &t) == XBAND_UNKEY);
		CHECK(t >= cfg.ch[0].hang_ms && t <= cfg.ch[0].hang_ms + 2 * POLL);
		CHECK(x.last_end == XBAND_END_SOURCE && !xband_keyed(&x));
	}
}

static void test_a_noise_burst_does_not_key(void)
{
	begin(0);
	run(false, false, 100, NULL);
	for (int i = 0; i < 50; i++) {
		CHECK(run(true, false, cfg.ch[0].attack_ms - 2 * POLL, NULL) == XBAND_NONE);
		CHECK(run(false, false, POLL, NULL) == XBAND_NONE);
	}
}

static void test_a_flutter_stays_keyed(void)
{
	begin(0);
	CHECK(run(true, false, 1000, NULL) == XBAND_KEY);
	run(true, false, 200, NULL);
	for (int i = 0; i < 10; i++) {
		CHECK(run(false, false, cfg.ch[0].hang_ms - 2 * POLL, NULL) == XBAND_NONE);
		CHECK(x.state == XBAND_HANG);
		CHECK(run(true, false, POLL, NULL) == XBAND_NONE);
		CHECK(x.state == XBAND_RELAY);
	}
}

// Keyed, the transmit channel's reading means nothing: our own transmitter is on it
static void test_the_transmit_channel_is_not_read_while_keyed(void)
{
	uint32_t t = 0;

	begin(0);
	CHECK(run(true, false, 1000, NULL) == XBAND_KEY);
	CHECK(run(true, true, 2000, NULL) == XBAND_NONE);
	CHECK(run(false, true, 2000, &t) == XBAND_UNKEY && t <= cfg.ch[0].hang_ms + 2 * POLL);
}

static void test_both_at_once(void)
{
	begin(0);
	run(false, false, 100, NULL);
	CHECK(run(true, true, 1000, NULL) == XBAND_KEY && x.src == 0);
	// Channel 1 a little earlier, both past the attack at one poll that came late
	begin(0);
	run(false, false, 100, NULL);
	run(false, true, 2 * POLL, NULL);
	run(true, true, 2 * POLL, NULL);
	now += 500;
	const bool both[2] = { true, true };
	CHECK(xband_step(&x, both, both, now) == XBAND_KEY && x.src == 1);
}

static void test_a_stuck_carrier_times_out_and_stays_locked(void)
{
	uint32_t t = 0;

	begin(0);
	CHECK(run(true, false, 1000, NULL) == XBAND_KEY);
	CHECK(run(true, false, 60000, &t) == XBAND_UNKEY);
	CHECK(t <= cfg.tot_ms && x.last_end == XBAND_END_TIMEOUT);
	CHECK(run(true, false, 600000, NULL) == XBAND_NONE);
	// The other way still works meanwhile, after its guard
	CHECK(run(true, true, 2000, NULL) == XBAND_KEY && x.src == 1);
	CHECK(run(true, false, 2000, NULL) == XBAND_UNKEY);
	// A short gap doesn't clear the lock, a real one does
	run(true, false, 2000, NULL);
	run(false, false, cfg.ch[0].clear_ms - 2 * POLL, NULL);
	CHECK(run(true, false, 5000, NULL) == XBAND_NONE);
	run(false, false, cfg.ch[0].clear_ms + 2 * POLL, NULL);
	CHECK(run(true, false, 1000, NULL) == XBAND_KEY && x.src == 0);
}

// A flutter doesn't start the time-out again
static void test_the_timeout_counts_the_whole_relay(void)
{
	begin(0);
	CHECK(run(true, false, 1000, NULL) == XBAND_KEY);
	uint32_t keyed = now;
	xband_act_t a = XBAND_NONE;
	while (a == XBAND_NONE && now - keyed < 60000) {
		a = run(true, false, 500, NULL);
		if (a == XBAND_NONE) {
			a = run(false, false, 100, NULL);
		}
	}
	CHECK(a == XBAND_UNKEY && now - keyed <= cfg.tot_ms + POLL && x.last_end == XBAND_END_TIMEOUT);
}

// A repeater on channel 1 holds its carrier after each of our transmissions: one call in makes one relay
static void test_a_far_repeaters_hang_time_is_not_relayed(void)
{
	uint32_t up_until = 0;
	int keys = 0;

	begin(0);
	for (uint32_t t = 0; t < 60000; t += POLL) {
		now += POLL;
		if (xband_keyed(&x) && x.src == 0) {
			up_until = now + cfg.ch[0].guard_ms - 100;
		}
		const bool h[2] = { t > 500 && t < 3000, now < up_until };
		keys += xband_step(&x, h, h, now) == XBAND_KEY;
	}
	CHECK(keys == 1);
}

// The source's own channel may call again at once: only the transmit channel is guarded
static void test_the_source_can_go_on_at_once(void)
{
	uint32_t t = 0;

	begin(0);
	CHECK(run(true, false, 1000, NULL) == XBAND_KEY);
	CHECK(run(false, false, 1000, NULL) == XBAND_UNKEY);
	CHECK(run(true, false, 1000, &t) == XBAND_KEY && t <= cfg.settle_ms + cfg.ch[0].attack_ms + 2 * POLL);
}

static void test_a_refused_key_waits_for_quiet(void)
{
	begin(0);
	CHECK(run(true, false, 1000, NULL) == XBAND_KEY);
	xband_refused(&x, now);
	CHECK(!xband_keyed(&x) && x.last_end == XBAND_END_REFUSED);
	CHECK(run(true, false, 30000, NULL) == XBAND_NONE);
	run(false, false, 1000, NULL);
	CHECK(run(true, false, 1000, NULL) == XBAND_KEY);
}

static void test_stop(void)
{
	const xband_cfg_t bad = { .ch = { { .attack_ms = 100 }, { .attack_ms = 100 } } };

	begin(0);
	CHECK(xband_stop(&x) == XBAND_NONE);
	CHECK(run(true, true, 5000, NULL) == XBAND_NONE);
	begin(0);
	CHECK(run(true, false, 1000, NULL) == XBAND_KEY);
	CHECK(xband_stop(&x) == XBAND_UNKEY && x.last_end == XBAND_END_STOPPED);
	CHECK(run(true, true, 5000, NULL) == XBAND_NONE);
	CHECK(xband_stop(&x) == XBAND_NONE);
	CHECK(!xband_start(&x, &bad, 0));
	CHECK(run(true, true, 5000, NULL) == XBAND_NONE);
}

// Any signals at any poll times, over the clock's wrap: key and unkey alternate, and no relay outlasts the time-out by
// more than one poll
static void test_random(void)
{
	srand(1);
	for (int r = 0; r < 200; r++) {
		bool keyed = false, h[2] = { false, false };
		uint32_t at = 0;
		int keys = 0;

		begin(0u - 200000u);
		for (int i = 0; i < 20000; i++) {
			uint32_t step = 1u + (uint32_t)(rand() % 40);
			now += step;
			for (int c = 0; c < 2; c++) {
				if (rand() % 100 == 0) {
					h[c] = !h[c];
				}
			}
			xband_act_t a = xband_step(&x, h, h, now);
			CHECK(a != XBAND_KEY || !keyed);
			CHECK(a != XBAND_UNKEY || keyed);
			if (a == XBAND_KEY) {
				keyed = true;
				keys++;
				at = now;
				CHECK(h[x.src]);
			} else if (a == XBAND_UNKEY) {
				keyed = false;
			}
			CHECK(keyed == xband_keyed(&x));
			CHECK(!keyed || now - at < cfg.tot_ms);
		}
		CHECK(keys > 5);
	}
}

// A signal at the squelch's edge, as a walk away from the radio gave: heard for half a second, gone for one, never strong
static void test_weak(void)
{
	const xband_ch_cfg_t one = { .attack_ms = 150, .hang_ms = 300, .guard_ms = 1500, .clear_ms = 2000,
				     .attack_weak_ms = 1000, .hang_weak_ms = 1200 };
	xband_cfg_t c = { .ch = { one, one }, .settle_ms = 100, .tot_ms = 60000 };
	const bool none[2] = { false, false }, a[2] = { true, false };
	uint32_t t = 5000;
	int keys = 0, unkeys = 0;

	CHECK(xband_start(&x, &c, t));
	for (int i = 0; i < 20 * 60; i++, t += 25) {	// 30 s of it: nothing keyed
		keys += xband_step(&x, i % 60 < 20 ? a : none, none, t) == XBAND_KEY;
	}
	CHECK(keys == 0);
	// Weak but steady: taken after a second, and dips of a second don't drop it
	uint32_t from = t;
	while (xband_step(&x, a, none, t) != XBAND_KEY && t - from < 5000) {
		t += 25;
	}
	CHECK(t - from >= 1000 && t - from <= 1050);
	for (int i = 0; i < 10 * 80; i++, t += 25) {	// 1 s heard, 1 s gone, for 20 s
		unkeys += xband_step(&x, i % 80 < 40 ? a : none, none, t) == XBAND_UNKEY;
	}
	CHECK(unkeys == 0 && xband_keyed(&x));
	from = t;
	while (xband_step(&x, none, none, t) != XBAND_UNKEY && t - from < 5000) {
		t += 25;
	}
	CHECK(t - from <= 1250);
	// A strong one that ends: off after the short time, as before
	t += 5000;
	(void)xband_step(&x, none, none, t);
	from = t;
	while (xband_step(&x, a, a, t) != XBAND_KEY && t - from < 5000) {
		t += 25;
	}
	CHECK(t - from <= 200);
	for (int i = 0; i < 100; i++, t += 25) {
		(void)xband_step(&x, a, a, t);
	}
	from = t;
	while (xband_step(&x, none, none, t) != XBAND_UNKEY && t - from < 5000) {
		t += 25;
	}
	CHECK(t - from >= 300 && t - from <= 350);
	// Something else sent on a channel: it isn't taken at once
	t += 5000;
	(void)xband_step(&x, none, none, t);
	xband_sent(&x, 0, t);
	from = t;
	while (xband_step(&x, a, a, t) != XBAND_KEY && t - from < 5000) {
		t += 25;
	}
	CHECK(t - from >= 1500 && t - from < 2000);
}

int main(void)
{
	test_weak();
	test_relay_each_way();
	test_a_noise_burst_does_not_key();
	test_a_flutter_stays_keyed();
	test_the_transmit_channel_is_not_read_while_keyed();
	test_both_at_once();
	test_a_stuck_carrier_times_out_and_stays_locked();
	test_the_timeout_counts_the_whole_relay();
	test_a_far_repeaters_hang_time_is_not_relayed();
	test_the_source_can_go_on_at_once();
	test_a_refused_key_waits_for_quiet();
	test_stop();
	test_random();
	printf(failures ? "xbandTest: %d FAILED\n" : "xbandTest: all passed\n", failures);
	return failures != 0;
}
