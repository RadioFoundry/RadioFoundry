// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D168UV power hold, power switch and battery.
//
// PC3 holds the supply on; dropping it turns the radio off. PA0 is the volume knob's power switch, low when on. On USB
// power the radio runs with the knob off too: the switch reads off from the start, and the core shows the charging
// screen (hal_power.h switch_on). D168UV_POWER_SWITCH=0 keeps the radio on whatever the switch says.
// The battery (two Li-ion cells) is read on PC1: mV = counts x 13200 / 4096 (the factory calibration's offset is not
// read yet). The volume knob sets the speaker level in analog, out of the MCU's reach: no volume hook.
#include "d168uv.h"
#include "pins.h"
#include "mcu_io.h"
#include "config.h"
#include "hal_time.h"
#include "power/battery/battery.h"

#ifndef D168UV_POWER_SWITCH
#define D168UV_POWER_SWITCH	1
#endif
#define SWITCH_SAMPLES		10u	// readings in a row with the switch off before believing it
#define BATTERY_SAMPLES		4u

static uint8_t off_count;
static battery_avg_t battery;

bool d168uv_power_switch_level(void)
{
	return mcu_pin_read(PIN_POWER_SWITCH);
}

static void init(void)
{
	mcu_pin_out(PIN_POWER_HOLD, true, false);
	mcu_pin_in(PIN_POWER_SWITCH, MCU_PULL_UP);
	hal_delay_ms(2);
	off_count = mcu_pin_read(PIN_POWER_SWITCH) == POWER_SWITCH_ON ? 0 : SWITCH_SAMPLES;	// the first answer counts
	mcu_pin_in(PIN_CHARGER, MCU_PULL_UP);
	mcu_pin_analog(PIN_BATTERY);
	mcu_pin_analog(PIN_RX_AUDIO);
	mcu_adc_init();
}

static bool switch_off_now(void)
{
	return mcu_pin_read(PIN_POWER_SWITCH) != POWER_SWITCH_ON;
}

// LEDs and backlight off, then the hold released. On USB power the radio keeps running: the core restarts it into the
// charging screen
static void latch(bool on)
{
	if (!on) {
		d168uv_leds_off();
		d168uv_backlight(0);
	}
	mcu_pin_write(PIN_POWER_HOLD, on);
}

static uint32_t battery_read_mv(void)
{
	uint32_t sum = 0;
	for (uint32_t i = 0; i < BATTERY_SAMPLES; i++) {
		sum += mcu_adc_read(ADC_BATTERY);
	}
	return sum * BATTERY_NUM / (BATTERY_DEN * BATTERY_SAMPLES);
}

static uint16_t battery_mv(void)
{
	return battery_avg_mv(&battery, hal_millis(), battery_read_mv);
}

static uint8_t battery_pct(void)
{
	return battery_linear_pct(battery_mv(), BATTERY_EMPTY_MV, BATTERY_FULL_MV);
}

// A few readings in a row at the off level before believing it
static bool switch_on(void)
{
	if (!D168UV_POWER_SWITCH) {
		return true;
	}
	if (switch_off_now()) {
		if (off_count < SWITCH_SAMPLES) {
			off_count++;
		}
	} else {
		off_count = 0;
	}
	return off_count < SWITCH_SAMPLES;
}

static bool charging(void)
{
	return !mcu_pin_read(PIN_CHARGER);
}

const hal_power_t d168uv_power = {
	.init = init,
	.latch = latch,
	.battery_mv = battery_mv,
	.battery_pct = battery_pct,
	.switch_on = switch_on,
	.led = d168uv_led,
	.charging = charging,
	.switch_at_start = D168UV_POWER_SWITCH,
};
