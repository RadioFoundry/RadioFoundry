// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RT-4D power: the LEDs and the battery sense.
//
// The power switch is mechanical: it feeds the regulators, so there is no MCU
// latch to hold and no power key for the firmware to read (schematic RT4DDLT01
// V2.1, sheet 2-3). What the MCU can see is the pack through the divider on
// PB2 (ADC1_IN20): 300k over 47k, 7.383:1. Charging shows on the LED only; the
// charger's status does not reach the MCU.
#include <stdint.h>
#include "board.h"
#include "pins.h"
#include "platform.h"
#include "hal_time.h"
#include "rt4d_math.h"

#define LED_RED_BIT	AT32_PIN(13)
#define LED_GREEN_BIT	AT32_PIN(14)
#define BATT_CH		20		// PB2, ADC1_IN20
#define DIV_TOP		300u	// R530, kOhm
#define DIV_BOT		47u	// R531, kOhm
#define VREF_MV		3300u

static void power_init(void)
{
	at32_pin_out(GPIOA, LED_RED_BIT | LED_GREEN_BIT, false, false);
	at32_pin_analog(GPIOB, AT32_PIN(2));
	at32_adc_init();
}

static void latch(bool on)
{
	(void)on;	// mechanical switch: nothing to hold
}

// The pack moves slowly and the ADC is noisy: sample it once a minute, not on every UI frame and
// radio poll. Both entry points share the cache, so a frame's battery_mv and battery_pct agree.
#define BATT_PERIOD_MS	60000u

static uint16_t battery_mv_read(void)
{
	// Four reads, not one: a single conversion moves the displayed percent by
	// a step on noise alone, which looked like the battery display "smearing".
	uint32_t sum = 0;
	for (uint8_t i = 0; i < 4; i++) {
		sum += at32_adc_read(BATT_CH);
	}
	uint32_t counts = sum / 4u;
	uint32_t pin_mv = counts * VREF_MV / 4095u;
	return (uint16_t)(pin_mv * (DIV_TOP + DIV_BOT) / DIV_BOT);
}

static uint32_t batt_ms;
static uint16_t batt_mv;
static uint16_t batt_last_mv;
static uint8_t batt_pct;
static bool batt_have;

static void battery_refresh(void)
{
	uint32_t now = hal_millis();
	if (batt_have && now - batt_ms < BATT_PERIOD_MS) {
		return;
	}
	batt_ms = now;
	batt_have = true;
	batt_mv = battery_mv_read();
	(void)rt4d_battery_apply(batt_mv, &batt_last_mv, &batt_pct);
}

static uint16_t battery_mv(void)
{
	battery_refresh();
	return batt_mv;
}

static uint8_t battery_pct(void)
{
	battery_refresh();
	return batt_pct;
}

static int8_t volume(void)
{
	return -1;	// the volume knob is analogue in the audio path, not an MCU input
}

static bool switch_on(void)
{
	return true;	// the switch cuts the regulators; when we run, it is on
}

static void led(uint8_t which, bool on)
{
	if (which == LED_RED) {
		at32_pin_write(GPIOA, LED_RED_BIT, on);
	} else if (which == LED_GREEN) {
		at32_pin_write(GPIOA, LED_GREEN_BIT, on);
	}
}

static uint8_t mic_level(void)
{
	return 0;
}

const hal_power_t rt4d_power = {
	.init = power_init,
	.latch = latch,
	.battery_mv = battery_mv,
	.battery_pct = battery_pct,
	.volume = volume,
	.switch_on = switch_on,
	.led = led,
	.mic_level = mic_level,
};
