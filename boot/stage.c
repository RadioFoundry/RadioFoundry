// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The Cortex-M first stage (boot/README.md, docs/spec/fota.md 5), shared by every platform: at every start, finish or
// begin a FOTA install the record asks for (core/fota/fota_stage.c, the same code the host tests run), then start the
// application behind the stage. Runs on the power hold the radio's loader left, and the clock the board's hook sets up
// (boot/stage_board.h). Reads an image the board stages in its external flash through the board's step. The platform's
// part is boot/<platform>/boot.c (stage_port.h). Never writes below its own pages.
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "stage_platform.h"
#include "stage_port.h"
#include "iflash.h"
#include "hal_fota.h"
#include "stage_board.h"
#include "fota/fota_stage.h"
#include "radio/battery.h"
#include "power/battery/battery.h"
#include "hal_time.h"
#include "loader.h"
#include "boot_gfx.h"
#include "hal_crash.h"
#include "../platform/cortexm/app_need.h"

// The application's vector table, where its flash is mapped (the host tests give their own)
#ifndef STAGE_APP_VECTORS
#define STAGE_APP_VECTORS	((const uint32_t *)(uintptr_t)FOTA_APP_ADDR)
#endif

#define NO_APP_MS	60000u		// with no application and no computer on USB, BL2 turns the radio off after this

extern uint32_t _sbss[], _ebss[], _sdata[], _edata[];
extern uint8_t _boot_sp[];	// the end of the stage's own SRAM: the loader's buffer follows
extern const uint32_t _sidata[];
void boot_main(void);

static uint8_t page[IFLASH_PAGE];
static uint32_t ticks_per_us;
uint32_t stage_core_hz, stage_stub_power;

// The time the shared drivers (adc.c) wait by, from the cycle counter: a first stage has no tick
uint32_t hal_millis(void)
{
	return DWT->CYCCNT / (ticks_per_us * 1000u);
}

void hal_delay_us(uint32_t us)
{
	const uint32_t t0 = DWT->CYCCNT;
	while (DWT->CYCCNT - t0 < us * ticks_per_us) {
	}
}

void hal_delay_ms(uint32_t ms)
{
	while (ms-- > 0) {
		hal_delay_us(1000u);
	}
}

// The library's few functions, built here: the stage links no C library. Kept (used) through link-time optimization,
// which may emit calls to them after it dropped them
__attribute__((used)) void *memcpy(void *d, const void *s, size_t n)
{
	uint8_t *a = d;
	const uint8_t *b = s;
	while (n-- > 0) {
		*a++ = *b++;
	}
	return d;
}

__attribute__((used)) void *memset(void *d, int c, size_t n)
{
	uint8_t *a = d;
	while (n-- > 0) {
		*a++ = (uint8_t)c;
	}
	return d;
}

__attribute__((used)) int memcmp(const void *x, const void *y, size_t n)
{
	const uint8_t *a = x, *b = y;
	for (; n > 0; n--, a++, b++) {
		if (*a != *b) {
			return *a - *b;
		}
	}
	return 0;
}

__attribute__((used)) size_t strlen(const char *s)
{
	size_t n = 0;
	while (s[n] != '\0') {
		n++;
	}
	return n;
}

__attribute__((used)) char *strncpy(char *d, const char *s, size_t n)
{
	size_t i = 0;
	for (; i < n && s[i] != '\0'; i++) {
		d[i] = s[i];
	}
	for (; i < n; i++) {
		d[i] = '\0';
	}
	return d;
}

// The screen, started on first use, so a normal start leaves the panel to the application. shown: the BOOT_SCREEN_*
// on it, SCREEN_OFF before the first. A screen starts bare (boot_gfx.h): the factory screen's line and bar follow
#define SCREEN_OFF	0xFFu
static uint8_t shown = SCREEN_OFF;

static void screen(uint8_t id)
{
	if (shown == SCREEN_OFF) {
		boot_gfx_cmd(BOOT_GFX_CMD_START, 0);
	}
	boot_gfx_cmd(BOOT_GFX_CMD_SCREEN, id);
	shown = id;
}

// The factory screen with the stage's own line: req a TEXT command (boot_gfx.h)
static void factory(const uint8_t *req, uint32_t n)
{
	screen(BOOT_SCREEN_FACTORY);
	boot_gfx_run(req, n);
}

// An install ("Updating") or a rollback ("Restoring", the old image going back) under way, the bar at the part done.
// line: the direction on the screen, none before the first
static void install_progress(uint32_t done, uint32_t total, bool back)
{
	static uint8_t line = SCREEN_OFF;
	if (line != back) {
		static const uint8_t updating[] = { BOOT_GFX_CMD_TEXT, 0, 8, 'U', 'p', 'd', 'a', 't', 'i', 'n', 'g' };
		static const uint8_t restoring[] = { BOOT_GFX_CMD_TEXT, 0, 9, 'R', 'e', 's', 't', 'o', 'r', 'i', 'n', 'g' };
		if (back) {
			factory(restoring, sizeof restoring);
		} else {
			factory(updating, sizeof updating);
		}
		line = back;
	}
	boot_gfx_cmd(BOOT_GFX_CMD_BAR, total != 0 ? (uint8_t)(done * 100u / total) : 0u);
}

// A vector table whose stack is in SRAM and whose reset vector is Thumb code inside the application region
static bool app_ok(const uint32_t *v)
{
	return (v[0] & 0x2FF00003u) == 0x20000000u && (v[1] & 1u) != 0 && v[1] > FOTA_APP_ADDR &&
	       v[1] < (uint32_t)FOTA_AREA_ADDR;
}

// The loader's time and the USB device's (boot/loader.h), from the cycle counter; it feeds the watchdog
uint32_t stub_ms(void)
{
	static uint32_t last, acc, ms;
	stage_feed();
	const uint32_t c = DWT->CYCCNT;
	acc += c - last;
	last = c;
	ms += acc / (ticks_per_us * 1000u);
	acc %= ticks_per_us * 1000u;
	return ms;
}

void stub_delay_ms(uint32_t ms)
{
	const uint32_t t0 = stub_ms();
	while (stub_ms() - t0 < ms) {
	}
}

// The loader's off: the board's off, then, if the switch still powers the radio, sleep until a computer is plugged in
static void off(void)
{
	if (shown != SCREEN_OFF) {
		boot_gfx_cmd(BOOT_GFX_CMD_LIGHT, 0);
	}
	if (&stage_board != NULL && stage_board.power_off != NULL) {
		stage_board.power_off();
	}
	stage_sleep_until_host();
}

// Each loader pass: the power switch, and the no-application LED flashing Morse U (dot dot dash), a pattern the radio
// shows for nothing else. Bit n of NO_APP_MORSE lights unit n of the NO_APP_UNITS-unit cycle
#define NO_APP_UNIT_MS	150u
#define NO_APP_UNITS	14u
#define NO_APP_MORSE	0x75u
static void no_app_poll(void)
{
	stage_power_poll();
	if (&stage_board == NULL) {
		return;
	}
	bool on = (NO_APP_MORSE >> (stub_ms() / NO_APP_UNIT_MS % NO_APP_UNITS) & 1u) != 0;
	if (stage_board.led_no_app != NULL) {
		stage_board.led_no_app(on);
	}
}

// The application asked for the loader: the power switch only. The Morse U means no application, and there is one
static void asked_poll(void)
{
	stage_power_poll();
}

// The application asked for the loader and no computer came: start over, which runs the application
static void restart(void)
{
	NVIC_SystemReset();
}

// The arguments travel in registers: nothing below reads the stage's data, which the copy overwrites
void stage_stub_jump(const uint8_t *img, uint32_t len, uint32_t entry, uint32_t r0, uint32_t r1, uint32_t r2,
		     uint32_t r3)
{
	volatile uint32_t *dst = (volatile uint32_t *)(uintptr_t)STAGE_STUB_RUN;
	const volatile uint32_t *src = (const volatile uint32_t *)(const void *)img;
	for (uint32_t i = 0; i < (len + 3u) / 4u; i++) {
		dst[i] = src[i];
	}
	__DSB();
	__ISB();
	register uint32_t a0 __asm("r0") = r0;
	register uint32_t a1 __asm("r1") = r1;
	register uint32_t a2 __asm("r2") = r2;
	register uint32_t a3 __asm("r3") = r3;
	__asm volatile("msr control, %[zero]\n\t"
		       "isb\n\t"
		       "bx %[pc]\n\t"
		       :
		       : [zero] "r"(0u), [pc] "r"(entry | 1u), "r"(a0), "r"(a1), "r"(a2), "r"(a3)
		       : "memory");
	__builtin_unreachable();
}

// Nothing to start (the board's no-application LED), or the application asked for the loader (asked: the LED dark).
// The loader (boot/loader.h) takes the flash stub from the host over USB (stubtool --rfoundry-enter --write-app) into
// the SRAM above the stage's, so a stub bigger than the application stages fits. The power switch still turns the radio off.
// Off a computer after NO_APP_MS it turns the radio off, or sleeps where the switch keeps it powered, so the battery
// doesn't drain; when asked, it restarts into the application instead
static void no_app(uint32_t hz, const uint8_t *text, uint32_t text_n, bool asked)
{
	static char serial[25];
	stage_core_hz = hz;
	// The radio's bootloader may leave an LED lit: it would tint the no-application LED, and alone it reads as
	// something the radio does (red: transmit)
	if (&stage_board != NULL && stage_board.leds_off != NULL) {
		stage_board.leds_off();
	}
	screen(asked ? BOOT_SCREEN_FACTORY : BOOT_SCREEN_NO_APP);
	if (text != NULL) {
		boot_gfx_run(text, text_n);
	}
	stage_stub_power = &stage_board != NULL && stage_board.stub_power != NULL ? stage_board.stub_power() : 0u;
	stage_power_init(stage_stub_power);
	stage_serial(serial);
	const loader_port_t port = { BOOT_BOARD_ID, serial, STAGE_STUB_RUN, stage_stub_ok, stage_stub_enter,
				     &stage_board != NULL ? stage_board.usb_attach : NULL,
				     asked ? asked_poll : no_app_poll, asked ? restart : off, asked };
	loader_run(&port, _boot_sp, STAGE_STUB_MAX, NO_APP_MS);
}

// Too flat to begin an install, never a reason not to start the application: the reading has no calibration offset here
static bool battery_low(void)
{
	return BOOT_BATTERY && &stage_board != NULL && stage_board.battery_mv != NULL &&
	       !batt_can_start(stage_board.battery_mv(), stage_board.battery_empty_mv);
}

#if BOOT_BATTERY
// The charging screen's line and bar: "Charging 62%" (at most 99 until the charger is done: batt_charge_pct), or
// "Charged" and a full bar once done latched (batt_charged). Without a level (no battery reading or no full voltage) the words alone
// The voltage's level, 100 without a battery reading or a full voltage
static uint8_t charge_pct(void)
{
	if (stage_board.battery_mv == NULL || stage_board.battery_full_mv == 0) {
		return 100u;
	}
	return battery_linear_pct(stage_board.battery_mv(), stage_board.battery_empty_mv, stage_board.battery_full_mv);
}

static void charge_level(uint8_t level, bool done)
{
	static const char words[2][9] = { "Charging", "Charged" };
	uint8_t req[3 + 13] = { BOOT_GFX_CMD_TEXT, 0, 0 };
	uint32_t n = 0;
	for (const char *w = words[done]; *w != '\0'; w++) {
		req[3 + n++] = (uint8_t)*w;
	}
	if (stage_board.battery_mv != NULL && stage_board.battery_full_mv != 0) {
		const uint32_t pct = batt_charge_pct(level, done);
		if (!done) {
			req[3 + n++] = ' ';
			if (pct >= 10u) {
				req[3 + n++] = (uint8_t)('0' + pct / 10u % 10u);
			}
			req[3 + n++] = (uint8_t)('0' + pct % 10u);
			req[3 + n++] = '%';
		}
		boot_gfx_cmd(BOOT_GFX_CMD_BAR, (uint8_t)pct);
	}
	req[2] = (uint8_t)n;
	boot_gfx_run(req, 3u + n);
}

// The switch off at start: external power alone runs the radio. The supply let go and the charging screen with the
// charge level (redrawn every CHARGE_DRAW_POLLS), until the switch has read on for CHARGE_ON_POLLS polls in a row;
// then a fresh start. A pending install waits for it
#define CHARGE_POLL_US		10000u
#define CHARGE_ON_POLLS		10u
#define CHARGE_DRAW_POLLS	500u	// 5 s
#define CHARGE_LEVEL_POLLS	50u	// the battery read every 0.5 s
static void charge_while_off(void)
{
	if (&stage_board == NULL || stage_board.switch_off == NULL || !stage_board.switch_off()) {
		return;
	}
	if (stage_board.power_off != NULL) {
		stage_board.power_off();
	}
	screen(BOOT_SCREEN_CHARGING);
	uint32_t done_ms = 0;
	bool done = false;
	uint8_t level = charge_pct();
	for (uint32_t on = 0, t = 0; on < CHARGE_ON_POLLS; t++) {
		if (t % CHARGE_LEVEL_POLLS == 0) {
			level = charge_pct();
		}
		const bool now = stage_board.charging != NULL &&
				 batt_charged(&done_ms, stage_board.charging(), level, CHARGE_POLL_US / 1000u);
		if (t % CHARGE_DRAW_POLLS == 0 || now != done) {
			done = now;
			charge_level(level, done);
		}
		stage_feed();
		hal_delay_us(CHARGE_POLL_US);
		on = stage_board.switch_off() ? 0u : on + 1u;
	}
	NVIC_SystemReset();
}
#endif

// The chip has less memory than the firmware was built for
static void chip_short(uint32_t hz)
{
	static const uint8_t large[] = { BOOT_GFX_CMD_TEXT, 0, 16, 'I', 'n', 'v', 'a', 'l', 'i', 'd', ' ', 'F', 'i', 'r', 'm', 'w',
					 'a', 'r', 'e', BOOT_GFX_CMD_TEXT, 1, 9, 'T', 'o', 'o', ' ', 'L', 'a', 'r', 'g', 'e' };
	no_app(hz, large, sizeof large, false);
}

// The KB from base up to end, as a field of the memory words (app_need.h)
#define NEED_KB(end, base)	(((end) - (base) + 1023u) / 1024u)

void boot_main(void)
{
	if (&stage_board != NULL && stage_board.safe != NULL) {
		stage_board.safe();
	}
	for (uint32_t *p = _sdata, *q = (uint32_t *)(uintptr_t)_sidata; p < _edata; p++, q++) {
		*p = *q;
	}
	for (uint32_t *p = _sbss; p < _ebss; p++) {
		*p = 0;
	}
	extern const uint32_t boot_vectors[];
	SCB->VTOR = (uint32_t)(uintptr_t)boot_vectors;
	__DSB();
	stage_feed();
	uint32_t hz = &stage_board != NULL && stage_board.clock != NULL ? stage_board.clock() : 0u;
	hz = hz != 0 ? hz : STAGE_RESET_HZ;
	ticks_per_us = hz / 1000000u;
	CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
	DWT->CYCCNT = 0;
	DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
	// Before the record and the restart word are read: on a smaller part of the family both lie past its end
	if (app_mem_short(stage_mem_have(), NEED_KB(BOOT_KEPT_ADDR, 0x20000000u) << 16 |
					    NEED_KB(FOTA_AREA_ADDR + FOTA_AREA_SIZE, 0x08000000u))) {
		chip_short(hz);
	}
#if BOOT_BATTERY
	charge_while_off();
#endif
	const fota_stage_io_t io = { &iflash_fota.app, &iflash_fota.area, page, stage_feed, BOOT_BOARD_ID,
				    FOTA_APP_ADDR, &stage_board != NULL ? stage_board.image : NULL, install_progress, battery_low };
	const uint8_t st = fota_stage_run(&io);
	stage_feed();
	const uint32_t *v = STAGE_APP_VECTORS;
	// A swap the flash stopped leaves half of each image: no start until one is whole
	if (st == FOTA_ST_WRITING || st == FOTA_ST_ROLLBACK || !app_ok(v)) {
		no_app(hz, NULL, 0, false);
	}
	// An application built for a part of the family with more memory than this chip has
	if (v[APP_VEC_MARK] == APP_MARK && app_mem_short(stage_mem_have(), v[APP_VEC_NEED])) {
		chip_short(hz);
	}
	// The application asked for the loader (HAL_REBOOT_LOADER): once, the word cleared first
	if (crash_loader_asked(&((crash_boot_t *)(uintptr_t)(BOOT_KEPT_ADDR + sizeof(crash_record_t)))->soft)) {
		static const uint8_t waiting[] = { BOOT_GFX_CMD_TEXT, 0, 14, 'W', 'a', 'i', 't', 'i', 'n', 'g', ' ', 'f', 'o', 'r',
						   ' ', 'P', 'C' };
		no_app(hz, waiting, sizeof waiting, true);
	}
	// Dark before the application: its panel reset shows white until its first frame
	if (shown != SCREEN_OFF) {
		boot_gfx_cmd(BOOT_GFX_CMD_LIGHT, 0);
	}
	// The application starts with interrupts masked (boot_reset): its reset handler sets its own up
	SCB->VTOR = FOTA_APP_ADDR;
	__DSB();
	__ISB();
	// The stack moves and the jump follows in one piece: nothing of this frame is used after the move
	__asm volatile("msr msp, %0\n\tbx %1" : : "r"(v[0]), "r"(v[1]) : "memory");
	for (;;) {
	}
}
