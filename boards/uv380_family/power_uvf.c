// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// UV380 family power latch, battery, volume knob, LEDs (docs/spec/hardware-dm1701.md sections 10.4 and 11).
// ADC1 scans volume, battery, mic level and the temperature sensor continuously; DMA2 Stream4 keeps the last
// SCANS results in a circular buffer, so a reading is a short average with no interrupt and no locking.
#include "uvf.h"
#include "FreeRTOS.h"
#include "pins.h"
#include "hal_time.h"
#include "radio/power_switch.h"
#include "radio/volume_pot.h"
#include "audio/miclevel/miclevel.h"

enum { CH_VOLUME, CH_BATTERY, CH_MIC, CH_TEMP, CH_COUNT };
#define SCANS			16		// about 220 us per scan at 9 MHz ADC clock and 480-cycle sampling: 3.5 ms window

#define SETTLE_MS		1500		// readings settle after power-up (spec 11.1)
#define FILTER_MS		10000		// time constant of the displayed battery voltage

#define VOL_MUTE_ZONE		5		// counts above the minimum that still read 0

static volatile uint16_t samples[SCANS * CH_COUNT];
static bool started;
static uint32_t start_ms;
static uint32_t filtered_mv, filter_ms;
static pwrsw_t pwrsw;
static volume_pot_t vol_pot;

static void adc_start(void)
{
	DMA2_Stream4->CR = 0;
	while (DMA2_Stream4->CR & DMA_SxCR_EN) {
	}
	DMA2->HIFCR = DMA_HIFCR_CTCIF4 | DMA_HIFCR_CHTIF4 | DMA_HIFCR_CTEIF4 | DMA_HIFCR_CDMEIF4 | DMA_HIFCR_CFEIF4;
	DMA2_Stream4->PAR = (uint32_t)&ADC1->DR;
	DMA_RAM_OK(samples);
	DMA2_Stream4->M0AR = (uint32_t)samples;
	DMA2_Stream4->NDTR = SCANS * CH_COUNT;
	DMA2_Stream4->FCR = 0;	// direct mode
	// Channel 0 (ADC1), peripheral to memory, 16-bit both sides, memory increment, circular, low priority
	DMA2_Stream4->CR = DMA_SxCR_MSIZE_0 | DMA_SxCR_PSIZE_0 | DMA_SxCR_MINC | DMA_SxCR_CIRC;
	DMA2_Stream4->CR |= DMA_SxCR_EN;

	ADC1->CR2 &= ~ADC_CR2_ADON;
	ADC1->SR = 0;
	ADC1->CR2 = ADC_CR2_CONT | ADC_CR2_DMA | ADC_CR2_DDS | ADC_CR2_ADON;
	hal_delay_us(5);	// ADC stabilization time
	ADC1->CR2 |= ADC_CR2_SWSTART;
}

static void init(void)
{
	stm32_pin_analog(PIN_PORT(PIN_VOLUME), PIN_MASK(PIN_VOLUME) | PIN_MASK(PIN_BATTERY) | PIN_MASK(PIN_MIC_LEVEL));
	RCC->APB2ENR |= RCC_APB2ENR_ADC1EN;
	RCC->AHB1ENR |= RCC_AHB1ENR_DMA2EN;
	(void)RCC->AHB1ENR;

	ADC->CCR = ADC_CCR_ADCPRE_0 | ADC_CCR_ADCPRE_1 | ADC_CCR_TSVREFE;	// PCLK2 / 8, temperature sensor on
	ADC1->CR1 = ADC_CR1_SCAN;		// 12-bit
	ADC1->SMPR2 = (7u << ADC_SMPR2_SMP0_Pos) | (7u << ADC_SMPR2_SMP1_Pos) | (7u << ADC_SMPR2_SMP3_Pos);
	ADC1->SMPR1 = 7u << ADC_SMPR1_SMP16_Pos;	// 480 cycles everywhere (the sensor needs 10 us or more)
	ADC1->SQR1 = (CH_COUNT - 1u) << ADC_SQR1_L_Pos;
	ADC1->SQR2 = 0;
	ADC1->SQR3 = (0u << 0) | (1u << 5) | (3u << 10) | (16u << 15);	// ranks: IN0, IN1, IN3, IN16
	adc_start();

	start_ms = hal_millis();
	started = true;
}

// Average of the buffered results of one channel. Restarts the converter if an overrun stopped it
static uint16_t adc_read(uint8_t ch)
{
	if (!started) {
		return 0;
	}
	if ((ADC1->SR & ADC_SR_OVR) || !(DMA2_Stream4->CR & DMA_SxCR_EN)) {
		adc_start();
		hal_delay_us(SCANS * 230);
	}
	uint32_t sum = 0;
	for (uint32_t i = ch; i < SCANS * CH_COUNT; i += CH_COUNT) {
		sum += samples[i];
	}
	return (uint16_t)(sum / SCANS);
}

static bool settled(void)
{
	return started && (uint32_t)(hal_millis() - start_ms) >= SETTLE_MS;
}

// Battery in mV from the latest readings, by the radio's divider (spec 11.1: the DM-1701 reads raw / 37.5 in 0.1 V
// units, raw * 8 / 3 mV)
static uint32_t battery_now_mv(void)
{
	return (uint32_t)adc_read(CH_BATTERY) * uvf_variant.bat_mul / uvf_variant.bat_div;
}

static void latch(bool on)
{
	PIN_WRITE(PIN_POWER_LATCH, on);
}

// Smoothed for display (TX load and noise would make it jump); first value once the readings have settled
static uint16_t battery_mv(void)
{
	uint32_t now_mv = battery_now_mv();
	if (!settled()) {
		return (uint16_t)now_mv;
	}
	uint32_t now = hal_millis();
	if (filter_ms == 0) {
		filtered_mv = now_mv;
	} else {
		uint32_t dt = now - filter_ms;
		if (dt > FILTER_MS) {
			dt = FILTER_MS;
		}
		int32_t diff = (int32_t)now_mv - (int32_t)filtered_mv;
		filtered_mv = (uint32_t)((int32_t)filtered_mv + diff * (int32_t)dt / FILTER_MS);
	}
	filter_ms = now ? now : 1;
	return (uint16_t)filtered_mv;
}

// 2S Li-ion, resting voltage to charge (per cell 4.10 V full .. 3.20 V empty, doubled)
static const struct { uint16_t mv; uint8_t pct; } curve[] = {
	{ 6400, 0 }, { 6800, 4 }, { 7000, 10 }, { 7200, 22 }, { 7400, 42 },
	{ 7600, 60 }, { 7800, 75 }, { 8000, 88 }, { 8200, 100 },
};

static uint8_t battery_pct(void)
{
	uint32_t mv = battery_mv();
	const uint32_t n = sizeof(curve) / sizeof(curve[0]);
	if (mv <= curve[0].mv) {
		return 0;
	}
	for (uint32_t i = 1; i < n; i++) {
		if (mv < curve[i].mv) {
			uint32_t span = curve[i].mv - curve[i - 1].mv;
			uint32_t rise = curve[i].pct - curve[i - 1].pct;
			return (uint8_t)(curve[i - 1].pct + (mv - curve[i - 1].mv) * rise / span);
		}
	}
	return 100;
}

// Volume potentiometer (spec 11.2): each radio has its own readings (uvf_variant)
static int8_t volume(void)
{
	const volume_pot_cal_t cal = { (int16_t)uvf_variant.vol_min, (int16_t)uvf_variant.vol_break,
				       (int16_t)uvf_variant.vol_max, VOL_MUTE_ZONE };
	return volume_pot_percent(&vol_pot, &cal, adc_read(CH_VOLUME));
}

// The volume knob switch cuts the battery sense line: a few low readings in a row mean the user switched off
static bool switch_on(void)
{
	if (!settled()) {
		return true;
	}
	return pwrsw_on(&pwrsw, battery_now_mv(), hal_millis());	// spec 10.4
}

static void led(uint8_t which, bool on)
{
	if (which == LED_GREEN) {
		PIN_WRITE(PIN_LED_GREEN, on);
	} else {
		PIN_WRITE(PIN_LED_RED, on);
	}
}

// Mic level (spec 11.3), raw 0..4095, for VOX in the core (dB conversion there)
uint16_t uvf_mic_level_raw(void)
{
	return adc_read(CH_MIC);
}

// Internal temperature in 0.1 C (spec 11.4): the factory calibration, or the typical slope on a part without one
int16_t uvf_temperature_c10(void)
{
	return stm32_ts_read_c10(adc_read(CH_TEMP));
}

// The die sensor as board_t.temp lists it (docs/spec/temperature.md): the temperature once the readings have settled.
// The calibration rule (factory points, TS_CAL1 alone, or the typical slope) is the platform's, stm32_ts_read_c10
static bool mcu_dc(int16_t *dc)
{
	if (!settled()) {
		return false;
	}
	*dc = uvf_temperature_c10();
	return true;
}

static const hal_temp_sensor_t temp_sensors[] = {
	{ .kind = TEMP_KIND_MCU, .read_dc = mcu_dc },
};

const hal_temp_t uvf_temp = {
	.sensors = temp_sensors,
	.count = sizeof(temp_sensors) / sizeof(temp_sensors[0]),
};

// Mic level 0..100 for VOX (hal_power_t.mic_level): the raw reading on the 12-bit ADC's 72 dB log scale.
// Uncalibrated: the VOX thresholds want a bench check
static uint8_t mic_level(void)
{
	return miclevel_log(adc_read(CH_MIC), 12);
}

const hal_power_t uvf_power = {
	.init = init,
	.latch = latch,
	.battery_mv = battery_mv,
	.battery_pct = battery_pct,
	.volume = volume,
	.switch_on = switch_on,
	.led = led,
	.mic_level = mic_level,
};

uint16_t uvf_adc_raw(uint8_t ch)
{
	return ch < CH_COUNT ? adc_read(ch) : 0;
}
