// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Switching off with the power switch (power_off.h)
#include "app/power_off.h"
#include "board.h"
#include "crash/crash.h"
#include "hal_time.h"
#include "radio/power_switch.h"
#include "settings/settings.h"
#include "storage/storage.h"

#define SUPPLY_FALL_MS	500	// the latch let go to the supply gone, with room

static pwrsw_t sw;

bool power_switched_off(void)
{
	return pwrsw_off(&sw, RFOUNDRY_POWER_BUTTON, board.power->switch_off());
}

void power_start_check(void)
{
	// A button is held 2 s to switch off: the housekeeping poll counts that
	while (!RFOUNDRY_POWER_BUTTON) {
		if (power_switched_off()) {
			settings_flush();	// what the start-up itself changed
			board.display->set_backlight(0);
			power_latch_off(true);
		}
		if (sw.polls == 0) {
			break;		// on
		}
		hal_delay_ms(PWRSW_POLL_MS);
	}
}

void power_latch_drop(void)
{
	storage_lock();
	board.power->latch(false);
	hal_delay_ms(SUPPLY_FALL_MS);
	storage_unlock();	// still here: a task waiting for the lock would trip the watchdog's stall check
}

void power_latch_off(bool knob)
{
	power_latch_drop();
	hal_delay_ms(POWER_OFF_STAY_MS);
	// Off and still running: external power holds the supply, so restart into the charging screen. On again, for as
	// long as the rule asks: the knob holds it, so start again (else the radio stays up, dark, for good)
	for (uint8_t on = 0;; hal_delay_ms(PWRSW_POLL_MS)) {
		const bool off = board.power->switch_off();
		on = off ? 0 : (uint8_t)(on + (on < PWRSW_KNOB_POLLS));
		if (off ? RFOUNDRY_CHARGE && board.power->switch_at_start : knob && on >= PWRSW_KNOB_POLLS) {
			(void)crash_reboot(board.system, HAL_REBOOT_NORMAL, CRASH_WHY_POWER_OFF);
		}
	}
}
