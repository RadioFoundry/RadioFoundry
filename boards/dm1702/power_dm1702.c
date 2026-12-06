// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Baofeng DM-1702 / DM-X power: the two-color LED and the battery reading (docs/spec/hardware-dm1702.md 7, 12 items 9
// and 10, 14.5). The latch is unknown, so it stays a placeholder.
//
// Battery: PA1 (ADC1 IN1), the candidate divider tap (2.65 V at rest, measured), read with VREFINT (IN17) in one ADC1
// scan (platform/stm32f4/adc_scan). PA1 is put in analog mode and nothing else; no other pin is touched. The pin
// voltage is taken against VREFINT, so it doesn't depend on the VDDA the ADC runs from: pin_mv = raw * VREFINT_MV /
// vrefint. The divider ratio, DM1702_BATT_DIV_X1000 from board.mk, is measured at two charge levels (board.mk); the
// board view shows the readings to check it (board.c view_line).
#include "dm1702.h"
#include "pins.h"
#include "platform.h"
#include "hal_time.h"
#include "adc_scan/adc_scan.h"
#include "power/battery/battery.h"

// VREFINT, typical (STM32F405 datasheet: 1.18-1.24 V); the divider calibration takes up its spread on the one radio
#define VREFINT_MV		1210u

#define ADC_CH_BATTERY		1u	// PA1
#define ADC_CH_VREFINT		17u
#define ADC_CH_VOLUME		0u	// PA0
#define ADC_CH_VOX		3u	// PA3
enum { RANK_BATTERY, RANK_VREFINT, RANK_VOLUME, RANK_VOX, RANKS };

// The volume pot's span in raw counts, measured end to end with PE13 high (32-1665 mV of a 3.3 V full scale). The pot
// is fed from the supply, so its reading is ratiometric: raw counts, not the VREFINT-corrected mV. It is an audio
// (log) taper, so most of the travel is near the top; the position is reported linear in voltage, as heard
#define VOLUME_RAW_MIN		60u
#define VOLUME_RAW_MAX		2040u
#define SCANS			16u

static volatile uint16_t samples[RANKS * SCANS];	// main SRAM: the DMA can't reach the CCM
static bool adc_ok;
static battery_avg_t bat;

static void init(void)
{
	stm32_pin_out(PIN_PORT(PIN_LED_GREEN), PIN_MASK(PIN_LED_GREEN), false, false);
	stm32_pin_out(PIN_PORT(PIN_LED_RED), PIN_MASK(PIN_LED_RED), false, false);
	stm32_pin_out(PIN_PORT(PIN_VOLUME_EN), PIN_MASK(PIN_VOLUME_EN), true, false);	// powers the pot
	stm32_pin_analog(PIN_PORT(PIN_BATTERY), PIN_MASK(PIN_BATTERY));
	stm32_pin_analog(PIN_PORT(PIN_VOLUME), PIN_MASK(PIN_VOLUME));
	stm32_pin_analog(PIN_PORT(PIN_VOX), PIN_MASK(PIN_VOX));
	static const uint8_t channels[RANKS] = { ADC_CH_BATTERY, ADC_CH_VREFINT, ADC_CH_VOLUME, ADC_CH_VOX };
	adc_ok = stm32_adc1_scan_start(channels, RANKS, samples, SCANS);
}

void dm1702_battery_raw(uint16_t *raw, uint16_t *vrefint)
{
	*raw = adc_ok ? stm32_adc1_scan_avg(RANK_BATTERY) : 0;
	*vrefint = adc_ok ? stm32_adc1_scan_avg(RANK_VREFINT) : 0;
}

uint32_t dm1702_battery_pin_mv(uint16_t raw, uint16_t vrefint)
{
	return vrefint != 0 ? (uint32_t)raw * VREFINT_MV / vrefint : 0;
}

uint32_t dm1702_battery_now_mv(void)
{
	uint16_t raw, vrefint;
	dm1702_battery_raw(&raw, &vrefint);
	return dm1702_battery_pin_mv(raw, vrefint) * DM1702_BATT_DIV_X1000 / 1000u;
}

static void latch(bool on)
{
	(void)on;
}

// Averaged for display (drivers/power/battery), through the measured divider
static uint16_t battery_mv(void)
{
	return battery_avg_mv(&bat, hal_millis(), dm1702_battery_now_mv);
}

// The board has a battery (no CAP_NO_BATTERY, which would also claim a mains supply); the warning levels are in board.c
static uint8_t battery_pct(void)
{
	return battery_2s_liion_pct(battery_mv());
}

uint16_t dm1702_volume_raw(void)
{
	return adc_ok ? stm32_adc1_scan_avg(RANK_VOLUME) : 0;
}

// The pot's position 0..100 from PA0 (pins.h)
static int8_t volume(void)
{
	if (!adc_ok) {
		return -1;
	}
	uint16_t raw = dm1702_volume_raw();
	if (raw <= VOLUME_RAW_MIN) {
		return 0;
	}
	if (raw >= VOLUME_RAW_MAX) {
		return 100;
	}
	return (int8_t)((raw - VOLUME_RAW_MIN) * 100u / (VOLUME_RAW_MAX - VOLUME_RAW_MIN));
}

// The knob's switch cuts the radio's whole supply, USB attached or not (bench 2026-11-22: PA1 steady at 8.06 V to the
// last reading, then nothing). There is no power hold and no "off" to read: while the code runs, the knob is on
static bool switch_on(void)
{
	return true;
}

static void led(uint8_t which, bool on)
{
	if (which == LED_GREEN) {
		PIN_WRITE(PIN_LED_GREEN, on);
	} else if (which == LED_RED) {
		PIN_WRITE(PIN_LED_RED, on);
	}
}

// PA3's raw reading (the board view). Not the VOX level: PA3 follows the speaker, not the microphone (bench, 15.18)
uint16_t dm1702_vox_raw(void)
{
	return adc_ok ? stm32_adc1_scan_avg(RANK_VOX) : 0;
}

// VOX (hal_power_t.mic_level): measured on the microphone PCM the HR_C6000's codec sends over I2S, in receive as on
// transmit (audio_dm1702.c; bench: 50-130 rms quiet, 700-2500 talking). 0 while the speaker plays: the microphone
// hears it. The meter is still asked, so it keeps running through a beep
#if DM1702_MIC_PCM
static uint8_t mic_level(void)
{
	uint8_t level;
	uint8_t mic = dm1702_mic_level();
	return dm1702_rf_diag(&level)->amp ? 0 : mic;
}
#endif

const hal_power_t dm1702_power = {
	.init = init,
	.latch = latch,
	.battery_mv = battery_mv,
	.battery_pct = battery_pct,
	.volume = volume,
	.switch_on = switch_on,
	.led = led,
#if DM1702_MIC_PCM
	.mic_level = mic_level,
#endif
};
