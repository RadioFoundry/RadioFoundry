// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The application: the start-up task brings up the board and starts the core tasks, then stays on as housekeeping
// (power switch watch).
//
// Tasks (FreeRTOS, configMAX_PRIORITIES 7, heap 28 KB on the STM32F405 radios, shared by stacks and queues; stack sizes in
// words):
//   timer service   6   256   FreeRTOS
//   start / house   5,1 512   this file: start-up at 5, then at 1 a power switch poll, the settings saves and the
//                             UI's codeplug writes (storage_job_poll; sleeps nearly always)
//   audio           5   1280  board (DMR): PCM blocks, the vocoder runs here (created at the first DMR call)
//   dmr             5   512   board (DMR): modem events to the DMR call stack's queue or the hotspot's
//   radio           4   768   core/radio: requests, 25 ms status poll, squelch, PTT, TX time-out; 10 ms DMR call
//                             stack poll (512 without DMR); the voice sink / source and the hotspot radio ops
//   input           3   256   core/input: 10 ms key scan, gestures, PTT / monitor straight to the radio core
//   host            3   512   core/hostlink: the host port (USB CDC or a UART): MMDVM hotspot, CPS
//   usb             3   256   drivers/usb: TinyUSB device stack (tud_task)
//   ui              2   -     core/ui: chosen there (keep it at or below 2 and within about 1024 words)
//   idle            0   128   FreeRTOS
// The radio task is above input so a PTT edge is acted on as soon as it is queued; input is above the UI so a busy
// redraw never delays a key scan.
#include "board.h"
#if RFOUNDRY_APP_UPDATE && CONFIG_HOSTLINK
#include "appupdate/app_update_mode.h"
#endif
#include "hal_time.h"
#include "codeplug/codeplug.h"
#include "storage/storage.h"
#include "settings/settings.h"
#include "radio/radio.h"
#include "radio/battery.h"
#include "input/input.h"
#include "ui/ui.h"
#include "ui/ui_svc.h"
#include "config.h"
#if CONFIG_BT
#include "bt/bt.h"
#endif
#if CONFIG_HOSTLINK
#include "hostlink/hostlink.h"
#endif
#if CONFIG_TFTP
#include "net/tftp_codeplug.h"
#endif
#if CONFIG_CPS_OPENFW
#include "cps/cps_openfw.h"
#endif
#include "crash/crash.h"		// crash_reboot, with or without the log
#if CONFIG_CPS_FAST
#include "cps/cps_fast.h"
#endif
#include "FreeRTOS.h"
#include "task.h"

#define START_TASK_PRIORITY	5
#define HOUSE_TASK_PRIORITY	(tskIDLE_PRIORITY + 1)	// below the voice tasks: a flash write can keep the CPU for 100 ms
// words: the radio core's set-up runs here at boot (radio_sm_init, 584 bytes of frame on an HR_C7000 radio, then the APRS
// identity load or a DMR VFO's contact search down to the flash driver); 512 left that radio 88 bytes (make stack-check).
// A board whose deepest start chain needs more (tools/stack_check.py) passes its own START_TASK_STACK
#ifndef START_TASK_STACK
#define START_TASK_STACK	640
#endif
#define HOUSEKEEPING_MS		100
#define CHARGE_POLL_MS		50
#define CHARGE_ON_POLLS		2	// the switch on this many polls in a row (100 ms) ends the charging screen
#define CHARGE_DRAW_MS		5000	// the charge level redrawn
#define POWER_OFF_TX_MS		200	// after the PTT release, before the latch drops
#define POWER_OFF_DEREG_MS	3000	// at most this long for the ARS deregistration (gotcha 7.4)
#define POWER_OFF_STAY_MS	2000	// auto power off: still running this long after the latch dropped = the knob holds it

// knob: the user switched off (or the battery is flat), so the supply is going away whatever happens; otherwise this
// is the UI's auto power off, and the knob may still hold the supply: then the radio carries on and says so
static void power_off(bool knob)
{
	const bool switched = knob && !board.power->switch_on();	// the switch, not a critical battery
	vTaskPrioritySet(NULL, START_TASK_PRIORITY);	// the last save before anything else
	radio_req_ptt(false);		// stop any transmission first
	radio_req_power_off();		// then what has to go out before the supply drops (ARS deregistration)
	hal_delay_ms(POWER_OFF_TX_MS);
	for (unsigned t = 0; t < POWER_OFF_DEREG_MS && radio_power_off_busy(); t += 50) {
		hal_delay_ms(50);
	}
	settings_flush();		// unsaved changes (the debounce hadn't run out yet)
	board.display->set_backlight(0);
	board.power->latch(false);
	for (uint32_t t = 0; knob || t < POWER_OFF_STAY_MS; t += 100) {	// the supply goes away; nothing more to do
		hal_delay_ms(100);
		// External power keeps the radio running: a fresh start shows the charging screen with the switch still off,
		// or starts the radio again when it was switched back on (else the radio stays up, dark, for good)
		if (board.power->switch_at_start && t >= POWER_OFF_STAY_MS &&
		    (!board.power->switch_on() ? knob : switched)) {
			(void)crash_reboot(board.system, HAL_REBOOT_NORMAL, CRASH_WHY_POWER_OFF);
		}
	}
	board.power->latch(true);	// still here: the knob is on
	vTaskPrioritySet(NULL, HOUSE_TASK_PRIORITY);
	radio_req_power_off_cancel();
	input_inject_wake();		// the backlight comes back for the UI's banner
	ui_event_t ev = { .kind = UI_EV_POWER_OFF_FAILED };
	ui_notify(&ev);			// "Couldn't switch off"; the UI waits a whole period again
}

// The stored "Use anyway" (settings_t.cp_flags) mirrors the codeplug's: set when the owner chose it, cleared when a
// codeplug was written since (codeplug_written) or a factory reset (docs/spec/codeplug-native.md 2)
static void accept_sync(void)
{
	codeplug_accept_t a;
	if (!codeplug_accept_take(&a)) {
		return;
	}
	settings_t *st = settings_begin();
	st->cp_flags = a == CODEPLUG_ACCEPT_YES ? (uint8_t)(st->cp_flags | SETTINGS_CP_ACCEPTED)
						: (uint8_t)(st->cp_flags & ~SETTINGS_CP_ACCEPTED);
	settings_end(hal_millis());
}

// Too flat to start: the load of the start-up would pull the supply down and reset the radio, over and over
static bool battery_too_flat(void)
{
	return board_volts() == BOARD_VOLTS_BATTERY && board.power->battery_mv != NULL &&
	       !batt_can_start(board.power->battery_mv(), board.battery_empty_mv);
}

// The switch reads off at start: external power (a charger, a computer) alone runs the radio. The charging screen
// with the supply let go, until the switch has read on for CHARGE_ON_POLLS polls; then a fresh start, or the start
// goes on where the radio can't restart itself. Out of line: its frame stays off the start's deepest chain
static __attribute__((noinline)) void charge_while_off(void)
{
	board.power->latch(false);
	board.display->init();
	board.display->set_backlight(100);
	unsigned on = 0;
	uint32_t done_ms = 0;
	bool done = false;
	for (uint32_t t = 0; on < CHARGE_ON_POLLS; t += CHARGE_POLL_MS) {
		uint8_t level = board_has_battery() ? board.power->battery_pct() : 100u;
		bool now = board.power->charging != NULL &&
			   batt_charged(&done_ms, board.power->charging(), level, CHARGE_POLL_MS);
		if (t % CHARGE_DRAW_MS == 0 || now != done) {
			done = now;
			ui_charge_screen(batt_charge_pct(level, done), !done);
		}
		hal_delay_ms(CHARGE_POLL_MS);
		on = board.power->switch_on() ? on + 1u : 0u;
	}
	(void)crash_reboot(board.system, HAL_REBOOT_NORMAL, CRASH_WHY_POWER_OFF);
	board.power->latch(true);
}

static void startup_task(void *arg)
{
	(void)arg;
	radio_core_locks();
	board_init();
	if (board.power->switch_at_start && !board.power->switch_on()) {
		charge_while_off();
	}
	if (battery_too_flat()) {
		// Five fast red blinks, then off: the screen stays dark, so nothing looks like a start
		for (int i = 0; i < 10 && board.power->led != NULL; i++) {
			board.power->led(LED_RED, (i & 1) == 0);
			hal_delay_ms(100);
		}
		board.power->latch(false);
		for (;;) {
			hal_delay_ms(1000);
		}
	}
	board.display->init();
	board.display->set_backlight(100);
	ui_boot_splash();		// the backlight would show a blank panel until the UI task starts, seconds on some radios
	board.input->init();
#if RFOUNDRY_APP_UPDATE && CONFIG_HOSTLINK
	if (app_update_wanted()) {
		app_update_mode();	// the update keys held: before storage_init and the tasks start writing
	}
#endif
	if (board.flash != NULL && board.flash->late_init && board.flash->init != NULL) {
		board.flash->init();	// a slow mount (NAND): now, with the splash up, not in board_init
	}
	storage_init();			// finishes a codeplug sector rewrite a power cut interrupted
	bool written = false;		// a commit below wrote a new codeplug
#if CONFIG_CPS_FAST
	written = cps_fast_resume();	// and a fast codeplug protocol commit (docs/spec/cps-fast.md 7)
#endif
#if CONFIG_TFTP
	written = tftp_codeplug_resume() || written;	// and a TFTP codeplug write's commit (before the codeplug is read)
#endif
	settings_init();
	settings_t *cp = settings_begin();
	if (written) {
		cp->cp_flags &= (uint8_t)~SETTINGS_CP_ACCEPTED;	// "Use anyway" was for the codeplug replaced
	}
	codeplug_accept((cp->cp_flags & SETTINGS_CP_ACCEPTED) != 0);
	board_rx_ext_set((cp->cp_flags & SETTINGS_CP_RX_EXT) != 0);	// before the radio core checks the stored VFO against the bands
	settings_end(hal_millis());
	codeplug_init();
	// Channels saved under the radio's former power levels (board_t.power_legacy), then the new count saved at once: a
	// second pass would read levels chosen since as former ones. A pass that failed keeps the old count for a rerun
	codeplug_migrate_t mig = codeplug_power_migrate(settings_power_levels_loaded());
	if (mig == CODEPLUG_MIGRATE_FAILED) {
		settings_power_levels_keep_loaded();
	} else if (mig == CODEPLUG_MIGRATE_DONE && !settings_flush()) {
		// The record stays dirty, so the periodic save retries the new count. Until it lands, a start reruns the
		// migration, which leaves the bytes this pass wrote as they are
	}
	board.radio->init();
	radio_core_start();
	input_start();
	ui_start();
#if CONFIG_HOSTLINK
	// The two fields read in place: a settings copy here would stay on this task's stack under the radio core's
	// set-up above, its deepest path (stack-check.md)
	const settings_t *st = settings_begin();
	bool hotspot_allowed = st->hotspot_allowed != 0;
	uint8_t net_flags = st->net_flags;
	settings_end(hal_millis());	// nothing changed: nothing to save
	hostlink_set_hotspot_allowed(hotspot_allowed);
#if CONFIG_TFTP
	tftp_codeplug_allow_write((net_flags & SETTINGS_NET_TFTP_NO_WRITE) == 0);
#else
	(void)net_flags;
#endif
#if CONFIG_CPS_OPENFW
	cps_openfw_start();		// registers the CPS handler with the host link
#endif
	hostlink_start();
#endif	// after the settings: the host link personality depends on them

	vTaskPrioritySet(NULL, HOUSE_TASK_PRIORITY);
	for (;;) {
		hal_delay_ms(HOUSEKEEPING_MS);
		if (!radio_transmitting()) {	// encoding leaves a save little of the CPU: the UI would wait for it
			settings_poll(hal_millis());	// saves here, so no other task waits for the flash
		}
		storage_job_poll();		// and the codeplug writes the UI asks for (save to channel, factory reset)
#if CONFIG_BT
		static uint8_t bt_passes;
		if (++bt_passes >= 1000u / HOUSEKEEPING_MS) {
			bt_passes = 0;
			bt_tick();		// the paired list and the links: Bluetooth's flash writes, off the UI task
		}
#endif
		accept_sync();
		if (!board.power->switch_on() || radio_power_off_wanted()) {
			power_off(true);	// the knob, or the radio core after a long critical battery (battery_off_s)
		} else if (ui_app_power_off_due()) {
			power_off(false);	// Settings > Power saving > Auto power off
		}
	}
}

void app_start(void)
{
#if CONFIG_CRASH_LOG
	crash_init();			// the record of a crash before this start, before anything can crash again
#endif
	xTaskCreate(startup_task, "start", START_TASK_STACK, NULL, START_TASK_PRIORITY, NULL);
}
