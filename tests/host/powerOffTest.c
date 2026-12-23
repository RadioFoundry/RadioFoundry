// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Switching off during the start-up and letting go of the latch (core/app/power_off.c), on a simulated radio: a knob
// that moves at given times, a supply the latch and the knob hold, and a storage write under way
#include <setjmp.h>
#include <stdio.h>
#include "app/power_off.h"
#include "board.h"
#include "crash/crash.h"
#include "settings/settings.h"
#include "storage/storage.h"

static int failures;
static int checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static jmp_buf left;
enum { LEFT_DEAD = 1, LEFT_REBOOT, LEFT_END };

static uint32_t now, end_ms;
static uint32_t moves[4];		// the knob toggles at these times, from on (0: no more)
static bool latched, external, dirty, locked, lit;
static uint32_t bounce_until;		// the contact alternates every reading until then

static bool knob_at_off(void)
{
	bool off = false;

	for (unsigned i = 0; i < 4 && moves[i] != 0; i++)
		off ^= now >= moves[i];
	return off;
}

static bool switch_off(void)
{
	static bool b;

	b = !b;
	return now < bounce_until ? b : knob_at_off();
}

static void latch(bool on)
{
	if (!on) {
		CHECK(locked);		// no storage write is cut
		CHECK(!dirty);		// and nothing is lost
	}
	latched = on;
}

static void set_backlight(uint8_t pct) { lit = pct != 0; }

static const hal_display_t display = { .set_backlight = set_backlight };
static hal_power_t power = { .latch = latch, .switch_off = switch_off };
const board_t board = { .power = &power, .display = &display };

uint32_t hal_millis(void) { return now; }

void hal_delay_ms(uint32_t ms)
{
	now += ms;
	if (!latched && knob_at_off() && !external)
		longjmp(left, LEFT_DEAD);
	if (now >= end_ms)
		longjmp(left, LEFT_END);
}

bool settings_flush(void) { dirty = false; return true; }
void storage_lock(void) { CHECK(!locked); locked = true; }
void storage_unlock(void) { CHECK(locked); locked = false; }
bool crash_reboot(const hal_system_t *sys, uint8_t mode, uint8_t why)
{
	(void)sys;
	CHECK(mode == HAL_REBOOT_NORMAL && why == CRASH_WHY_POWER_OFF);
	longjmp(left, LEFT_REBOOT);
	return false;
}

static void reset(uint32_t m0, uint32_t m1)
{
	now = 100;
	end_ms = 60000;
	moves[0] = moves[1] = 0;
	bounce_until = 0;
	power.switch_at_start = false;
	(void)power_switched_off();	// a reading at on: no run of "off" left from the test before
	moves[0] = m0;
	moves[1] = m1;
	latched = lit = true;
	external = dirty = locked = false;
}

static int check_at(uint32_t at)
{
	int how = setjmp(left);

	if (how == 0) {
		now = at;
		power_start_check();
	}
	return how;
}

// A button is left to the housekeeping poll
static void test_start_button(void)
{
	reset(50, 0);
	CHECK(check_at(500) == 0 && now == 500 && latched);
}

static void test_start(void)
{
	// On: no time spent
	reset(0, 0);
	CHECK(check_at(500) == 0 && now == 500 && latched && lit);
	// Turned off before the first reading, or between two checks: off within 0.3 s and the wait for the supply
	reset(50, 0);
	dirty = true;
	CHECK(check_at(500) == LEFT_DEAD && now <= 500 + 300 + 500 && !lit && !dirty);
	reset(700, 0);
	CHECK(check_at(500) == 0 && check_at(2000) == LEFT_DEAD);
	// Off for a moment, or a contact still bouncing: the start goes on
	reset(450, 600);
	CHECK(check_at(500) == 0 && now == 600 && latched && lit);
	// and the count starts over: two more polls at off, long after, aren't the knob
	moves[0] = 5000;
	moves[1] = 0;
	now = 5000;
	CHECK(!power_switched_off() && !power_switched_off() && power_switched_off());
	reset(0, 0);
	bounce_until = 1000;
	CHECK(check_at(500) == 0 && latched && lit);
}

static int latch_off(bool knob)
{
	int how = setjmp(left);

	if (how == 0)
		power_latch_off(knob);
	return how;
}

static void test_latch_off(void)
{
	// Off, then on again before the supply is gone: the knob holds the supply, and the radio starts again
	reset(50, 110);
	CHECK(latch_off(true) == LEFT_REBOOT && now >= 100 + POWER_OFF_STAY_MS && !locked);
	// A flat battery with the knob on stays off, and goes when the knob does
	reset(0, 0);
	CHECK(latch_off(false) == LEFT_END && !latched && !locked);
	reset(30000, 0);
	CHECK(latch_off(false) == LEFT_DEAD && now >= 30000);
	// External power holds it: into the charging screen where the radio has one
	reset(50, 0);
	external = power.switch_at_start = true;
	CHECK(latch_off(true) == LEFT_REBOOT);
	reset(50, 0);
	external = true;
	CHECK(latch_off(true) == LEFT_END && !locked);
	// A contact that bounces while external power holds the supply: one reading at on doesn't restart the radio
	reset(50, 0);
	external = true;
	bounce_until = 10000;
	CHECK(latch_off(true) == LEFT_END);
	// A critical battery, the knob on: the supply stays held, and the radio doesn't start again
	reset(0, 0);
	external = true;
	CHECK(latch_off(false) == LEFT_END);
}

int main(void)
{
	if (RFOUNDRY_POWER_BUTTON)
		test_start_button();
	else
		test_start();
	test_latch_off();
	printf("powerOffTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
