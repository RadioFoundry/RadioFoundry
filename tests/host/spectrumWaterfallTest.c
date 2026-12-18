// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The waterfall's history of sweeps (docs/spec/spectrum.md, Waterfall): one row per completed sweep, newest first.
#include <stdio.h>
#include <string.h>
#include "ui/spectrum_waterfall.h"

static unsigned failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %d: %s\n", __LINE__, #c); } } while (0)

static spectrum_view_t view(unsigned bins, uint32_t sweeps, uint8_t fill)
{
	spectrum_view_t v;
	memset(&v, 0, sizeof v);
	v.active = true;
	v.bins = (uint8_t)bins;
	v.center_hz = 446000000;
	v.step_hz = 12500;
	v.sweeps = sweeps;
	memset(v.level, fill, sizeof v.level);
	return v;
}

static void test_push_and_wrap(void)
{
	spectrum_waterfall_t w;
	spectrum_waterfall_clear(&w);
	CHECK(spectrum_waterfall_count(&w) == 0 && spectrum_waterfall_row(&w, 0) == NULL);
	spectrum_view_t v = view(65, 3, 40);
	// The first view only records the geometry and where the counter stands: no sweep completed under our eyes.
	CHECK(!spectrum_waterfall_update(&w, &v));
	CHECK(spectrum_waterfall_count(&w) == 0);
	for (uint32_t n = 4; n < 4 + SPECTRUM_WATERFALL_ROWS + 5; n++) {
		v = view(65, n, (uint8_t)n);
		CHECK(spectrum_waterfall_update(&w, &v));
	}
	// Full ring: the newest row is the last sweep, the oldest still held is ROWS - 1 sweeps older.
	uint32_t last = 4 + SPECTRUM_WATERFALL_ROWS + 4;
	CHECK(spectrum_waterfall_count(&w) == SPECTRUM_WATERFALL_ROWS);
	CHECK(spectrum_waterfall_row(&w, 0)[0] == (uint8_t)last && spectrum_waterfall_row(&w, 0)[64] == (uint8_t)last);
	CHECK(spectrum_waterfall_row(&w, 1)[0] == (uint8_t)(last - 1));
	CHECK(spectrum_waterfall_row(&w, SPECTRUM_WATERFALL_ROWS - 1)[0] == (uint8_t)(last - SPECTRUM_WATERFALL_ROWS + 1));
	CHECK(spectrum_waterfall_row(&w, SPECTRUM_WATERFALL_ROWS) == NULL);
}

static void test_one_row_per_view(void)
{
	spectrum_waterfall_t w;
	spectrum_waterfall_clear(&w);
	spectrum_view_t v = view(97, 10, 50);
	spectrum_waterfall_update(&w, &v);
	// The same counter again: nothing new.
	CHECK(!spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 0);
	// Several sweeps passed between two frames: one row, the latest readings.
	v = view(97, 14, 77);
	CHECK(spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 1);
	CHECK(spectrum_waterfall_row(&w, 0)[0] == 77 && !spectrum_waterfall_update(&w, &v));
	CHECK(spectrum_waterfall_count(&w) == 1);
}

static void test_geometry_clears(void)
{
	spectrum_waterfall_t w;
	spectrum_view_t v = view(65, 1, 50);
	spectrum_waterfall_clear(&w);
	spectrum_waterfall_update(&w, &v);
	v = view(65, 2, 51);
	CHECK(spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 1);
	// A new spacing or a new point count clears the rows; the next completed sweep starts again.
	v = view(65, 5, 54);
	v.step_hz = 6250;
	CHECK(!spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 0);
	v = view(97, 6, 55);
	v.step_hz = 6250;
	CHECK(!spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 0);
	v.sweeps = 7;
	CHECK(spectrum_waterfall_update(&w, &v) && spectrum_waterfall_row(&w, 0)[96] == 55);
}

static void test_restart_and_stop(void)
{
	spectrum_waterfall_t w;
	spectrum_view_t v = view(65, 8, 50);
	spectrum_waterfall_clear(&w);
	spectrum_waterfall_update(&w, &v);
	v.sweeps = 9;
	CHECK(spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 1);
	// A restart counts sweeps from zero again: older history is dropped, even with the same window.
	v.sweeps = 0;
	CHECK(!spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 0);
	v.sweeps = 1;
	CHECK(spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 1);
	// An inactive analyzer holds nothing.
	v.active = false;
	v.sweeps = 2;
	CHECK(!spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 0);
}

static void test_unread_and_levels(void)
{
	spectrum_waterfall_t w;
	spectrum_view_t v = view(65, 1, SPECTRUM_EMPTY);
	spectrum_waterfall_clear(&w);
	spectrum_waterfall_update(&w, &v);
	v.sweeps = 2;
	v.level[3] = 100;	// -60 dBm
	spectrum_waterfall_update(&w, &v);
	const uint8_t *row = spectrum_waterfall_row(&w, 0);
	CHECK(row[0] == SPECTRUM_EMPTY && row[3] == 100 && row[64] == SPECTRUM_EMPTY);
	// One read bin is too few for a floor
	CHECK(spectrum_waterfall_floor(&w, 0) == SPECTRUM_EMPTY && spectrum_waterfall_floor(&w, 1) == SPECTRUM_EMPTY);
}

static void test_floor(void)
{
	uint8_t row[SPECTRUM_BINS];
	// All equal: that level
	memset(row, 40, sizeof row);
	CHECK(spectrum_waterfall_row_floor(row, 97) == 40);
	// The median ignores a few strong carriers and unread bins
	memset(row, SPECTRUM_EMPTY, sizeof row);
	for (unsigned i = 0; i < 30; i++)
		row[i] = (uint8_t)(50 + i % 5);	// 50..54, six each
	row[30] = row[31] = 150;
	CHECK(spectrum_waterfall_row_floor(row, 97) == 52);
	// Unread bins do not count: the same readings spread over a longer row give the same floor
	CHECK(spectrum_waterfall_row_floor(row, 32) == 52);
	// Levels in different coarse buckets, and the extremes of the range
	memset(row, 0, sizeof row);
	CHECK(spectrum_waterfall_row_floor(row, 20) == 0);
	memset(row, 254, sizeof row);
	CHECK(spectrum_waterfall_row_floor(row, 129) == 254);
	for (unsigned i = 0; i < 129; i++)
		row[i] = (uint8_t)(i < 60 ? 7 : i < 70 ? 8 : 200);
	CHECK(spectrum_waterfall_row_floor(row, 129) == 8);	// 129 readings: the 65th, in the next bucket's edge
	// Few read bins: no floor; exactly the minimum: a floor
	memset(row, SPECTRUM_EMPTY, sizeof row);
	for (unsigned i = 0; i < SPECTRUM_WATERFALL_FLOOR_MIN_READ - 1u; i++)
		row[i * 3] = 60;
	CHECK(spectrum_waterfall_row_floor(row, 97) == SPECTRUM_EMPTY);
	row[90] = 60;
	CHECK(spectrum_waterfall_row_floor(row, 97) == 60);
	// An even count takes the lower median
	memset(row, SPECTRUM_EMPTY, sizeof row);
	for (unsigned i = 0; i < 10; i++)
		row[i] = (uint8_t)(i < 5 ? 30 : 90);
	CHECK(spectrum_waterfall_row_floor(row, 97) == 30);
}

static void test_floor_stored_with_rows(void)
{
	spectrum_waterfall_t w;
	spectrum_view_t v = view(65, 1, 30);
	spectrum_waterfall_clear(&w);
	spectrum_waterfall_update(&w, &v);
	v = view(65, 2, 30);
	v.level[10] = 200;
	spectrum_waterfall_update(&w, &v);
	v = view(65, 3, 55);
	spectrum_waterfall_update(&w, &v);
	CHECK(spectrum_waterfall_floor(&w, 0) == 55 && spectrum_waterfall_floor(&w, 1) == 30);
	CHECK(spectrum_waterfall_floor(&w, 2) == SPECTRUM_EMPTY);	// past the rows held
	// The ring wraps with its floors
	for (uint32_t n = 4; n < 4 + SPECTRUM_WATERFALL_ROWS; n++) {
		v = view(65, n, (uint8_t)(n * 2));
		spectrum_waterfall_update(&w, &v);
	}
	CHECK(spectrum_waterfall_floor(&w, 0) == (uint8_t)((3 + SPECTRUM_WATERFALL_ROWS) * 2));
	CHECK(spectrum_waterfall_floor(&w, SPECTRUM_WATERFALL_ROWS - 1) == 8);
}

static void test_steps(void)
{
	const uint8_t floor = 160 - 105;	// -105 dBm, a UHF floor
	const int16_t squelch = -60;
	CHECK(spectrum_waterfall_step(SPECTRUM_EMPTY, floor, squelch) == 0);
	CHECK(spectrum_waterfall_step(floor, floor, squelch) == 0);
	CHECK(spectrum_waterfall_step(floor - 20, floor, squelch) == 0);	// under the floor
	CHECK(spectrum_waterfall_step(floor + 5, floor, squelch) == 0);
	CHECK(spectrum_waterfall_step(floor + 6, floor, squelch) == 1);
	CHECK(spectrum_waterfall_step(floor + 11, floor, squelch) == 1);
	CHECK(spectrum_waterfall_step(floor + 12, floor, squelch) == 2);
	CHECK(spectrum_waterfall_step(floor + 19, floor, squelch) == 2);
	CHECK(spectrum_waterfall_step(floor + 20, floor, squelch) == 3);
	CHECK(spectrum_waterfall_step(160 - 61, floor, squelch) == 3);	// strong, just under the squelch
	CHECK(spectrum_waterfall_step(160 - 60, floor, squelch) == SPECTRUM_WATERFALL_STEPS - 1);
	CHECK(spectrum_waterfall_step(160 - 20, floor, squelch) == SPECTRUM_WATERFALL_STEPS - 1);
	// A high (VHF) floor above the squelch: noise stays background, a carrier over it gets a bright step
	const uint8_t high = 160 - 72;
	CHECK(spectrum_waterfall_step(high, high, -80) == 0);
	CHECK(spectrum_waterfall_step(high + 3, high, -80) == 0);	// at the squelch, but not over the floor
	CHECK(spectrum_waterfall_step(high + 8, high, -80) == SPECTRUM_WATERFALL_STEPS - 1);
	CHECK(spectrum_waterfall_step(high + 8, high, -40) == 1);
	CHECK(spectrum_waterfall_step(high + 25, high, -40) == 3);
	// No floor: only the squelch shows. An open squelch (-160) shows nothing at all.
	CHECK(spectrum_waterfall_step(160 - 90, SPECTRUM_EMPTY, squelch) == 0);
	CHECK(spectrum_waterfall_step(160 - 60, SPECTRUM_EMPTY, squelch) == SPECTRUM_WATERFALL_STEPS - 1);
	CHECK(spectrum_waterfall_step(160 - 20, floor, -160) == 3);
	CHECK(spectrum_waterfall_step(160 - 20, SPECTRUM_EMPTY, -160) == 0);
}

static void test_pan_shifts(void)
{
	spectrum_waterfall_t w;
	spectrum_view_t v = view(65, 1, 50);
	spectrum_waterfall_clear(&w);
	spectrum_waterfall_update(&w, &v);
	v = view(65, 2, 50);
	for (unsigned i = 0; i < 65; i++)
		v.level[i] = (uint8_t)(50 + i);
	CHECK(spectrum_waterfall_update(&w, &v));
	v = view(65, 3, 50);
	for (unsigned i = 0; i < 65; i++)
		v.level[i] = (uint8_t)(100 + i);
	CHECK(spectrum_waterfall_update(&w, &v));
	// Pan up two steps, no new sweep: the rows keep their readings under the same frequencies
	v.center_hz += 2 * 12500;
	CHECK(!spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 2);
	const uint8_t *r0 = spectrum_waterfall_row(&w, 0), *r1 = spectrum_waterfall_row(&w, 1);
	CHECK(r0[0] == 102 && r0[62] == 164 && r0[63] == SPECTRUM_EMPTY && r0[64] == SPECTRUM_EMPTY);
	CHECK(r1[0] == 52 && r1[62] == 114 && r1[63] == SPECTRUM_EMPTY);
	// Floors follow the new rows: 63 read bins of a ramp, median the 32nd
	CHECK(spectrum_waterfall_floor(&w, 0) == 102 + 31 && spectrum_waterfall_floor(&w, 1) == 52 + 31);
	// Pan down three steps: the other end is exposed
	v.center_hz -= 3 * 12500;
	CHECK(!spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 2);
	r0 = spectrum_waterfall_row(&w, 0);
	CHECK(r0[0] == SPECTRUM_EMPTY && r0[2] == SPECTRUM_EMPTY && r0[3] == 102 && r0[64] == 163);
	CHECK(spectrum_waterfall_floor(&w, 0) == 102 + 30);
	// A sweep completing in the same frame as a pan lands as a new row in the new window
	v.center_hz += 12500;
	v.sweeps = 4;
	memset(v.level, 77, sizeof v.level);
	CHECK(spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 3);
	CHECK(spectrum_waterfall_row(&w, 0)[0] == 77 && spectrum_waterfall_row(&w, 1)[0] == SPECTRUM_EMPTY &&
	      spectrum_waterfall_row(&w, 1)[2] == 102);
}

// A view of the window the rows hold, moved by k steps
static spectrum_view_t panned(const spectrum_waterfall_t *w, int k, uint32_t sweeps, uint8_t fill)
{
	spectrum_view_t v = view(w->bins, sweeps, fill);
	v.center_hz = (uint32_t)((int64_t)w->center_hz + (int64_t)k * 12500);
	return v;
}

static void test_pan_clears(void)
{
	spectrum_waterfall_t w;
	spectrum_view_t v = view(65, 1, 50);
	spectrum_waterfall_clear(&w);
	spectrum_waterfall_update(&w, &v);
	v = view(65, 2, 51);
	spectrum_waterfall_update(&w, &v);
	// A pan of the whole window, or more, leaves nothing to keep; the next sweep starts again
	v = panned(&w, 65, 3, 52);
	CHECK(!spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 0);
	v = panned(&w, 0, 4, 52);
	CHECK(spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 1);
	v = panned(&w, -65, 5, 53);
	CHECK(!spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 0);
	v = panned(&w, 0, 6, 53);
	spectrum_waterfall_update(&w, &v);
	// One bin short of the window: one reading stays
	v = panned(&w, 64, 6, 53);
	CHECK(!spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 1);
	CHECK(spectrum_waterfall_row(&w, 0)[0] == 53 && spectrum_waterfall_row(&w, 0)[1] == SPECTRUM_EMPTY);
	// Not a whole number of steps
	v = panned(&w, 0, 7, 54);
	v.center_hz += 6250;
	CHECK(!spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 0);
	// A pan together with a new spacing clears too, even over a whole number of the old steps
	v = panned(&w, 0, 8, 55);
	spectrum_waterfall_update(&w, &v);
	v = panned(&w, 0, 9, 55);
	spectrum_waterfall_update(&w, &v);
	CHECK(spectrum_waterfall_count(&w) == 2);
	v = panned(&w, 1, 10, 55);
	v.step_hz = 6250;
	CHECK(!spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 0);
	// A restart with a pan clears (the counter fell)
	v = panned(&w, 0, 11, 56);
	spectrum_waterfall_update(&w, &v);
	v = panned(&w, 0, 12, 56);
	spectrum_waterfall_update(&w, &v);
	v = panned(&w, 1, 0, 56);
	CHECK(!spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 0);
}

int main(void)
{
	test_push_and_wrap();
	test_one_row_per_view();
	test_geometry_clears();
	test_restart_and_stop();
	test_unread_and_levels();
	test_floor();
	test_floor_stored_with_rows();
	test_steps();
	test_pan_shifts();
	test_pan_clears();
	printf("spectrumWaterfallTest: %u checks, %u failures\n", checks, failures);
	return failures != 0;
}