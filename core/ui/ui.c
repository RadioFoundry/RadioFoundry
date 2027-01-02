// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The UI task: boot splash, the frame pacing, the backlight, and the glue between the RTOS and the UI's behavior in
// ui_app.c (which the host simulator runs without an RTOS). Reads the radio view and posts requests; never touches
// the radio hardware.
//
// Backlight: full on any key, a banner or an emergency, and while the radio does something the user would want to see
// (radio_view_wakes: a call that plays, an open FM squelch, their own transmission; never ARS, ACKs or other data the
// radio sends or takes on its own); dims to a fifth after the time-out (Settings > Display, default 30 s), off after
// four times that. When it is off, the first key only wakes the screen (PTT and MONITOR still work: the input layer
// sends them to the radio directly).
#include "board.h"
#include "app/image_stamp.h"
#include "hal_time.h"
#include "FreeRTOS.h"
#include "task.h"
#include "app/rtos_static.h"
#include "ui.h"
#include "ui_app.h"
#include "ui_nav.h"
#include "ui_screens.h"
#include "ui_svc.h"
#include "input/input.h"
#include "radio/radio.h"
#include "radio/battery.h"
#include "radio/scan.h"
#include "config.h"
#include "radio/host_tx.h"
#include "app/watchdog.h"

#ifndef RFOUNDRY_RELEASE
#define RFOUNDRY_RELEASE ""
#endif

#define UI_TASK_PRIORITY	(tskIDLE_PRIORITY + 1)	// below the radio and input tasks
// List screens and Find: about 1.2 KB measured on the host, plus the driver. The static stack check's deepest chain
// needs up to 1720 bytes on the STM32
// radios, the same on macOS and in CI now that the link order is sorted (gotchas 13.10); the quick screen's tiles and
// the dual Home's layout table (dual_choose) live in frames of their own to stay below it, as a 4 bpp panel's palette
// lookup adds 48 bytes under every fill. 516 words (2064 bytes) hold that with the port overhead and the 128 byte margin.
// Every word here is RAM on all radios: raise it only by what the check shows
#ifndef UI_TASK_STACK_WORDS		// a board may set more (board.mk) for a deeper chain on its platform
#define UI_TASK_STACK_WORDS	516
#endif

#define SPLASH_POLL_MS		20
#define FRAME_MIN_MS		50	// at most 20 redraws a second
#define HOST_TX_FRAME_MS	1000	// while a host transmits
// Keys still waiting put a redraw off, so a burst of keys costs one: a changed list repaints most of a large panel
// (a full frame of a 240x320 panel on an 8-bit bus costs tens of ms). Not longer than this, so the screen keeps up
// with a held key
#define FRAME_DEFER_MS		300
// The idle task runs below this one and feeds the watchdog (watchdog.md 4): keys that come faster than the work
// they cause (Find on a full codeplug, a filtered list of 1024 contacts) never let this task wait. After this long
// busy it rests (ui_rest), so the idle task's gap stays far below the hang check whatever the work costs. A flush counts
// too: it rests between its bands (gfx_set_rest), as one frame of a large panel outlasts the hang check while DMR TX
// leaves this task a tenth of the CPU
#define BUSY_MAX_MS		250
// A rest ends once the idle task has run, or after this long: while the vocoder and the radio keep the CPU busy, a
// sleep of one tick often ends before the idle task gets in
#define REST_MAX_MS		100

static radio_view_t view;	// static: too large for a modest task stack
static uint8_t backlight_now = 0xFF;
static uint8_t key_light_now = 0xFF;	// the level last given to set_key_light
static volatile uint8_t brightness_override;	// one byte: written by the debug link's task, read here
static uint32_t radio_active_ms;
static ui_app_status_t status;
static uint32_t splash_ms;	// when the splash was last drawn (hal_millis)
static uint32_t rested;	// the last time this task waited (hal_millis)
static TaskHandle_t ui_handle;

// After BUSY_MAX_MS without a wait: sleep until the idle task has fed the watchdog (watchdog.md 4). Only this task
// rests: another that flushes (the stub entry's banner, from the host link task) must not sleep mid-frame and let this
// task draw over it
static void ui_rest(void)
{
	if (xTaskGetCurrentTaskHandle() != ui_handle || hal_millis() - rested < BUSY_MAX_MS)
		return;
	uint32_t feeds = watchdog_state()->feeds;
	for (uint32_t t0 = hal_millis(); watchdog_state()->feeds == feeds && hal_millis() - t0 < REST_MAX_MS;)
		vTaskDelay(1);
	rested = hal_millis();
}

void ui_crit_enter(void) { taskENTER_CRITICAL(); }
void ui_crit_exit(void) { taskEXIT_CRITICAL(); }

void ui_brightness_override(uint8_t pct)
{
	brightness_override = pct;
}

static uint8_t brightness(void)
{
	uint8_t o = brightness_override;
	return o != 0 ? o : ui_app_brightness();
}

static void set_backlight(uint8_t pct)
{
#if CONFIG_BACKLIGHT_TEST
	int16_t hold = ui_app_backlight_hold();
	if (hold >= 0)
		pct = (uint8_t)hold;	// the backlight tests have it
	if (ui_app_take_backlight_reapply())
		backlight_now = key_light_now = 0xFF;
#endif
	if (pct != backlight_now) {
		backlight_now = pct;
		board.display->set_backlight(pct);
	}
	if (board.display->set_key_light != NULL) {
		// Lit at the level in effect, override included; it follows the brightness setting too
		uint8_t k = batt_key_light(pct, brightness());
		if (k != key_light_now) {
			key_light_now = k;
			board.display->set_key_light(k);
		}
	}
}

// What a key or start-up wakes the light to: the set brightness, or the low battery cap. Full first and the cap in
// the same pass flashed the screen and the key light (on only at the set brightness, batt_key_light)
static uint8_t backlight_wake(void)
{
	return radio_backlight_pct(brightness(), 0);
}

static uint8_t backlight_target(uint32_t now)
{
	uint32_t idle = input_idle_ms();
	uint32_t since_radio = now - radio_active_ms;
	if (since_radio < idle)
		idle = since_radio;
	// Dim and off times from the radio's settings (Display > Backlight Dim/Off), dimmer on a low battery
	return radio_backlight_pct(brightness(), idle);
}

const char *ui_screen_name(void)
{
	return status.screen != NULL ? status.screen : "home";
}

uint8_t ui_backlight(void)
{
	return (backlight_now > 100u) ? 100u : backlight_now;	// 0xFF: not set yet, full at start-up
}

void ui_get_status(ui_app_status_t *st)
{
	*st = status;
	// Before the first frame nothing is filled in
	if (st->screen == NULL)
		st->screen = "home";
	if (st->banner == NULL)
		st->banner = "";
	if (st->toast == NULL)
		st->toast = "";
	if (st->query == NULL)
		st->query = "";
}

static void ui_task(void *arg)
{
	(void)arg;
	bool have_fb = gfx_width() > 0;	// set up with the splash (ui_boot_message): again would lose its palette
	input_event_t ev;

	ui_app_init(&view);
	rested = hal_millis();
	gfx_set_rest(ui_rest);
	set_backlight(backlight_wake());
	while (ui_splash_holds(hal_millis(), splash_ms) || (board.boot_busy != NULL && board.boot_busy()))
		vTaskDelay(pdMS_TO_TICKS(SPLASH_POLL_MS));
	while (input_next(&ev, 0))
		;	// keys pressed during the splash are dropped
	radio_get_view(&view);
	radio_view_for_screen(&view);
	ui_app_status(&status);

	uint32_t serial = radio_view_serial() - 1u;
	uint32_t last_draw = 0;
	bool dirty = true;
	bool changed = false;	// something to show that waits for its turn (gfx_redraw_now)
	uint16_t stop_number = 0;
	uint32_t stop_hz = 0;
	radio_active_ms = hal_millis();
	for (;;) {
		uint32_t now = hal_millis();
		// Dual watch isn't followed: Home shows both channels, and it can run for days
		bool scanning = view.scan == SCAN_ZONE || view.scan == SCAN_VFO;
		uint32_t wait = gfx_pass_wait_ms(dirty, gfx_held(now), now - last_draw, FRAME_MIN_MS,
						 gfx_idle_ms(scanning && backlight_now != 0));
		ui_rest();
		// Nothing queued and a wait: input_next blocks until a key or the time-out, and the idle task gets in
		bool rests = wait != 0 && !input_pending();
		bool got = input_next(&ev, wait);
		if (rests)
			rested = hal_millis();
		// The view before the key: the radio core may have changed while this task waited (the VFO turned off from
		// the host link, a scan stopping, a channel change from the debug link), and a key read against the old view
		// sends the wrong request (a VFO step the core drops on a channel)
		uint32_t s = radio_view_serial();
		if (s != serial) {
			serial = s;
			radio_get_view(&view);
			radio_view_for_screen(&view);
			if (got)
				ui_app_set_view(&view);	// the key acts on the view as it is now
		}
		if (got) {
			bool was_off = backlight_now == 0;
#if CONFIG_BACKLIGHT_TEST
			was_off = was_off && ui_app_backlight_hold() < 0;	// a key wakes the light, but not in the tests
#endif
			set_backlight(backlight_wake());
			if (!was_off || ui_app_key_while_dark(&ev))
				ui_app_key(&ev);
			dirty = true;
		}
		now = hal_millis();
		s = radio_view_serial();
		if (s != serial) {	// and after it: what the key changed shows in this pass
			serial = s;
			radio_get_view(&view);
			radio_view_for_screen(&view);
		}
		if (radio_view_wakes(&view))
			radio_active_ms = now;
		// While a host transmits a frame a second at most (radio/host_tx.h): the timer is all that changes, and a redraw
		// costs the codec 30 ms
		if (ui_app_tick(&view, now) && (!radio_host_tx() || now - last_draw >= HOST_TX_FRAME_MS))
			changed = true;
		// A scan stop: the channel or frequency it listens on. A scan that holds a signal or pauses redraws as usual
		bool moving = (view.scan == SCAN_ZONE || view.scan == SCAN_VFO) &&
			      (view.scan_phase == SCAN_PH_LISTEN || view.scan_phase == SCAN_PH_PROBE);
		bool new_stop = view.channel_number != stop_number || view.ch.rx_hz != stop_hz;
		stop_number = view.channel_number;
		stop_hz = view.ch.rx_hz;
		if (changed && gfx_redraw_now(moving && backlight_now != 0, new_stop, now - last_draw)) {
			changed = false;
			dirty = true;
		}
		if (ui_app_take_wake())
			radio_active_ms = now;
		set_backlight(backlight_target(now));

		if (dirty && have_fb && now - last_draw >= FRAME_MIN_MS && !gfx_held(now) &&
		    (!input_pending() || now - last_draw >= FRAME_DEFER_MS)) {
			dirty = false;
			last_draw = now;
			gfx_frame_begin();
			ui_app_draw();
			gfx_flush();
		} else if (!have_fb) {
			dirty = false;
		}
		ui_app_status(&status);
	}
}

void ui_boot_message(const char *line1, const char *line2)
{
	if (!gfx_init(board.display))
		return;
	ui_layout_init();
	gfx_frame_begin();
	// the release name when this is one (v26.11), else the commit
	ui_draw_splash(image_stamp_display(), RFOUNDRY_RELEASE[0] != '\0' ? RFOUNDRY_RELEASE : RFOUNDRY_GIT, line1, line2);
	gfx_flush();
	splash_ms = hal_millis();
}

void ui_boot_splash(void)
{
	ui_boot_message("", "");
}

// Not inlined: its lines would stay on the start-up task's stack through the radio's set-up, its deepest part
__attribute__((noinline)) void ui_boot_text(void)
{
	char line1[17], line2[17];
	bool again = false;
	ui_svc_boot_text(line1, line2);
#if CONFIG_DISPLAY_FLIP
	// The first splash came before the settings: drawn again the way up they say
	again = ui_svc_setting_get(UI_SET_DISPLAY_FLIP) != 0;
	if (again)
		ui_apply_setting(UI_SET_DISPLAY_FLIP, 1);
#endif
	if (again || line1[0] != '\0' || line2[0] != '\0')
		ui_boot_message(line1, line2);
}

void ui_start(void)
{
	RTOS_TASK(ui_task, "ui", UI_TASK_STACK_WORDS, NULL, UI_TASK_PRIORITY, &ui_handle);
}
