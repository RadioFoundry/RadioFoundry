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
	// A pan, a new spacing or a new point count clears the rows; the next completed sweep starts again.
	v = view(65, 3, 52);
	v.center_hz += 12500;
	CHECK(!spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 0);
	v = view(65, 4, 53);
	v.center_hz += 12500;
	CHECK(spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 1);
	v = view(65, 5, 54);
	v.center_hz += 12500;
	v.step_hz = 6250;
	CHECK(!spectrum_waterfall_update(&w, &v) && spectrum_waterfall_count(&w) == 0);
	v = view(97, 6, 55);
	v.center_hz += 12500;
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
	// Steps: unread and below the window are 0, the strongest are the top step, readings at the squelch stand out.
	CHECK(spectrum_waterfall_step(SPECTRUM_EMPTY, 0, -60) == 0);
	CHECK(spectrum_waterfall_step(160 - 135, 0, -60) == 0);			// below -130
	CHECK(spectrum_waterfall_step(160 - 110, 0, -60) == 1);			// -110
	CHECK(spectrum_waterfall_step(160 - 90, 0, -60) == 2);
	CHECK(spectrum_waterfall_step(160 - 65, 0, -60) == 3);			// strong, under the squelch
	CHECK(spectrum_waterfall_step(160 - 60, 0, -60) == SPECTRUM_WATERFALL_STEPS - 1);	// at the squelch
	CHECK(spectrum_waterfall_step(160 - 20, 0, -60) == SPECTRUM_WATERFALL_STEPS - 1);
	// The window follows the dBm offset: -110 dBm is the floor region when the window moved up 40 dB.
	CHECK(spectrum_waterfall_step(160 - 110, 40, -60) == 0);
	CHECK(spectrum_waterfall_step(160 - 90, -40, 0) == 3);
	// A squelch below the window does not light up readings the window floor hides.
	CHECK(spectrum_waterfall_step(160 - 140, 0, -160) == 0);
}

int main(void)
{
	test_push_and_wrap();
	test_one_row_per_view();
	test_geometry_clears();
	test_restart_and_stop();
	test_unread_and_levels();
	printf("spectrumWaterfallTest: %u checks, %u failures\n", checks, failures);
	return failures != 0;
}
