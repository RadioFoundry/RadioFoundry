// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DB25-D's standby (power_db25d.c): switched off, the radio clears the restart cause's words before the latch goes
// low, stays off with the hang and stall checks (core/app/watchdog.c) quiet, and restarts at the next press of the
// power key. Built with and without the crash log: without it this file keeps the words the BL2 goes by
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include "db25d.h"
#include "pins.h"
#include "platform.h"
#include "app/watchdog.h"
#include "crash/crash.h"
#include "hal_watchdog.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

#define TIMEOUT_MS	5000u	// the hardware watchdog's

crash_boot_t fake_kept;

static jmp_buf left;
enum { LEFT_RESET = 1, LEFT_HUNG, LEFT_STALLED, LEFT_END };
static uint32_t now_us, end_ms;
static uint32_t down_ms[2], up_ms[2];	// the power key's presses: down from, up from
static uint32_t last_hw_feed_ms, longest_feed_gap_ms;
static bool suspended, rf_safe, latch_high, spk_body_muted, spk_mic_muted, led_red, led_green;
static bool kept_at_drop;		// a restart cause's word was still set when the latch went low
static bool refuse;			// the platform's reboot returns
static uint8_t why;
static crash_boot_t kept_at_reset;

uint32_t hal_millis(void) { return now_us / 1000u; }

// The standby's only wait: the clock moves on and the tick interrupt runs
void hal_delay_us(uint32_t us)
{
	now_us += us;
	uint32_t now = hal_millis();
	uint32_t gap = now - last_hw_feed_ms;
	if (gap > longest_feed_gap_ms) {
		longest_feed_gap_ms = gap;
	}
#if CONFIG_CRASH_LOG
	watchdog_tick();
#endif
	if (now >= end_ms) {
		longjmp(left, LEFT_END);
	}
}

uint32_t hal_watchdog_timeout_ms(void) { return TIMEOUT_MS; }
void hal_watchdog_feed(void) { last_hw_feed_ms = hal_millis(); }
void crash_alive(uint32_t now_ms) { }
// The check's record and restart
void hal_crash_hang(uint8_t kind, uint32_t ms) { longjmp(left, kind == CRASH_KIND_STALL ? LEFT_STALLED : LEFT_HUNG); }

static bool reboot(uint8_t mode)
{
	CHECK(mode == HAL_REBOOT_NORMAL);
	if (refuse) {
		return false;
	}
	kept_at_reset = fake_kept;
	longjmp(left, LEFT_RESET);
}

static const hal_system_t sys = { .reboot = reboot };
const board_t board = { .system = &sys };

#if CONFIG_CRASH_LOG
bool crash_reboot(const hal_system_t *s, uint8_t mode, uint8_t w)
{
	why = w;
	return s->reboot(mode);
}
#endif

void vTaskSuspendAll(void) { suspended = true; }
void board_rf_safe(void) { rf_safe = true; }
void hrc_adc_init(void) { }
void hrc_pin_in(uint8_t pin) { CHECK(pin == PIN_POWER_KEY); }

void hrc_pin_write(uint8_t pin, bool level)
{
	switch (pin) {
	case PIN_POWER_LATCH:
		if (latch_high && !level) {
			kept_at_drop = fake_kept.magic != 0 || fake_kept.soft != 0;
		}
		latch_high = level;
		break;
	case PIN_SPK_BODY:
		spk_body_muted = level;
		break;
	case PIN_SPK_MIC:
		spk_mic_muted = level;
		break;
	case PIN_LED_RED:
		led_red = level;
		break;
	case PIN_LED_GREEN:
		led_green = level;
		break;
	default:
		CHECK(!"a pin the standby doesn't own");
		break;
	}
}

void hrc_pin_out(uint8_t pin, bool level)
{
	CHECK(pin == PIN_POWER_LATCH);
	latch_high = level;
}

bool hrc_pin_read(uint8_t pin)
{
	CHECK(pin == PIN_POWER_KEY);
	uint32_t now = hal_millis();
	for (unsigned i = 0; i < 2; i++) {
		if (now >= down_ms[i] && now < up_ms[i]) {
			return false;
		}
	}
	return true;
}

// Off at 10 s, a sound playing and an LED lit, with the power key still held from switching off until 12 s; then the
// press given. The radio had run, so the restart cause's words are as a start-up leaves them, with a reason from an
// earlier restart that returned. The idle task and the host link's task ran until the standby. How it ended
static int standby(uint32_t press_at, uint32_t press_ms, uint32_t until)
{
	now_us = 10000u * 1000u;
	down_ms[0] = 8000;
	up_ms[0] = 12000;
	down_ms[1] = press_at;
	up_ms[1] = press_at + press_ms;
	end_ms = until;
	suspended = rf_safe = spk_body_muted = spk_mic_muted = kept_at_drop = false;
	latch_high = led_red = led_green = true;
	why = CRASH_WHY_NONE;
	fake_kept.magic = CRASH_BOOT_MAGIC;
	fake_kept.soft = CRASH_BOOT_SOFT_TAG | CRASH_WHY_CPS;
	memset(&kept_at_reset, 0xFF, sizeof kept_at_reset);
	watchdog_idle(hal_millis());
	watchdog_task_pass(hal_millis());
	last_hw_feed_ms = hal_millis();
	longest_feed_gap_ms = 0;
	int how = setjmp(left);
	if (how == 0) {
		db25d_power.latch(false);
	}
	return how;
}

// Ten minutes off: no check restarts the radio, the hardware watchdog is fed, everything is off. The restart cause's
// words were cleared before the latch went low and stay so: a start in that time, the supply dipping with the key up
// (a vehicle's starter, issue #2512), is not a restart to the BL2
static void test_stays_off(void)
{
	refuse = false;
	CHECK(standby(0, 0, 610000u) == LEFT_END);
	CHECK(longest_feed_gap_ms < TIMEOUT_MS / 4u);
	CHECK(suspended && rf_safe && !latch_high);
	CHECK(spk_body_muted && spk_mic_muted && !led_red && !led_green);
	CHECK(!kept_at_drop);
	CHECK(fake_kept.magic == 0 && fake_kept.soft == 0);
}

// A press restarts it, after five minutes off too, marked as software's so the BL2 holds the latch even with the key
// let go by then. A bounce doesn't, nor the hold that switched the radio off
static void test_wake(void)
{
	refuse = false;
	CHECK(standby(20000, 200, 60000u) == LEFT_RESET);
	CHECK(hal_millis() >= 20040u && hal_millis() <= 20070u);
	CHECK(kept_at_reset.soft == (CRASH_BOOT_SOFT_TAG | CRASH_WHY_POWER_KEY));
	CHECK(crash_soft_tagged(kept_at_reset.soft) && kept_at_reset.magic == 0);
#if CONFIG_CRASH_LOG
	CHECK(why == CRASH_WHY_POWER_KEY);	// the next start's reset.why
#endif
	CHECK(standby(300000, 200, 400000u) == LEFT_RESET);
	CHECK(hal_millis() >= 300040u && hal_millis() <= 300070u);
	CHECK(standby(20000, 30, 60000u) == LEFT_END);
	CHECK(standby(0, 0, 11900u) == LEFT_END);	// the key still down from switching off
}

// A restart that returns: the radio stays off, the mark is taken back, and a later press tries again
static void test_reboot_refused(void)
{
	refuse = true;
	CHECK(standby(20000, 200, 60000u) == LEFT_END);
	CHECK(!latch_high);
	CHECK(fake_kept.magic == 0 && fake_kept.soft == 0);
	refuse = false;
}

// Start-up. With the crash log, crash_init() reads the words after this and then stamps them, so they are left
// alone. Without it nothing else stamps them, and the BL2 would take the next restart for the supply being connected
static void test_init(void)
{
	latch_high = false;
	fake_kept.magic = 0x12345678u;
	fake_kept.soft = CRASH_BOOT_SOFT;
	db25d_power.init();
	CHECK(latch_high);
#if CONFIG_CRASH_LOG
	CHECK(fake_kept.magic == 0x12345678u && fake_kept.soft == CRASH_BOOT_SOFT);
#else
	CHECK(fake_kept.magic == CRASH_BOOT_MAGIC && fake_kept.soft == 0);
#endif
}

int main(void)
{
	test_init();
	test_stays_off();
	test_wake();
	test_reboot_refused();
	if (failures) {
		printf("%d failures\n", failures);
		return 1;
	}
	printf("db25dPowerTest: ok\n");
	return 0;
}
