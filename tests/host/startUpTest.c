// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The start-up task (core/app/app.c, built in here) against the volume knob: turned off before the start-up or during any
// of its steps, the radio switches off, after the step under way and never with a change unsaved. The steps are
// stand-ins that note their order
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include "FreeRTOS.h"
#define tskIDLE_PRIORITY	0
static void vTaskPrioritySet(void *task, uint32_t priority) { (void)task; (void)priority; }
#include "app/app.c"

static int failures;
static int checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

typedef enum {
	BOARD, DISPLAY, INPUT, MOUNT, STORAGE, SETTINGS, CODEPLUG, MIGRATE, APRS, RADIO, CORE, INPUT_TASK, UI, STEPS,
} step_t;

#define UP_TO(s)	((2u << (s)) - 1u)

static jmp_buf dead;
static unsigned done;		// the steps run, a bit each
static step_t off_in;		// the knob is turned off during this step
static bool knob_off, latched, dirty, locked, deregistered;
static bool on_again;		// the knob is turned on again once the latch has dropped
static bool flat;		// the battery is critical once the radio runs
static bool auto_off;		// the UI's auto power off is due, once
static uint32_t now;

enum { RAN = 0, DIED, STAYED, RESTARTED };	// how a run ended

static void step(step_t s)
{
	CHECK((done & ~((1u << s) - 1u)) == 0);		// in order, once
	done |= 1u << s;
	now += 400;
	if (s == off_in)
		knob_off = true;
}

// The board
static void display_init(void) { step(DISPLAY); }
static void input_init(void) { step(INPUT); }
static bool flash_init(void) { step(MOUNT); return true; }
static void radio_init(void) { step(RADIO); }
static unsigned lit_at;		// the steps run when the backlight first came on, 0 while it stays dark
static void set_backlight(uint8_t pct) { if (pct != 0 && lit_at == 0) lit_at = done; }
static bool switch_off(void) { return knob_off; }
static void latch(bool on)
{
	CHECK(on || (locked && !dirty));
	latched = on;
	if (!on && on_again)
		knob_off = false;
}

static const hal_display_t display = { .init = display_init, .set_backlight = set_backlight };
static const hal_input_t input = { .init = input_init };
static const hal_flash_t flash = { .init = flash_init, .late_init = true };
static const hal_radio_t radio = { .init = radio_init };
static hal_power_t power = { .latch = latch, .switch_off = switch_off };
const board_t board = {
	.caps = CAP_NO_BATTERY, .display = &display, .input = &input, .flash = &flash, .radio = &radio, .power = &power,
};
void board_init(void) { step(BOARD); }

void hal_delay_ms(uint32_t ms)
{
	now += ms;
	if (!latched && knob_off)
		longjmp(dead, DIED);
	if (now > 60000u)
		longjmp(dead, STAYED);
}

uint32_t hal_millis(void) { return now; }

// The core's steps
bool storage_init(void) { step(STORAGE); return true; }
settings_load_t settings_init(void) { step(SETTINGS); return SETTINGS_DEFAULTS; }
codeplug_source_t codeplug_init(void) { step(CODEPLUG); return CODEPLUG_BUILTIN; }
codeplug_migrate_t codeplug_power_migrate(uint8_t from) { (void)from; step(MIGRATE); dirty = true; return CODEPLUG_MIGRATE_NONE; }
void aprs_dst_publish(void) { step(APRS); }
void radio_core_start(void) { step(CORE); }
void input_start(void) { step(INPUT_TASK); }
void ui_start(void) { step(UI); }

static settings_t set;
static uint8_t stored;		// the cp_flags in flash
static crash_reset_t start;	// why this start happened
const crash_reset_t *crash_reset(void) { return &start; }
settings_t *settings_begin(void) { return &set; }
void settings_end(uint32_t now_ms) { (void)now_ms; }
bool settings_flush(void) { dirty = false; stored = set.cp_flags; return true; }
void settings_poll(uint32_t now_ms) { (void)now_ms; dirty = false; stored = set.cp_flags; }
uint8_t settings_power_levels_loaded(void) { return 0; }
void settings_power_levels_keep_loaded(void) { }
void storage_lock(void) { locked = true; }
void storage_unlock(void) { locked = false; }
void storage_job_poll(void) { }
void codeplug_accept(bool on) { (void)on; }
bool codeplug_accept_take(codeplug_accept_t *a) { (void)a; return false; }
void radio_core_locks(void) { }
bool radio_transmitting(void) { return false; }
void radio_req_ptt(bool on) { (void)on; }
void radio_req_power_off(void) { deregistered = true; }
bool radio_power_off_busy(void) { return false; }
void radio_req_power_off_cancel(void) { }
bool radio_power_off_wanted(void) { return flat; }
void ui_boot_splash(void) { }
static int boot_texts;
void ui_boot_text(void) { boot_texts++; CHECK(done == UP_TO(CODEPLUG)); }
bool ui_notify(const ui_event_t *ev) { (void)ev; return true; }
bool ui_app_power_off_due(void) { const bool due = auto_off; auto_off = false; return due; }
void input_inject_wake(void) { }
void crash_init(void) { }
bool crash_reboot(const hal_system_t *sys, uint8_t mode, uint8_t why)
{
	(void)sys; (void)mode; (void)why; longjmp(dead, RESTARTED); return false;
}
void rtos_task_create(TaskFunction_t fn, const char *name, configSTACK_DEPTH_TYPE words, void *arg, UBaseType_t prio,
		      StackType_t *stack, StaticTask_t *tcb, TaskHandle_t *handle)
{
	(void)fn; (void)name; (void)words; (void)arg; (void)prio; (void)stack; (void)tcb; (void)handle;
}

// The start-up with the knob turned off during a step (STEPS: never), and how it ended
static int run_to_end(step_t off)
{
	int how = setjmp(dead);

	if (how == RAN) {
		done = 0;
		now = 0;
		knob_off = dirty = locked = deregistered = false;
		lit_at = 0;
		latched = true;
		set.cp_flags = stored;
		(void)power_switched_off();	// a poll at on: no count left from the run before
		off_in = off;
		startup_task(NULL);
	}
	return how;
}

static bool run(step_t off) { return run_to_end(off) == DIED; }


int main(void)
{
	CHECK(!run(STEPS) && done == UP_TO(UI) && latched && boot_texts == 1);
	// Before the mount: nothing after the input runs
	for (int s = BOARD; s <= INPUT; s++)
		CHECK(run((step_t)s) && done == UP_TO(INPUT));
	// During the mount or a later step that writes: they all end, and the radio is never set up
	for (int s = MOUNT; s <= APRS; s++)
		CHECK(run((step_t)s) && done == UP_TO(APRS) && !deregistered);
	// Later: the housekeeping poll, with the radio core's own switching off
	for (int s = RADIO; s <= UI; s++)
		CHECK(run((step_t)s) && done == UP_TO(UI) && deregistered);
	// Turned on again before the supply is gone: the radio restarts, from the start-up check and from the poll alike
	on_again = true;
	CHECK(run_to_end(INPUT) == RESTARTED);
	CHECK(run_to_end(UI) == RESTARTED);
	on_again = false;
	// A critical battery with the knob at on: off for good, as a restart would only drain it again
	flat = true;
	CHECK(run_to_end(STEPS) == STAYED && !latched && deregistered);
	flat = false;
	// The splash: a second from its last draw, over the millisecond counter's wrap too
	CHECK(ui_splash_holds(1599, 600) && !ui_splash_holds(1600, 600) && !ui_splash_holds(5600, 600));
	CHECK(ui_splash_holds(100, 0xFFFFFF00u) && !ui_splash_holds(1000, 0xFFFFFF00u));

	// A radio that remembers a switch-off (a mobile on a supply that comes and goes)
	power.remember_off = true;
	stored = SETTINGS_CP_ACCEPTED;
	start.cause = CRASH_RESET_POWER;
	CHECK(!run(STEPS) && done == UP_TO(UI) && latched);	// never switched off: it starts
	CHECK(lit_at == UP_TO(SETTINGS));			// lit once the settings say it wasn't switched off
	CHECK(run(UI) && stored == (SETTINGS_CP_ACCEPTED | SETTINGS_CP_OFF));
	// The supply comes back, or any start software didn't ask for: off again, and the radio is never set up
	static const uint8_t unasked[] = { CRASH_RESET_POWER, CRASH_RESET_BROWNOUT, CRASH_RESET_PIN, CRASH_RESET_WARM,
					   CRASH_RESET_WATCHDOG, CRASH_RESET_UNKNOWN };
	for (unsigned i = 0; i < sizeof(unasked); i++) {
		start.cause = unasked[i];
		CHECK(run_to_end(STEPS) == STAYED && !latched && done == UP_TO(SETTINGS));
		CHECK(lit_at == 0);				// nothing shows on a radio that stays off
		CHECK(stored == (SETTINGS_CP_ACCEPTED | SETTINGS_CP_OFF));
	}
	// The power button's wake is a software restart: it starts, and forgets at once
	start.cause = CRASH_RESET_SOFTWARE;
	CHECK(!run(STEPS) && done == UP_TO(UI) && latched && stored == SETTINGS_CP_ACCEPTED);
	CHECK(lit_at == UP_TO(DISPLAY));			// the power key: lit at once
	start.cause = CRASH_RESET_POWER;
	CHECK(!run(STEPS) && done == UP_TO(UI) && latched);
	// An auto power off the radio couldn't carry out leaves nothing behind
	auto_off = true;
	CHECK(run_to_end(STEPS) == STAYED && latched && stored == SETTINGS_CP_ACCEPTED);
	// A radio that doesn't remember starts whatever the record says
	power.remember_off = false;
	stored = SETTINGS_CP_OFF;
	start.cause = CRASH_RESET_POWER;
	CHECK(!run(STEPS) && done == UP_TO(UI) && latched && lit_at == UP_TO(DISPLAY));
	stored = 0;
	CHECK(run(UI) && stored == 0);
	printf("startUpTest: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
