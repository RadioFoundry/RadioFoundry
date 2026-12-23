// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D890UV power hold, power key, battery and volume knob.
//
// PC3 holds the supply on; the radio's bootloader leaves it high, and dropping it turns the radio off. The volume knob's
// power switch is PA0: low while on, high once the knob is turned off. The battery (two Li-ion cells) is read on
// PC1: mV = counts x 13200 / 4096, plus the factory calibration's offset (radio_d890uv.c). The volume knob is a pot on
// PC2. The LEDs (PE3-PE5) are the radio file's, which knows what the path pins and the LEDs share.
#include "d890uv.h"
#include "pins.h"
#include "mcu_io.h"
#include "config.h"
#include "hal_time.h"
#include "power/battery/battery.h"

#define BATTERY_SAMPLES		4u
// The charge estimate's ends: 3.2 V and 4.1 V a cell (no discharge curve measured yet)
#define BATTERY_EMPTY_MV	6400u
#define BATTERY_FULL_MV		8200u
// The volume pot's range in counts: silent at or below VOL_MIN, full at or above VOL_MAX
#define VOL_MIN			0x78u
#define VOL_MAX			0xF60u

static battery_avg_t battery;
static int16_t battery_offset_mv;

static void init(void)
{
	mcu_pin_out(PIN_POWER_HOLD, true, false);
	mcu_pin_in(PIN_POWER_SWITCH, MCU_PULL_UP);
	mcu_pin_analog(PIN_BATTERY);
	mcu_pin_analog(PIN_VOLUME);
	mcu_adc_init();
}

void d890uv_battery_offset(int16_t mv)
{
	battery_offset_mv = mv;
}

// LEDs and backlight off, then the hold released. A radio still running is the core's to restart (core/app/power_off.c)
static void latch(bool on)
{
	if (!on) {
		d890uv_leds_off();
		d890uv_backlight(0);
	}
	mcu_pin_write(PIN_POWER_HOLD, on);
}

static uint32_t battery_read_mv(void)
{
	uint32_t sum = 0;
	for (uint32_t i = 0; i < BATTERY_SAMPLES; i++) {
		sum += mcu_adc_read(ADC_BATTERY);
	}
	int32_t mv = (int32_t)(sum * BATTERY_NUM / (BATTERY_DEN * BATTERY_SAMPLES)) + battery_offset_mv;
	return mv > 0 ? (uint32_t)mv : 0;
}

static uint16_t battery_mv(void)
{
	return battery_avg_mv(&battery, hal_millis(), battery_read_mv);
}

static uint8_t battery_pct(void)
{
	return battery_linear_pct(battery_mv(), BATTERY_EMPTY_MV, BATTERY_FULL_MV);
}

static int8_t volume(void)
{
	uint32_t v = mcu_adc_read(ADC_VOLUME);
	if (v <= VOL_MIN) {
		return 0;
	}
	if (v >= VOL_MAX) {
		return 100;
	}
	return (int8_t)((v - VOL_MIN) * 100u / (VOL_MAX - VOL_MIN));
}

// PA0 high = the knob off. The level now; the core's rule debounces it (radio/power_switch.h)
static bool switch_off(void)
{
	return mcu_pin_read(PIN_POWER_SWITCH);
}

const hal_power_t d890uv_power = {
	.init = init,
	.latch = latch,
	.battery_mv = battery_mv,
	.battery_pct = battery_pct,
	.volume = volume,
	.switch_off = switch_off,
	.led = d890uv_led,
};
