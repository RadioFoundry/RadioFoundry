// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A dirty run leaves gfx_flush as several panel spans of at most GFX_FLUSH_ROWS, covering those rows with no gap or
// overlap. One changed row stays one span. The armed rest runs between spans only once the flush has lasted
// GFX_FLUSH_BUSY_MS: the clock and the rest are fakes, so this needs no radio and no RTOS.
#include <stdio.h>
#include <string.h>
#include "ui/gfx.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

#define PANEL_W	160
#define PANEL_H	128

#define MAX_SPANS	32
static struct { uint16_t y0, y1; } spans[MAX_SPANS];
static int nspans;
static uint32_t now_ms;
static int step_ms;
static int rests;

static uint32_t fake_now(void) { return now_ms; }
static void fake_rest(void) { rests++; }

static void d_init(void) {}
static void d_backlight(uint8_t p) { (void)p; }
static void d_flush(const void *fb, uint16_t y0, uint16_t y1)
{
	(void)fb;
	if (nspans < MAX_SPANS) {
		spans[nspans].y0 = y0;
		spans[nspans].y1 = y1;
	}
	nspans++;
	now_ms += (uint32_t)step_ms;
}

static const hal_display_t disp = {
	.width = PANEL_W, .height = PANEL_H, .bpp = 16, .init = d_init, .flush = d_flush, .set_backlight = d_backlight,
};

static void reset_capture(void)
{
	nspans = 0;
	rests = 0;
	now_ms = 0;
}

// Spans i onward are the dirty rows y0..y1-1: in order, no gap, no overlap, none taller than a chunk.
// Returns the span index after the band.
static int expect_band(int i, int y0, int y1)
{
	int y = y0;
	int parts = 0;
	while (y < y1) {
		CHECK(i < nspans);
		if (i >= nspans)
			return -1;
		CHECK(spans[i].y0 == (uint16_t)y);
		int h = (int)spans[i].y1 - (int)spans[i].y0;
		CHECK(h > 0 && h <= GFX_FLUSH_ROWS);
		CHECK(spans[i].y1 <= (uint16_t)y1);
		y = spans[i].y1;
		i++;
		parts++;
	}
	CHECK(y == y1);
	CHECK(parts == (y1 - y0 + GFX_FLUSH_ROWS - 1) / GFX_FLUSH_ROWS);
	return i;
}

static unsigned paint_n;

static void dirty(int y, int h)
{
	// A new color each call, so a row painted by an earlier case still counts as changed
	paint_n++;
	color_t c = (color_t)(paint_n * 0x0841u);
	if (c == 0)
		c = 1;
	gfx_fill(0, y, PANEL_W, h, c);
}

int main(void)
{
	CHECK(gfx_init(&disp));
	gfx_flush_arm(fake_now, fake_rest);
	gfx_clear(RGB565(0, 0, 0));
	step_ms = 0;
	gfx_flush();	// the first frame is all dirty; the hashes then match

	// More rows than one chunk: several spans, together the dirty run and nothing else.
	reset_capture();
	dirty(10, GFX_FLUSH_ROWS + 8);
	gfx_flush();
	CHECK(nspans > 1);
	CHECK(expect_band(0, 10, 10 + GFX_FLUSH_ROWS + 8) == nspans);
	CHECK(rests == 0);	// the fake clock did not move, so a long run in rows still adds no tick

	// Exactly one chunk stays one span. One more row splits.
	reset_capture();
	dirty(4, GFX_FLUSH_ROWS);
	gfx_flush();
	CHECK(nspans == 1 && expect_band(0, 4, 4 + GFX_FLUSH_ROWS) == 1);
	reset_capture();
	dirty(4, GFX_FLUSH_ROWS + 1);
	gfx_flush();
	CHECK(nspans == 2 && expect_band(0, 4, 4 + GFX_FLUSH_ROWS + 1) == 2);

	// Two dirty runs with a clean gap stay two runs, each chunked.
	reset_capture();
	dirty(0, 20);
	dirty(50, 20);
	gfx_flush();
	{
		int i = expect_band(0, 0, 20);
		i = expect_band(i, 50, 70);
		CHECK(i == nspans);
	}

	// One changed row is one span of that row, and a clock step inside it does not rest: there is no next chunk.
	reset_capture();
	step_ms = 1000;
	dirty(90, 1);
	gfx_flush();
	CHECK(nspans == 1 && spans[0].y0 == 90 && spans[0].y1 == 91);
	CHECK(rests == 0);

	// Two chunks whose first piece finishes under the bound do not rest before the second.
	reset_capture();
	step_ms = GFX_FLUSH_BUSY_MS - 1;
	dirty(0, GFX_FLUSH_ROWS * 2);
	gfx_flush();
	CHECK(nspans == 2 && rests == 0);

	// Three chunks, each long enough that the flush has passed the bound before the third: one rest, between
	// chunks, not after the last.
	reset_capture();
	step_ms = 200;
	CHECK(200 < GFX_FLUSH_BUSY_MS && 400 >= GFX_FLUSH_BUSY_MS);
	dirty(8, GFX_FLUSH_ROWS * 2 + 4);
	gfx_flush();
	CHECK(nspans == 3 && rests == 1);
	CHECK(expect_band(0, 8, 8 + GFX_FLUSH_ROWS * 2 + 4) == 3);

	if (fails) {
		printf("gfxFlushChunkTest: %d failed\n", fails);
		return 1;
	}
	printf("gfxFlushChunkTest: ok\n");
	return 0;
}
