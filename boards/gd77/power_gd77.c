// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-77 power hold (PTE26) and power knob switch (PTA13), battery on ADC0, LEDs (docs/spec/hardware-gd77.md 9). The
// battery scale is the ADC pin voltage times a 3:1 divider. Not measured with a meter: one radio with a freshly charged
// pack read raw 3448, 8.34 V on this scale, where two full Li-ion cells sit (2026-12-13). The reading is averaged, so a
// transmission's dip doesn't reach the low-battery thresholds (board.c) at once. The LED pins are the likelier pair of two
#include "gd77.h"
#include "pins.h"
#include "platform.h"
#include "hal_time.h"
#include "power/battery/battery.h"

#define ADC_REF_MV		3300u	// VDDA (unverified)
#define BAT_DIVIDER_X10		30u	// 3:1, consistent with a full pack (above); not measured with a meter
#define BAT_FULL_MV		8200u	// two Li-ion cells
#define BAT_EMPTY_MV		6600u
#define BAT_CACHE_MS		500u
#define SWITCH_SAMPLES		3
#define OFF_RESET_MS		500u	// after the hold drops with the knob off: the supply should be gone by then
#define RCM_SRS1_SW		(1u << 10)	// k22f_reset_cause(): the last reset was a software one

static bool adc_ok;
static uint16_t bat_raw;
static uint16_t dp2_raw = 0xFFFFu, dp3_raw = 0xFFFFu;	// the two open analog roles, read with the battery
static uint32_t bat_ms;
static bool bat_valid;
static battery_avg_t bat_avg;
static uint8_t off_count;
static bool on_level;	// the knob switch level that means on: the level read at start-up

static void init(void)
{
	k22f_pin_write(PIN_POWER_HOLD, true);
	// The radio runs, so the knob is on now: whatever PTA13 reads here is the on level. The doc said high = on (U),
	// but a first radio (2026-12-06) switched itself off at once with that, so the level is not taken on trust
	on_level = k22f_pin_read(PIN_POWER_SWITCH);
	adc_ok = k22f_adc_init(0) == K22F_OK;
	bat_valid = false;
	bat_avg.valid = false;
	off_count = 0;
}

static bool knob_on(void)
{
	return k22f_pin_read(PIN_POWER_SWITCH) == on_level;
}

// Off: the hold line low. With the knob off that cuts the supply; if something still powers the radio after
// OFF_RESET_MS (unverified: a supply other than the battery), a reset brings it back to its start-up state instead of
// leaving it dark. Not twice in a row: when this start was already that reset, the radio stays down and dark until
// the knob turns it on, rather than restarting every few seconds. With the knob on, the core carries on (app.c)
static void latch(bool on)
{
	k22f_pin_write(PIN_POWER_HOLD, on);
	if (on || knob_on()) {
		return;
	}
	hal_delay_ms(OFF_RESET_MS);
	if (!knob_on() && (k22f_reset_cause() & RCM_SRS1_SW) == 0) {
		k22f_reset();
	}
}

uint16_t gd77_battery_raw(void)
{
	return bat_raw;
}

uint16_t gd77_adc_raw(uint8_t ch)
{
	return ch == ADC_CH_BATTERY ? bat_raw : (ch == ADC_CH_DP2 ? dp2_raw : (ch == ADC_CH_DP3 ? dp3_raw : 0xFFFFu));
}

static uint16_t battery_raw_mv(void)
{
	uint32_t now = hal_millis();
	if (adc_ok && (!bat_valid || now - bat_ms >= BAT_CACHE_MS)) {
		uint16_t raw = k22f_adc_read(0, ADC_CH_BATTERY);
		if (raw != 0xFFFFu) {
			bat_raw = raw;
			bat_valid = true;
		}
		// Here, on the one task that reads the ADC, so no other conversion runs at the same time
		dp2_raw = k22f_adc_read(0, ADC_CH_DP2);
		dp3_raw = k22f_adc_read(0, ADC_CH_DP3);
		bat_ms = now;
	}
	if (!bat_valid) {
		return 0;
	}
	return (uint16_t)((uint32_t)bat_raw * ADC_REF_MV * BAT_DIVIDER_X10 / (4095u * 10u));
}

static uint32_t read_mv(void)
{
	return battery_raw_mv();
}

// 0 until the ADC gave a reading; then the running average, so a reading never pulls it to 0
static uint16_t battery_mv(void)
{
	if (battery_raw_mv() == 0u) {
		return 0;
	}
	return battery_avg_mv(&bat_avg, hal_millis(), read_mv);
}

static uint8_t battery_pct(void)
{
	return battery_linear_pct(battery_mv(), BAT_EMPTY_MV, BAT_FULL_MV);
}

static int8_t volume(void)
{
	return -1;	// the volume knob is analog, on the audio path
}

// The knob switch reads the other level than at start-up for three polls in a row: the radio is being switched off
static bool switch_on(void)
{
	if (!knob_on()) {
		if (off_count < SWITCH_SAMPLES) {
			off_count++;
		}
	} else {
		off_count = 0;
	}
	return off_count < SWITCH_SAMPLES;
}

static void led(uint8_t which, bool on)
{
	k22f_pin_write(which == LED_RED ? PIN_LED_RED : PIN_LED_GREEN, on);
}

const hal_power_t gd77_power = {
	.init = init,
	.latch = latch,
	.battery_mv = battery_mv,
	.battery_pct = battery_pct,
	.volume = volume,
	.switch_on = switch_on,
	.led = led,
};
