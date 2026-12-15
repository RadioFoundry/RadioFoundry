// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-88 SoC A power key and latch, battery and volume knob on the ADC, status LEDs.
//
// PTB12 reads high while the power key is pressed; the latch (PTB13) keeps the radio on. The radio is switched on with
// the volume knob, so PTB12 is most likely the knob's switch contact; it is handled as a key all the same: once seen
// low, a high reading switches the radio off. A knob that holds the line high while on never does that. ADC channel 1
// is the knob's position and channel 2 the battery (2S Li-ion): V = (raw + 9) / 7.7 / 10, from two points on a bench
// supply (453 = 6.00 V, 607 = 8.00 V). A full pack rests at 8.0-8.2 V in this radio (three radios), so 8.0 V reads
// 100 %. A battery reading below 50 means the supply is going: the radio switches off. The LEDs are on SoC B
// (gd88_rx2_led).
#include "gd88.h"
#include "pins.h"
#include "platform.h"
#include "audio_pcm.h"
#include "hal_time.h"
#include "power/battery/battery.h"
#include "radio/volume_pot.h"

// TODO(gd88): unknown, needs a radio: whether PTB12 is the knob's contact or a key
#define KEY_OFF_POLLS		3u	// pressed this many polls in a row (100 ms each) before believing it
#define BAT_GONE_RAW		50u
#define BAT_GONE_SAMPLES	10u	// a second of readings below it
#define BAT_FULL_MV		8000u
#define BAT_EMPTY_MV		6000u
// The knob: 21 positions (5 % each) over its turn, with a little hysteresis so a knob resting on a boundary doesn't
// flicker between two. It is an audio taper pot: the readings at its quarters, linear between
// them. The ends sit a little inside the stops (0 and 1010 measured), so a knob whose wiper stops a little short still
// reaches silence and the top
static const uint16_t vol_points[5] = { 5, 59, 129, 671, 980 };
static const volume_pot_steps_t vol_cal = { vol_points, 5, 21, 1 };

static battery_avg_t bat;
static uint8_t off_count, gone_count;
static bool seen_on;		// the key was seen released
static volume_pot_t vol_pot;
// What the knob does when turned off, for the diagnostics page (the radio stays up on the latch): the
// battery channel's lowest reading, the polls PTB12 read high, and the input bits of each GPIO bank that ever changed
static gd88_power_watch_t watch;
static uint32_t port_start[3];
static const uint32_t port_base[3] = { GPIOA_BASE, GPIOB_BASE, GPIOC_BASE };

static void watch_ports(void)
{
	for (unsigned i = 0; i < 3; i++) {
		watch.changed[i] |= REG32(port_base[i] + GPIO_EXT) ^ port_start[i];
	}
}

void gd88_power_watch(gd88_power_watch_t *w)
{
	*w = watch;
}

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
	off_count = 0;
	gone_count = 0;
	seen_on = false;
	vol_pot = (volume_pot_t){ 0 };
	watch = (gd88_power_watch_t){ .bat_min = UINT16_MAX };
	for (unsigned i = 0; i < 3; i++) {
		port_start[i] = REG32(port_base[i] + GPIO_EXT);
	}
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

static bool switch_on(void)
{
	uint16_t b = hrc_adc_read(GD88_ADC_BATTERY);
	if (b < watch.bat_min) {
		watch.bat_min = b;
	}
	watch_ports();
	if (b < BAT_GONE_RAW) {
		if (gone_count < BAT_GONE_SAMPLES) {
			gone_count++;
		}
	} else {
		gone_count = 0;
	}
	if (gone_count >= BAT_GONE_SAMPLES) {
		return false;
	}
	// The key only counts once it has been seen released (it is held to switch on)
	bool high = hrc_pin_read(PIN_POWER_KEY);
	if (high && watch.key_high < UINT16_MAX) {
		watch.key_high++;
	}
	if (!high) {
		seen_on = true;		// released
		off_count = 0;
	} else if (seen_on && off_count < KEY_OFF_POLLS) {
		off_count++;
	}
	return off_count < KEY_OFF_POLLS;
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
	.switch_on = switch_on,
	.led = led,
};
