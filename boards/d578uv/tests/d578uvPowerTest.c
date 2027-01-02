// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The AT-D578UV's standby (power_d578uv.c): the radio stays off, with the hang and stall checks (core/app/watchdog.c)
// run as the tick interrupt runs them, until the power key is held, and only then restarts
#include <setjmp.h>
#include <stdio.h>
#include <string.h>
#include "d578uv.h"
#include "pins.h"
#include "app/watchdog.h"
#include "crash/crash.h"
#include "hal_crash.h"
#include "hal_watchdog.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

#define TIMEOUT_MS	5000u	// the watchdog's on the AT32

mcu_gpio_t fake_port[5];

static jmp_buf left;
enum { LEFT_RESET = 1, LEFT_HUNG, LEFT_STALLED, LEFT_END };
static uint32_t now_us, end_ms;
static uint32_t down_ms[2], up_ms[2];	// the power key's presses: down from, up from
static uint32_t last_hw_feed_ms, longest_feed_gap_ms;
static bool suspended, rf_safe, outputs_off, rail_on, muted, modem_off, mute_first;
static uint16_t released[5];		// the pins no longer driven, by port
static bool released_early;		// one of them while the rail was still up

static bool is_pin(mcu_gpio_t *p, uint16_t pin, mcu_gpio_t *q, uint16_t want) { return p == q && pin == want; }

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
	watchdog_tick();
	if (now >= end_ms) {
		longjmp(left, LEFT_END);
	}
}

uint32_t hal_watchdog_timeout_ms(void) { return TIMEOUT_MS; }
void crash_alive(uint32_t now_ms) { }
static uint8_t why;
void crash_why(uint8_t w) { why = w; }
static crash_reset_t start;		// why this start happened
const crash_reset_t *crash_reset(void) { return &start; }
// The word the clock's supply keeps: "switched off"
static bool kept_off;
bool mcu_off_kept(void) { return kept_off; }
void mcu_off_keep(bool off) { kept_off = off; }
// The check's record and restart
void hal_crash_hang(uint8_t kind, uint32_t ms) { longjmp(left, kind == CRASH_KIND_STALL ? LEFT_STALLED : LEFT_HUNG); }
void hal_watchdog_feed(void) { last_hw_feed_ms = hal_millis(); }

void NVIC_SystemReset(void) { longjmp(left, LEFT_RESET); }
void vTaskSuspendAll(void) { suspended = true; }
void board_rf_safe(void) { rf_safe = true; }
void d578uv_outputs_off(void) { outputs_off = true; }
void d578uv_audio_off(void) { muted = true; mute_first = !rail_on; }
void d578uv_modem_off(void) { modem_off = muted && rail_on; }	// after the mute, before the rail
void mcu_pin_out(mcu_gpio_t *p, uint16_t pins, bool level, bool od)
{
	if (is_pin(p, pins, PIN_SCT_ENABLE)) {	// a build without DMR has no modem_d578uv.c
		modem_off = !level && muted && rail_on;
	}
	if (is_pin(p, pins, PIN_RAIL)) {
		rail_on = level;
	}
}
void mcu_pin_in(mcu_gpio_t *p, uint16_t pins, mcu_pull_t pull) { }
void mcu_pin_analog(mcu_gpio_t *p, uint16_t pins)
{
	released[p - fake_port] |= pins;
	released_early |= rail_on;
}
void mcu_adc_init(void) { }
uint16_t mcu_adc_read(uint8_t ch) { return 0; }
void d578uv_status_led(uint8_t which, bool on) { }
void d578uv_mic_led(uint8_t which, bool on) { }
uint8_t d578uv_mic_level(void) { return 0; }
bool d578uv_fan_on(void) { return false; }

static bool is_released(mcu_gpio_t *p, uint16_t pin) { return (released[p - fake_port] & pin) == pin; }

void mcu_pin_write(mcu_gpio_t *p, uint16_t pins, bool level)
{
	if (is_pin(p, pins, PIN_RAIL)) {
		rail_on = level;
		mute_first = muted;
	}
	if (is_pin(p, pins, PIN_SPK_MUTE)) {
		muted = level;
	}
}

bool mcu_pin_read(mcu_gpio_t *p, uint16_t pin)
{
	CHECK(is_pin(p, pin, PIN_POWER_KEY));
	uint32_t now = hal_millis();
	for (unsigned i = 0; i < 2; i++) {
		if (now >= down_ms[i] && now < up_ms[i]) {
			return false;
		}
	}
	return true;
}

// Off at 10 s with the power key still held from switching off, until 12 s; then the press given. The idle task and
// the host link's task ran until the standby. How it ended, with the clock there
static int standby(uint32_t press_at, uint32_t press_ms, uint32_t until)
{
	now_us = 10000u * 1000u;
	down_ms[0] = 8000;
	up_ms[0] = 12000;
	down_ms[1] = press_at;
	up_ms[1] = press_at + press_ms;
	end_ms = until;
	suspended = rf_safe = outputs_off = muted = modem_off = mute_first = released_early = false;
	memset(released, 0, sizeof(released));
	rail_on = true;
	watchdog_idle(hal_millis());
	watchdog_task_pass(hal_millis());
	last_hw_feed_ms = hal_millis();
	longest_feed_gap_ms = 0;
	int how = setjmp(left);
	if (how == 0) {
		d578uv_power.latch(false);
	}
	return how;
}

// Ten minutes off: no check restarts the radio, the hardware watchdog is fed, everything is off
static void test_stays_off(void)
{
	CHECK(standby(0, 0, 610000u) == LEFT_END);
	CHECK(longest_feed_gap_ms < TIMEOUT_MS / 4u);
	CHECK(suspended && rf_safe && outputs_off && !rail_on);
}

// Switched off while a sound plays: the amplifier is muted before the rail goes, the baseband is off, and once the rail
// is down no line drives a chip on it. The rail, the hold, the transmit enable and the power key aren't released
static void test_chips_off(void)
{
	CHECK(standby(0, 0, 20000u) == LEFT_END);
	CHECK(muted && mute_first);
	CHECK(modem_off);
	CHECK(!released_early);
	CHECK(is_released(PIN_RF_CS0) && is_released(PIN_RF_CS1) && is_released(PIN_RF_CS2) && is_released(PIN_RF_CS3));
	CHECK(is_released(PIN_AUX_CS) && is_released(PIN_RF_SCLK) && is_released(PIN_RF_SDIO));
	CHECK(is_released(PIN_KT_SCL) && is_released(PIN_KT_SDA) && is_released(PIN_DMR_TX_BURST));
	CHECK(is_released(PIN_GPS_TX) && is_released(PIN_BT_TX) && is_released(PIN_BT_RX));
	CHECK(!is_released(PIN_MIC_LINE9) && !is_released(PIN_MIC_LINE10));
	CHECK(!is_released(PIN_RAIL) && !is_released(PIN_POWER_LATCH) && !is_released(PIN_TX_ENABLE));
	CHECK(!is_released(PIN_POWER_KEY) && !is_released(PIN_SPK_MUTE) && !is_released(PIN_PA_DAC));
}

// A one second hold restarts it, after a minute off too; a shorter press doesn't, nor the press that switched it off
static void test_wake(void)
{
	why = CRASH_WHY_NONE;
	CHECK(standby(20000, 1500, 60000u) == LEFT_RESET);
	CHECK(why == CRASH_WHY_POWER_KEY);	// the next start's reset.why
	CHECK(hal_millis() >= 20990u && hal_millis() <= 21010u);
	CHECK(standby(300000, 1500, 400000u) == LEFT_RESET);
	CHECK(hal_millis() >= 300990u && hal_millis() <= 301010u);
	CHECK(standby(20000, 900, 60000u) == LEFT_END);
}

// The audio is off before the rail comes up, which board_init raises after init()
static void test_start_muted(void)
{
	muted = mute_first = rail_on = false;
	d578uv_power.init();
	CHECK(muted && mute_first);
}

// The supply comes back on a radio that was switched off: to the standby at once, the rail never up, until the power
// key. Any other start goes on, and forgets
static int start_up(uint8_t cause, bool off, uint32_t press_at)
{
	now_us = 0;
	down_ms[0] = up_ms[0] = 0;
	down_ms[1] = press_at;
	up_ms[1] = press_at + 1500u;
	end_ms = 20000;
	start.cause = cause;
	kept_off = off;
	suspended = outputs_off = rail_on = released_early = false;
	last_hw_feed_ms = 0;
	d578uv_power.init();
	int how = setjmp(left);
	if (how == 0) {
		d578uv_off_check();
	}
	return how;
}

static void test_supply_returns(void)
{
	static const uint8_t unasked[] = { CRASH_RESET_POWER, CRASH_RESET_BROWNOUT, CRASH_RESET_PIN, CRASH_RESET_WATCHDOG };
	for (unsigned i = 0; i < sizeof(unasked); i++) {
		CHECK(start_up(unasked[i], true, 100000u) == LEFT_END);
		CHECK(suspended && outputs_off && !rail_on && muted && !released_early && kept_off);
		CHECK(start_up(unasked[i], true, 5000u) == LEFT_RESET && kept_off);	// the key: a software restart, next
		CHECK(start_up(unasked[i], false, 100000u) == 0 && !suspended && !kept_off);
	}
	CHECK(start_up(CRASH_RESET_SOFTWARE, true, 100000u) == 0 && !suspended && !kept_off);
	CHECK(standby(0, 0, 20000u) == LEFT_END && kept_off);	// switched off: kept
}

int main(void)
{
	test_start_muted();
	test_stays_off();
	test_chips_off();
	test_wake();
	test_supply_returns();
	if (failures) {
		printf("%d failures\n", failures);
		return 1;
	}
	printf("d578uvPowerTest: ok\n");
	return 0;
}
