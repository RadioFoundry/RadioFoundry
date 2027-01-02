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
void d578uv_tone_stop(void)
{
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
// A WX4818N side A at the voice drive, measured on an AT-D578UV at 446 MHz, 25 kHz: 9 gave a 1.25 kHz tone, 15 2.2 kHz,
// 24 3.5 kHz. From about 26 the chip limits, near 4 kHz. One coarse drive step more, as it was, limits near 8 kHz
#define AFSK_AMP_NOMINAL_WX	21

// hal_afsk.h transmit. The core has keyed the transmitter in FM; the RF chip goes to its audio input (the DTMF set-up),
// then the tones play from the sample tap. Bell 202 only, as the core sends
bool d578uv_afsk_tx_start(const uint8_t *tones, uint16_t nbits, uint16_t baud, uint16_t mark_hz, uint16_t space_hz,
			  uint8_t level)
{
	if (sample_tap_tx_running() || nbits == 0 || baud != AFSK_BAUD || mark_hz != AFSK_MARK_HZ ||
	    space_hz != AFSK_SPACE_HZ) {
		return false;
	}
	if (!d578uv_line_in(true)) {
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
		d578uv_line_in(false);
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
	d578uv_line_in(false);
}
#endif

#endif
