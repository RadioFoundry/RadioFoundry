// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The step lines (drivers/input/steplines): one press per held level change on either edge, bounce ignored, presses and
// gaps long enough for the input engine's debounce, the backlog's limit, one press per N changes, lines independent,
// lines beyond the count ignored
#include <stdio.h>
#include "input/steplines/steplines.h"

static int failures;
static int checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static steplines_t s;

// Scans with the same levels until n scans have passed; returns the presses of line `bit` seen
static int run(uint8_t levels, int n, uint8_t bit)
{
	int presses = 0;
	uint8_t prev = 0;
	for (int i = 0; i < n; i++) {
		uint8_t out = steplines_scan(&s, levels);
		if ((out & bit) && !(prev & bit)) {
			presses++;
		}
		prev = out;
	}
	return presses;
}

static void test_edges(void)
{
	steplines_init(&s, 4, 0x0F);
	CHECK(run(0x0F, 5, 0x01) == 0);		// at rest: nothing
	CHECK(run(0x0E, 5, 0x01) == 1);		// falling edge: one press
	CHECK(run(0x0F, 5, 0x01) == 1);		// rising edge: one more
	CHECK(run(0x0F, 5, 0x0F) == 0);
}

static void test_bounce(void)
{
	steplines_init(&s, 4, 0x0F);
	// A single-scan glitch never counts
	CHECK(steplines_scan(&s, 0x0E) == 0);
	CHECK(steplines_scan(&s, 0x0F) == 0);
	CHECK(run(0x0F, 5, 0x0F) == 0);
	// Two agreeing scans do, and the press comes out on the second scan
	CHECK(steplines_scan(&s, 0x0E) == 0);
	CHECK(steplines_scan(&s, 0x0E) == 0x01);
	CHECK(steplines_scan(&s, 0x0E) == 0x01);	// two scans long
	CHECK(steplines_scan(&s, 0x0E) == 0);
}

// n changes of line `bit`, each held for `hold` scans; returns the presses seen
static int roll(uint8_t *levels, int n, int hold, uint8_t bit)
{
	int presses = 0;
	for (int i = 0; i < n; i++) {
		*levels ^= bit;
		presses += run(*levels, hold, bit);
	}
	return presses;
}

static void test_pacing(void)
{
	steplines_init(&s, 4, 0x00);
	// Three steps two scans apart: each press is two scans long with two scans up after it
	static const uint8_t want[] = { 0, 1, 1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 0, 0 };
	uint8_t lv = 0;
	for (int i = 0; i < (int)sizeof want; i++) {
		if (i < 6 && i % 2 == 0) {
			lv ^= 0x02;
		}
		CHECK(steplines_scan(&s, lv) == (want[i] ? 0x02 : 0));
	}
}

static void test_fast_roll(void)
{
	steplines_init(&s, 4, 0x00);
	// Changes as fast as presses go out: none lost
	uint8_t lv = 0;
	int presses = roll(&lv, 20, STEPLINES_PRESS_SCANS + STEPLINES_GAP_SCANS, 0x04);
	CHECK(presses + run(lv, 20, 0x04) == 20);
	// Twice as fast: the backlog fills, and after the roll no more than its presses follow
	roll(&lv, 40, 2, 0x04);
	CHECK(s.pending[2] <= STEPLINES_BACKLOG);
	CHECK(run(lv, 60, 0x04) <= STEPLINES_BACKLOG);
	CHECK(run(lv, 20, 0x04) == 0);
}

// The input engine's rule: a key changes only when two scans in a row agree
static void test_input_engine(void)
{
	steplines_init(&s, 4, 0x00);
	uint8_t lv = 0, prev = 0, key = 0;
	int downs = 0;
	for (int i = 0; i < 40; i++) {
		if (i < 6 && i % 2 == 0) {
			lv ^= 0x01;
		}
		uint8_t out = steplines_scan(&s, lv);
		if (out == prev && out != key) {
			key = out;
			downs += key != 0;
		}
		prev = out;
	}
	CHECK(downs == 3);
	CHECK(key == 0);
}

static void test_divide(void)
{
	steplines_init(&s, 4, 0x00);
	steplines_set_divide(&s, 4);
	uint8_t lv = 0;
	CHECK(roll(&lv, 3, 5, 0x01) == 0);
	CHECK(roll(&lv, 1, 5, 0x01) == 1);	// the fourth change
	CHECK(roll(&lv, 8, 5, 0x01) == 2);
	// A part count is dropped once the line rests, and kept through a shorter pause
	CHECK(roll(&lv, 3, 5, 0x01) == 0);
	CHECK(run(lv, STEPLINES_DIVIDE_IDLE, 0x01) == 0);
	CHECK(roll(&lv, 1, 5, 0x01) == 0);
	CHECK(roll(&lv, 2, 5, 0x01) == 0);
	CHECK(run(lv, STEPLINES_DIVIDE_IDLE / 2, 0x01) == 0);
	CHECK(roll(&lv, 1, 5, 0x01) == 1);
	// Each line counts its own changes
	CHECK(roll(&lv, 2, 5, 0x01) == 0);
	CHECK(roll(&lv, 2, 5, 0x02) == 0);
	// 0 is one press per change
	steplines_set_divide(&s, 0);
	CHECK(roll(&lv, 1, 5, 0x01) == 1);
}

static void test_independent_lines(void)
{
	steplines_init(&s, 4, 0x0F);
	// Up and left at once: both come out in the same scan
	CHECK(steplines_scan(&s, 0x0A) == 0);
	CHECK(steplines_scan(&s, 0x0A) == 0x05);
	CHECK(steplines_scan(&s, 0x0A) == 0x05);
	CHECK(steplines_scan(&s, 0x0A) == 0);
}

static void test_unused_lines(void)
{
	steplines_init(&s, 2, 0x00);
	// Lines 2 and up are not in use: their changes never press
	CHECK(run(0xFC, 5, 0xFC) == 0);
	CHECK(run(0xFD, 5, 0x01) == 1);
}

int main(void)
{
	test_edges();
	test_bounce();
	test_pacing();
	test_fast_roll();
	test_input_engine();
	test_divide();
	test_independent_lines();
	test_unused_lines();
	printf("steplinesTest: %d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
