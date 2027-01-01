// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D578UV audio synthesized on the MCU and fed to the RF chip's audio input: DTMF and
// APRS's AFSK (hal_afsk.h transmit). TIM4 CH4 (the GD32 manual's
// TIMER3 CH3) runs PB9 as an 8-bit PWM (period 256 at the core clock, about 470 kHz), its duty the sample.
//
// DTMF: the shared sample tap's tones (drivers/audio/sample_tap) at about 26.1 kHz (a sample every 4592 core clocks):
// the sum of the two sines, the low group at 39/63 of the high group's amplitude, a twist of about 4.2 dB.
//
// AFSK: the same sample tap writes the duty at 24 kHz, the tones phase continuous across the symbols. The radio code sets the RF chip up for its audio input pin before any starts here.
#include "d578uv.h"
#include "config.h"
#include "pins.h"
#include "mcu_io.h"

#if D578UV_PB9
#include "audio/sample_tap/sample_tap.h"
#if CONFIG_CROSSBAND
#include "audio/relay_dsp/relay_dsp.h"
#endif
#if CONFIG_APRS
#include "aprs/afsk.h"
#endif

#define PWM_TIM_N		4u
#define PWM_TIMER		MCU_TIM(PWM_TIM_N)
#define TONE_AF			2u	// TIM4 CH4 on PB9 (the AT32's multiplexed function)
// DTMF's sample period: 0x11EF + 1 timer clocks, 26,132 Hz at 120 MHz
#define SAMPLE_CLOCKS		4592u
#define PWM_PERIOD		256u
#define AMP_HIGH		63
#define AMP_LOW			39
// The shared sample tap's rate for AFSK
#define TAP_HZ			24000u

// PB9 on the PWM at the center duty, its timer running. True when it was stopped (a new sound)
static bool pwm_start(void)
{
	mcu_tim_clock_on(PWM_TIM_N);
	if (MCU_TIM_CR1(PWM_TIMER) & MCU_TIM_CR1_CEN) {
		return false;
	}
	MCU_TIM_PSC(PWM_TIMER) = 0;
	MCU_TIM_ARR(PWM_TIMER) = PWM_PERIOD - 1u;
	MCU_TIM_CCR4(PWM_TIMER) = PWM_PERIOD / 2u;
	MCU_TIM_CCMR2(PWM_TIMER) = MCU_TIM_CCMR2_OC4_PWM1 | MCU_TIM_CCMR2_OC4PE;
	MCU_TIM_CCER(PWM_TIMER) = MCU_TIM_CCER_CC4E;
	MCU_TIM_EGR(PWM_TIMER) = MCU_TIM_EGR_UG;
	MCU_TIM_CR1(PWM_TIMER) = MCU_TIM_CR1_ARPE | MCU_TIM_CR1_CEN;
	mcu_pin_af(PIN_TONE, TONE_AF, false);
	return true;
}

// The sample tap's output: PB9's duty, 128 the center. gain: Q24 duty steps a sample unit
static sample_tap_out_t pwm_out(int32_t gain)
{
	sample_tap_out_t o = {
		.reg = &MCU_TIM_CCR4(PWM_TIMER), .min = 1u, .max = PWM_PERIOD - 1u, .center = PWM_PERIOD / 2u, .gain = gain,
	};
	return o;
}

#if CONFIG_DTMF
void d578uv_dtmf_start(uint16_t low_hz, uint16_t high_hz)
{
	if (sample_tap_tx_running() && !sample_tap_tones_playing()) {
		sample_tap_tx_stop();	// DTMF takes PB9 over
	}
	pwm_start();
	// A sample unit of 256 a duty step: Q24 gain 2^16. A new digit while one sounds follows on phase continuous
	sample_tap_out_t o = pwm_out(1 << 16);
	(void)sample_tap_tones(&o, SystemCoreClock / SAMPLE_CLOCKS, low_hz, AMP_LOW, high_hz, AMP_HIGH);
}
#endif

#if CONFIG_FM_TX_TONES && D578UV_RF_WX
// One tone's peak in duty steps: about 1.5 kHz of deviation for 1750 Hz through a WX4818N's line words (the same chip's
// figure with the same PWM on another radio)
#define TONE_AMP		73

void d578uv_tone_start(uint16_t hz, bool on)
{
	if (sample_tap_tx_running() && !sample_tap_tones_playing()) {
		sample_tap_tx_stop();
	}
	pwm_start();
	sample_tap_out_t o = pwm_out(1 << 16);
	(void)sample_tap_tones(&o, SystemCoreClock / SAMPLE_CLOCKS, hz, on ? TONE_AMP : 0, 0, 0);
}
#endif

// Plain register writes (d578uv_rf_safe calls it): the sample tap's transmit stopped, PB9 back to analog between
// tones
#if CONFIG_CROSSBAND
static void relay_out_stop(void);
#endif

void d578uv_tone_stop(void)
{
#if CONFIG_CROSSBAND
	relay_out_stop();
#endif
	sample_tap_tx_stop();
	if (!mcu_tim_clocked(PWM_TIM_N)) {
		return;
	}
	MCU_TIM_CR1(PWM_TIMER) = 0;
	MCU_TIM_CCER(PWM_TIMER) = 0;
	mcu_pin_analog(PIN_TONE);
}

#if CONFIG_APRS
// The tones' peak at the core's level 50 (its nominal deviation), in duty steps. Measured off air (UHF): 90 gave a
// 2.0 kHz peak, 108 2.34 kHz, 126 2.74 kHz, with the twist the same (no clipping). Full scale is 127, so the path tops
// out near 2.75 kHz, short of the 3 kHz aimed for (aprs.md 13): level 50 sits there and a higher level changes nothing
#define AFSK_AMP_NOMINAL	125
// A WX4818N side A, with one coarse drive step up while the tones play (d578uv_line_in): 76 gave 3.25-3.34 kHz there
// (the same chip and PWM on another radio, 446 MHz)
#define AFSK_AMP_NOMINAL_WX	76

// hal_afsk.h transmit. The core has keyed the transmitter in FM; the RF chip goes to its audio input (the DTMF set-up),
// then the tones play from the sample tap. Bell 202 only, as the core sends
bool d578uv_afsk_tx_start(const uint8_t *tones, uint16_t nbits, uint16_t baud, uint16_t mark_hz, uint16_t space_hz,
			  uint8_t level)
{
	if (sample_tap_tx_running() || nbits == 0 || baud != AFSK_BAUD || mark_hz != AFSK_MARK_HZ ||
	    space_hz != AFSK_SPACE_HZ) {
		return false;
	}
	if (!d578uv_line_in(true, true)) {
		return false;
	}
#if D578UV_RF_WX
	uint32_t nominal = d578uv_a_wx() ? AFSK_AMP_NOMINAL_WX : AFSK_AMP_NOMINAL;
#else
	uint32_t nominal = AFSK_AMP_NOMINAL;
#endif
	uint32_t a = (uint32_t)(level > 100u ? 100u : level) * nominal / 50u;
	// A sample unit of 256 a duty step: Q24 gain 2^16
	sample_tap_out_t o = pwm_out(1 << 16);
	pwm_start();
	if (!sample_tap_afsk(&o, TAP_HZ, tones, nbits, baud, mark_hz, space_hz, (uint8_t)(a > 127u ? 127u : a))) {
		d578uv_tone_stop();
		d578uv_line_in(false, false);
		return false;
	}
	return true;
}

bool d578uv_afsk_tx_busy(void)
{
	return sample_tap_tx_playing();
}

void d578uv_afsk_tx_stop(void)
{
	d578uv_tone_stop();
	d578uv_line_in(false, false);
}
#endif

#if CONFIG_CROSSBAND
// --- Crossband repeat's audio (hal_rx2_t.relay). PC0 carries side B's receive audio while chip 1's output bit 6 is
// clear. The ADC stream samples it at 24 kHz; each half of its buffer, 32 samples every 1.3 ms, goes through relay_dsp and
// into a ring of duties, which the DMA plays on PB9, a duty at each overflow of the sample timer. Both timers count the
// core clock, so the writer stays as far ahead of the DMA as it started, and an interrupt that comes 2 ms late costs
// no sample. About 6 KB of RAM ---
#define RELAY_RING		512u	// the ADC's readings and samples
#define RELAY_BLOCK		32u	// samples in half of the readings (sample_tap.h: a quarter of the ring, four readings each)
#define RELAY_OUT		256u	// duties, 10.7 ms
#define RELAY_LEAD		(3u * RELAY_BLOCK)	// the writer ahead of the DMA at the start
// The most it sends, in duty steps. On a WX4818N at the voice drive, measured with touch tones: 76 gave peaks up to
// 4.6 kHz on a 25 kHz channel and 2.7 kHz on a 12.5 kHz one, over the narrow channel's 2.5 kHz. On a QA4818N as
// APRS's tones, about 2.75 kHz
#define RELAY_PEAK_WX		66
#define RELAY_PEAK_QA		125
#define RELAY_TIM_N		6u
#define RELAY_TIMER		MCU_TIM(RELAY_TIM_N)
static uint16_t relay_ring[RELAY_RING];
static uint32_t relay_out[RELAY_OUT];
static int16_t relay_line[RELAY_DSP_DELAY];
static relay_dsp_t relay_d;
static uint16_t relay_wr;
static volatile bool relay_muted, relay_on;

void d578uv_relay_mute(bool mute)
{
	relay_muted = mute;
}

__attribute__((hot)) static void relay_block(void)
{
	int16_t s;
	bool open = !relay_muted;
	uint16_t pos = (uint16_t)((RELAY_OUT - mcu_word_stream_left()) & (RELAY_OUT - 1u));
	uint16_t lead = (uint16_t)((relay_wr - pos) & (RELAY_OUT - 1u));

	if (lead < 8u || lead > RELAY_LEAD + 2u * RELAY_BLOCK) {	// this came over 2 ms late: back to the usual distance
		relay_wr = (uint16_t)((pos + RELAY_LEAD - RELAY_BLOCK) & (RELAY_OUT - 1u));
	}
	while (sample_tap_rx_next(&s)) {
		int32_t v = relay_dsp_step(&relay_d, s, open);
		relay_out[relay_wr] = (uint32_t)((int32_t)(PWM_PERIOD / 2u) + ((v + 128) >> 8));
		relay_wr = (uint16_t)((relay_wr + 1u) & (RELAY_OUT - 1u));
	}
}

// Plain register writes, as d578uv_tone_stop
static void relay_out_stop(void)
{
	if (!relay_on) {
		return;
	}
	relay_on = false;
	mcu_word_stream_stop();
	MCU_TIM_DIER(RELAY_TIMER) = 0;
	MCU_TIM_CR1(RELAY_TIMER) = 0;
	MCU_TIM_SR(RELAY_TIMER) = 0;
}

bool d578uv_relay_start(void)
{
	if (relay_on || sample_tap_rx_running() || sample_tap_tx_running() || !d578uv_line_in(true, false)) {
		return false;
	}
#if D578UV_RF_WX
	int16_t peak = d578uv_a_wx() ? RELAY_PEAK_WX : RELAY_PEAK_QA;
#else
	int16_t peak = RELAY_PEAK_QA;
#endif
	relay_dsp_init(&relay_d, relay_line, (int16_t)(peak * (int16_t)256));
	for (uint16_t i = 0; i < RELAY_OUT; i++) {
		relay_out[i] = PWM_PERIOD / 2u;
	}
	relay_wr = RELAY_LEAD;
	pwm_start();
	mcu_tim_clock_on(RELAY_TIM_N);
	NVIC_DisableIRQ(MCU_TIM6_IRQn);
	MCU_TIM_CR1(RELAY_TIMER) = MCU_TIM_CR1_URS;
	MCU_TIM_PSC(RELAY_TIMER) = 0;
	MCU_TIM_ARR(RELAY_TIMER) = SystemCoreClock / RELAY_DSP_HZ - 1u;
	MCU_TIM_EGR(RELAY_TIMER) = MCU_TIM_EGR_UG;
	MCU_TIM_SR(RELAY_TIMER) = 0;
	MCU_TIM_DIER(RELAY_TIMER) = MCU_TIM_DIER_OVF_DMA;
	relay_on = true;
	mcu_word_stream_start(&MCU_TIM_CCR4(PWM_TIMER), relay_out, RELAY_OUT);
	sample_tap_rx_hook(relay_block);
	if (!sample_tap_rx_start(ADC_RX_AUDIO, RELAY_DSP_HZ, relay_ring, RELAY_RING)) {
		d578uv_relay_stop();
		return false;
	}
	MCU_TIM_CR1(RELAY_TIMER) |= MCU_TIM_CR1_CEN;
	return true;
}

void d578uv_relay_stop(void)
{
	sample_tap_rx_stop();
	d578uv_tone_stop();
}
#endif

#endif
