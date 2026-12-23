// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-88 SoC A power switch and latch, battery and volume knob on the ADC, status LEDs.
//
// PTB12 reads high while the volume knob is at off; the latch (PTB13) keeps the radio on. ADC channel 1 is the knob's
// position and channel 2 the battery (2S Li-ion): V = (raw + 9) / 7.7 / 10, from two points on a bench supply
// (453 = 6.00 V, 607 = 8.00 V). A full pack rests at 8.0-8.2 V in this radio (three radios), so 8.0 V reads 100 %. The
// LEDs are on SoC B (gd88_rx2_led).
#include "gd88.h"
#include "pins.h"
#include "platform.h"
#include "audio_pcm.h"
#include "hal_time.h"
#include "power/battery/battery.h"
#include "radio/volume_pot.h"

#define BAT_FULL_MV		8000u
#define BAT_EMPTY_MV		6000u
// The knob: 21 positions (5 % each) over its turn, with a little hysteresis so a knob resting on a boundary doesn't
// flicker between two. It is an audio taper pot: the readings at its quarters, linear between
// them. The ends sit a little inside the stops (0 and 1010 measured), so a knob whose wiper stops a little short still
// reaches silence and the top
static const uint16_t vol_points[5] = { 5, 59, 129, 671, 980 };
static const volume_pot_steps_t vol_cal = { vol_points, 5, 21, 1 };

static battery_avg_t bat;
static volume_pot_t vol_pot;

static uint32_t raw_to_mv(uint16_t raw)
{
	return ((uint32_t)raw + 9u) * 1000u / 77u;	// (raw + 9) / 7.7 x 100
}

static uint32_t read_mv(void)
{
	return raw_to_mv(hrc_adc_read(GD88_ADC_BATTERY));
}

static void init(void)
{
	hrc_adc_init();
	hrc_pin_out(PIN_POWER_LATCH, true);
	hrc_pin_in(PIN_POWER_KEY);
	bat = (battery_avg_t){ 0 };
	vol_pot = (volume_pot_t){ 0 };
}

static void latch(bool on)
{
	hrc_pin_write(PIN_POWER_LATCH, on);
}

static uint16_t battery_mv(void)
{
	return battery_avg_mv(&bat, hal_millis(), read_mv);
}

static uint8_t battery_pct(void)
{
	return battery_linear_pct(battery_mv(), BAT_EMPTY_MV, BAT_FULL_MV);
}

static int8_t volume(void)
{
	return volume_pot_step_percent(&vol_pot, &vol_cal, hrc_adc_read(GD88_ADC_VOLUME));
}

static bool switch_off(void)
{
	return hrc_pin_read(PIN_POWER_KEY);
}

static void led(uint8_t which, bool on)
{
	gd88_rx2_led(which, on);
}

const hal_power_t gd88_power = {
	.init = init,
	.latch = latch,
	.battery_mv = battery_mv,
	.battery_pct = battery_pct,
	.volume = volume,
	.mic_level = HRC_MIC_LEVEL,	// the mic PCM, as on the other HR_C7000 radios
	.switch_off = switch_off,
	.led = led,
};
