// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The spectrum sweep (core/radio/spectrum.c, CONFIG_SPECTRUM) against a fake receiver whose signal strength is a
// function of the frequency tuned: the receiver set up once and then only retuned, a level per point, points out of
// band left without one, the set-up clamped, listen mode (stop on a signal over the threshold, the hysteresis, the hold
// time, skip), the blacklist, a new set-up mid-sweep and the end of the sweep closing the speaker.
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "radio/spectrum.h"

static int failures;
static int checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define START_HZ	145000000u
#define STEP_HZ		25000u
#define PEAK_HZ		(START_HZ + 4u * STEP_HZ)
#define FLOOR_DBM	-120

// ---- fake receiver ----
static struct {
	uint32_t tuned_hz;	// the frequency the chip is on
	uint32_t band_hi;	// the board tunes nothing above this
	int rx_calls, tune_calls;
	radio_bw_t bw;
	bool audio, open;
	int16_t peak_dbm;	// the signal on PEAK_HZ (FLOOR_DBM elsewhere)
} hw;

static bool in_band(uint32_t hz) { return hz <= hw.band_hi; }

static bool f_rx(uint32_t hz, radio_bw_t bw, const subtone_t *t)
{
	(void)t;
	if (!in_band(hz))
		return false;
	hw.rx_calls++;
	hw.tuned_hz = hz;
	hw.bw = bw;
	return true;
}

static bool f_sweep_tune(uint32_t hz)
{
	if (!in_band(hz))
		return false;
	hw.tune_calls++;
	hw.tuned_hz = hz;
	return true;
}

static void f_status(radio_status_t *s)
{
	memset(s, 0, sizeof *s);
	s->rssi_dbm = hw.tuned_hz == PEAK_HZ ? hw.peak_dbm : FLOOR_DBM;
}

static void f_audio(bool on) { hw.audio = on; }
static void f_rx_open(bool on) { hw.open = on; }

static const hal_radio_t radio = {
	.rx = f_rx,
	.sweep_tune = f_sweep_tune,
	.status = f_status,
	.audio = f_audio,
	.rx_open = f_rx_open,
};

const board_t board = { .radio = &radio };

// ---- helpers ----
static uint32_t now;

// Steps the sweep the way the radio task does: each step when due. Stops after n steps
static void run_steps(int n)
{
	for (int i = 0; i < n; i++)
		now += spectrum_run(now);
}

// Runs until the sweep counter passes target (or a step cap)
static void run_sweeps(uint32_t target)
{
	spec_state_t s;
	uint8_t l[SPEC_POINTS_MAX];
	for (int i = 0; i < 10000; i++) {
		spectrum_get(&s, l, 0);
		if (s.sweeps >= target)
			return;
		now += spectrum_run(now);
	}
}

static spec_cfg_t base_cfg(void)
{
	spec_cfg_t c = {
		.start_hz = START_HZ, .step_hz = STEP_HZ, .points = 10, .settle_ms = 5, .bw = RADIO_BW_25K,
		.listen = false, .sq_dbm = -100, .hold_ms = 1500,
	};
	return c;
}

static void fresh(const spec_cfg_t *c)
{
	memset(&hw, 0, sizeof hw);
	hw.band_hi = 0xFFFFFFFFu;
	hw.peak_dbm = -70;
	spectrum_end();
	spectrum_blacklist_clear();
	spectrum_set(c);
	spectrum_begin(now);
}

// ---- tests ----

static void test_sweep_levels(void)
{
	spec_cfg_t c = base_cfg();
	fresh(&c);
	run_sweeps(2);
	spec_state_t s;
	uint8_t l[SPEC_POINTS_MAX];
	spectrum_get(&s, l, c.points);
	CHECK(s.running);
	CHECK(s.listen_hz == 0);
	CHECK(hw.rx_calls == 1);		// set up once ...
	CHECK(hw.tune_calls >= 2 * c.points);	// ... then only retuned
	CHECK(hw.bw == RADIO_BW_25K);
	for (uint16_t i = 0; i < c.points; i++)
		CHECK(spec_lvl_dbm(l[i]) == (i == 4 ? -70 : FLOOR_DBM));
	CHECK(!hw.audio);
}

static void test_settle_time(void)
{
	spec_cfg_t c = base_cfg();
	c.settle_ms = 12;
	fresh(&c);
	run_steps(1);				// takes the set-up
	CHECK(spectrum_run(now) == 12);		// each reading waits for the receiver to settle
}

static void test_out_of_band(void)
{
	spec_cfg_t c = base_cfg();
	fresh(&c);
	hw.band_hi = START_HZ + 5u * STEP_HZ;	// points 6..9 out of band
	run_sweeps(2);
	spec_state_t s;
	uint8_t l[SPEC_POINTS_MAX];
	spectrum_get(&s, l, c.points);
	for (uint16_t i = 0; i < c.points; i++) {
		if (i <= 5)
			CHECK(l[i] != SPEC_LVL_NONE);
		else
			CHECK(l[i] == SPEC_LVL_NONE);
	}
}

static void test_nothing_in_band(void)
{
	spec_cfg_t c = base_cfg();
	fresh(&c);
	hw.band_hi = START_HZ - 1u;
	CHECK(spectrum_run(now) == 50);		// looks again later
	CHECK(hw.rx_calls == 0);
	spec_state_t s;
	uint8_t l[SPEC_POINTS_MAX];
	spectrum_get(&s, l, c.points);
	for (uint16_t i = 0; i < c.points; i++)
		CHECK(l[i] == SPEC_LVL_NONE);
}

static void test_points_clamped(void)
{
	spec_cfg_t c = base_cfg();
	c.points = 0;
	fresh(&c);
	run_sweeps(3);
	spec_state_t s;
	uint8_t l[SPEC_POINTS_MAX];
	spectrum_get(&s, l, SPEC_POINTS_MAX);
	CHECK(l[0] != SPEC_LVL_NONE && l[1] != SPEC_LVL_NONE);
	CHECK(l[2] == SPEC_LVL_NONE);		// two points at least, and no more here

	c.points = 1000;
	fresh(&c);
	run_sweeps(1);
	spectrum_get(&s, l, SPEC_POINTS_MAX);
	CHECK(l[SPEC_POINTS_MAX - 1] != SPEC_LVL_NONE);	// clamped to the panel's width
}

static void test_listen_stop_and_hold(void)
{
	spec_cfg_t c = base_cfg();
	c.listen = true;
	fresh(&c);
	spec_state_t s;
	uint8_t l[SPEC_POINTS_MAX];
	run_steps(8);
	spectrum_get(&s, l, 0);
	CHECK(s.listen_hz == PEAK_HZ);		// stopped on the signal
	CHECK(s.listen_dbm == -70);
	CHECK(hw.audio && hw.open);		// and plays it
	uint32_t sweeps = s.sweeps;

	CHECK(spectrum_run(now) == SPEC_LISTEN_POLL_MS);
	now += 5000;				// a long signal: still here
	run_steps(4);
	spectrum_get(&s, l, 0);
	CHECK(s.listen_hz == PEAK_HZ);
	CHECK(s.sweeps == sweeps);

	hw.peak_dbm = c.sq_dbm - 2;		// under the threshold but within the hysteresis: still loud
	now += 2000;
	run_steps(1);
	spectrum_get(&s, l, 0);
	CHECK(s.listen_hz == PEAK_HZ);

	hw.peak_dbm = c.sq_dbm - 10;		// quiet: plays on for the hold time ...
	run_steps(1);
	now += c.hold_ms - 100;
	run_steps(1);
	spectrum_get(&s, l, 0);
	CHECK(s.listen_hz == PEAK_HZ);
	now += 200;				// ... then sweeps on
	run_steps(1);
	spectrum_get(&s, l, 0);
	CHECK(s.listen_hz == 0);
	CHECK(!hw.audio && !hw.open);
}

static void test_listen_off_never_stops(void)
{
	spec_cfg_t c = base_cfg();
	fresh(&c);
	run_sweeps(3);
	spec_state_t s;
	uint8_t l[SPEC_POINTS_MAX];
	spectrum_get(&s, l, 0);
	CHECK(s.listen_hz == 0);
	CHECK(!hw.audio);
}

static void test_skip(void)
{
	spec_cfg_t c = base_cfg();
	c.listen = true;
	fresh(&c);
	spec_state_t s;
	uint8_t l[SPEC_POINTS_MAX];
	run_steps(8);
	spectrum_get(&s, l, 0);
	CHECK(s.listen_hz == PEAK_HZ);
	spectrum_skip();
	run_steps(1);
	spectrum_get(&s, l, 0);
	CHECK(s.listen_hz == 0);		// left at once, the signal still there
	CHECK(!hw.audio);
	CHECK(s.pos == 5);			// on from the next point
}

static void test_blacklist(void)
{
	spec_cfg_t c = base_cfg();
	c.listen = true;
	fresh(&c);
	CHECK(spectrum_blacklist(PEAK_HZ + 1000u));	// within half a step of the point
	CHECK(spectrum_blacklist_count() == 1);
	run_sweeps(3);
	spec_state_t s;
	uint8_t l[SPEC_POINTS_MAX];
	spectrum_get(&s, l, c.points);
	CHECK(s.listen_hz == 0);		// swept ...
	CHECK(spec_lvl_dbm(l[4]) == -70);	// ... and shown, never stopped on
	CHECK(!hw.audio);

	spectrum_blacklist_clear();
	CHECK(spectrum_blacklist_count() == 0);
	run_sweeps(s.sweeps + 2);
	spectrum_get(&s, l, 0);
	CHECK(s.listen_hz == PEAK_HZ);

	// blacklisting the frequency being played ends it
	CHECK(spectrum_blacklist(PEAK_HZ));
	run_steps(1);
	spectrum_get(&s, l, 0);
	CHECK(s.listen_hz == 0);

	spectrum_blacklist_clear();
	for (int i = 0; i < SPEC_BL_MAX; i++)
		CHECK(spectrum_blacklist(START_HZ + (uint32_t)i * 1000000u));
	CHECK(!spectrum_blacklist(1000000u));	// full
	CHECK(spectrum_blacklist_count() == SPEC_BL_MAX);
}

static void test_new_setup_mid_sweep(void)
{
	spec_cfg_t c = base_cfg();
	c.listen = true;
	fresh(&c);
	run_steps(8);
	spec_state_t s;
	uint8_t l[SPEC_POINTS_MAX];
	spectrum_get(&s, l, 0);
	CHECK(s.listen_hz == PEAK_HZ);

	c.start_hz = 433000000u;		// a new range: playing stops, the levels start over
	c.bw = RADIO_BW_12K5;
	spectrum_set(&c);
	run_steps(1);
	spectrum_get(&s, l, c.points);
	CHECK(s.listen_hz == 0);
	CHECK(!hw.audio);
	CHECK(hw.bw == RADIO_BW_12K5);		// the new filter set up
	CHECK(hw.tuned_hz == 433000000u);
	for (uint16_t i = 1; i < c.points; i++)
		CHECK(l[i] == SPEC_LVL_NONE);
}

static void test_end(void)
{
	spec_cfg_t c = base_cfg();
	c.listen = true;
	fresh(&c);
	run_steps(8);
	CHECK(hw.audio);
	spectrum_end();
	CHECK(!hw.audio && !hw.open);
	spec_state_t s;
	uint8_t l[SPEC_POINTS_MAX];
	spectrum_get(&s, l, 0);
	CHECK(!s.running);
	CHECK(s.listen_hz == 0);
	int tunes = hw.tune_calls;
	CHECK(spectrum_run(now) == 100);	// idle: the receiver is the core's again
	CHECK(hw.tune_calls == tunes);
	spectrum_end();				// twice is harmless
	CHECK(!s.running);
}

static void test_level_encoding(void)
{
	spec_cfg_t c = base_cfg();
	fresh(&c);
	hw.peak_dbm = -200;			// below the scale: kept as the lowest reading, not "none"
	run_sweeps(2);
	spec_state_t s;
	uint8_t l[SPEC_POINTS_MAX];
	spectrum_get(&s, l, c.points);
	CHECK(l[4] == 1);
	hw.peak_dbm = 120;			// above it: the highest
	run_sweeps(s.sweeps + 2);
	spectrum_get(&s, l, c.points);
	CHECK(l[4] == 255);
}

int main(void)
{
	test_sweep_levels();
	test_settle_time();
	test_out_of_band();
	test_nothing_in_band();
	test_points_clamped();
	test_listen_stop_and_hold();
	test_listen_off_never_stops();
	test_skip();
	test_blacklist();
	test_new_setup_mid_sweep();
	test_end();
	test_level_encoding();
	printf("spectrumTest: %d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
