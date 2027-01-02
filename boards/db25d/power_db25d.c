// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DB25-D power latch and power key, status LEDs (docs/spec/hardware-db25d.md 3.3).
//
// A mobile on a fixed 13.8 V supply: no battery (CAP_NO_BATTERY), so battery_mv and battery_pct stay NULL and the core
// shows no battery UI. Which ADC channel sees the supply, and at what scale, isn't known yet (10 #10), so there is
// no supply reading either; the diagnostics page shows the raw channels. Volume is digital (VOL key and encoder),
// so volume() is -1.
#include "db25d.h"
#include "pins.h"
#include "platform.h"
#include "config.h"
#include "hal_time.h"
#include "crash/crash.h"
#include "app/watchdog.h"
#include "FreeRTOS.h"
#include "task.h"

#define STANDBY_POLL_US		10000u
#define STANDBY_WAKE_POLLS	5u	// the power key down this many polls in a row (50 ms) is a press, not a bounce
// The restart cause's words (hal_crash.h), which the BL2 tells a restart from a connected supply by. It does in every
// build, so they are written here by address: the crash log, which keeps them otherwise, can be off
#define KEPT			((crash_boot_t *)HRC_CRASH_BOOT)

// The latch is already high here: the BL2 (boot/db25d) holds it once it has decided the radio starts, which is the
// power key down or a restart. The same level again, so the pin doesn't move
static void init(void)
{
#if !CONFIG_CRASH_LOG
	// crash_init() stamps the words otherwise, after it has read them. Unstamped, the BL2 would take every restart (a
	// reboot, the watchdog) for the supply being connected, and wait for the power key
	KEPT->magic = CRASH_BOOT_MAGIC;
	KEPT->soft = 0;
#endif
	hrc_adc_init();
	hrc_pin_out(PIN_POWER_LATCH, true);
	hrc_pin_in(PIN_POWER_KEY);
}

// Whether dropping PTB13 takes the supply away isn't known, and a mobile's 13.8 V stays connected, so "off" doesn't
// return: the transmitter off, the speakers muted (a sound may be playing), the LEDs off, the latch low, then nothing
// but the power key. The scheduler stays held, so no task drives the radio. The hold that switched the radio off is
// still down: once the key has been let go, the next press restarts the radio with the key still down, and the BL2
// holds the latch as at any press. If the supply does go, the loop ends with it and the next press is a cold start.
// The restart cause's words go first: a supply dip can start the chip again with the key up (a vehicle's starter,
// issue #2512) before the memory has lost them, and the BL2 would take that start for a restart and switch the radio
// back on
static void latch(bool on)
{
	if (on) {
		hrc_pin_write(PIN_POWER_LATCH, true);
		return;
	}
	vTaskSuspendAll();
	KEPT->magic = 0;
	KEPT->soft = 0;
	board_rf_safe();
	hrc_pin_write(PIN_SPK_BODY, true);
	hrc_pin_write(PIN_SPK_MIC, true);
	hrc_pin_write(PIN_LED_RED, false);
	hrc_pin_write(PIN_LED_GREEN, false);
	hrc_pin_write(PIN_POWER_LATCH, false);
	bool released = false;
	uint32_t polls = 0;
	for (;;) {
		uint32_t now = hal_millis();
		watchdog_kick(now);		// the idle task never runs here: the hang check counts from this feed
		watchdog_task_pass(now);	// nor the host link's task: a stall restart would switch the radio back on
		hal_delay_us(STANDBY_POLL_US);
		if (hrc_pin_read(PIN_POWER_KEY)) {
			released = true;
			polls = 0;
		} else if (released && ++polls >= STANDBY_WAKE_POLLS) {
			// Marked here too: without the crash log crash_reboot names no reason, and the key can be up again by
			// the time the BL2 reads it
			KEPT->soft = CRASH_BOOT_SOFT_TAG | CRASH_WHY_POWER_KEY;
			(void)crash_reboot(board.system, HAL_REBOOT_NORMAL, CRASH_WHY_POWER_KEY);
			KEPT->soft = 0;		// still here: the restart didn't happen, so off as before
			polls = 0;
		}
	}
}

static int8_t volume(void)
{
	return -1;
}

static bool switch_off(void)
{
	return !hrc_pin_read(PIN_POWER_KEY);
}

static void led(uint8_t which, bool on)
{
	hrc_pin_write(which == LED_RED ? PIN_LED_RED : PIN_LED_GREEN, on);
}

const hal_power_t db25d_power = {
	.init = init,
	.latch = latch,
	.volume = volume,
	.switch_off = switch_off,
	.led = led,
};
