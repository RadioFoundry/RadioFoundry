// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D578UV audio synthesized on the MCU and fed to the RF chip's audio input: DTMF,
// APRS's AFSK (hal_afsk.h transmit), and P25 and NXDN transmit (the soft modem's samples). TIM4 CH4 (the GD32 manual's
// TIMER3 CH3) runs PB9 as an 8-bit PWM (period 256 at the core clock, about 470 kHz), its duty the sample.
//
// DTMF: TIM5's (TIMER4's) update interrupt, about 26.1 kHz, writes the next duty from 16-bit phase accumulators and a
// quarter sine table (tone_synth.h): the sum of the two sines, the low group at 39/63 of the high group's amplitude,
// a twist of about 4.2 dB.
//
// AFSK and air transmit: the shared sample tap (drivers/audio/sample_tap) writes the duty at 24 kHz, the AFSK tones
// phase continuous across the symbols, the soft modem's samples from a ring the transmit tap fills (rxtap_d578uv.c),
// the last held when it runs dry. The radio code sets the RF chip up for its audio input pin before any starts here.
#include "d578uv.h"
#include "config.h"
#include "pins.h"
#include "mcu_io.h"

#if CONFIG_DTMF || CONFIG_APRS || CONFIG_AIR
#include "audio/tone_synth/tone_synth.h"
#if CONFIG_APRS || CONFIG_AIR
#include "audio/sample_tap/sample_tap.h"
#endif
#if CONFIG_APRS
#include "aprs/afsk.h"
#endif

#define PWM_TIM_N		4u
#define SAMPLE_TIM_N		5u
#define PWM_TIMER		MCU_TIM(PWM_TIM_N)
#define SAMPLE_TIMER		MCU_TIM(SAMPLE_TIM_N)
#define TONE_AF			2u	// TIM4 CH4 on PB9 (the AT32's multiplexed function)
// DTMF's sample period: 0x11EF + 1 timer clocks, 26,132 Hz at 120 MHz
#define SAMPLE_CLOCKS		4592u
#define PWM_PERIOD		256u
#define AMP_HIGH		63
#define AMP_LOW			39
// No RTOS calls in the handler; above the syscall level so no critical section delays a sample (the DMR burst
// interrupt shares the level: the two never run together, the tones are FM only)
#define SAMPLE_IRQ_PRIORITY	3
// The shared sample tap's rate for AFSK and the air tap's transmit
#define TAP_HZ			24000u

#if CONFIG_DTMF
static volatile uint16_t phase_lo, phase_hi, step_lo, step_hi;

void MCU_TIM5_HANDLER(void)
{
	MCU_TIM_SR(SAMPLE_TIMER) = 0;
	uint16_t lo = (uint16_t)(phase_lo + step_lo), hi = (uint16_t)(phase_hi + step_hi);
	phase_lo = lo;
	phase_hi = hi;
	MCU_TIM_CCR4(PWM_TIMER) = (uint32_t)(128 + tone_sine(lo, AMP_LOW) + tone_sine(hi, AMP_HIGH));
}
#endif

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

#if CONFIG_APRS || CONFIG_AIR
// The sample tap's output: PB9's duty, 128 the center. gain: Q24 duty steps a sample unit
static sample_tap_out_t pwm_out(int32_t gain)
{
	sample_tap_out_t o = {
		.reg = &MCU_TIM_CCR4(PWM_TIMER), .min = 1u, .max = PWM_PERIOD - 1u, .center = PWM_PERIOD / 2u, .gain = gain,
	};
	return o;
}
#endif

#if CONFIG_DTMF
void d578uv_dtmf_start(uint16_t low_hz, uint16_t high_hz)
{
	bool fresh = pwm_start();
#if CONFIG_APRS || CONFIG_AIR
	if (sample_tap_tx_running()) {
		sample_tap_tx_stop();	// DTMF takes PB9 over
		fresh = true;
	}
#endif
	mcu_tim_clock_on(SAMPLE_TIM_N);
	NVIC_DisableIRQ(MCU_TIM5_IRQn);
	if (!(MCU_TIM_CR1(SAMPLE_TIMER) & MCU_TIM_CR1_CEN)) {
		MCU_TIM_CR1(SAMPLE_TIMER) = MCU_TIM_CR1_URS;
		MCU_TIM_PSC(SAMPLE_TIMER) = 0;
		MCU_TIM_ARR(SAMPLE_TIMER) = SAMPLE_CLOCKS - 1u;
		MCU_TIM_EGR(SAMPLE_TIMER) = MCU_TIM_EGR_UG;
		MCU_TIM_SR(SAMPLE_TIMER) = 0;
		MCU_TIM_DIER(SAMPLE_TIMER) = MCU_TIM_DIER_UIE;
		MCU_TIM_CR1(SAMPLE_TIMER) |= MCU_TIM_CR1_CEN;
		NVIC_SetPriority(MCU_TIM5_IRQn, SAMPLE_IRQ_PRIORITY);
		fresh = true;
	}
	step_lo = tone_step(low_hz, SAMPLE_CLOCKS, SystemCoreClock);
	step_hi = tone_step(high_hz, SAMPLE_CLOCKS, SystemCoreClock);
	if (fresh) {
		phase_lo = phase_hi = 0;
	}
	NVIC_EnableIRQ(MCU_TIM5_IRQn);
}
#endif

#if CONFIG_AIR
void d578uv_air_tx_ring(uint8_t *buf, uint16_t len, uint16_t gain_q15)
{
	// gain_q15: 1/256 duty steps a sample unit, Q15 (the duty is 128 + s x gain / 2^23): Q24 duty steps, doubled
	sample_tap_out_t o = pwm_out((int32_t)gain_q15 * 2);

	sample_tap_tx_ring(&o, buf, len);
}

uint16_t d578uv_air_tx_put(const int16_t *s, uint16_t n)
{
	return sample_tap_tx_put(s, n);
}

bool d578uv_air_tx_start(uint32_t rate_hz)
{
	if (rate_hz == 0u || sample_tap_tx_running()) {
		return false;
	}
	pwm_start();
	return sample_tap_tx_start(rate_hz);
}

void d578uv_air_tx_stop(void)
{
	d578uv_tone_stop();
}
#endif

// Plain register writes (d578uv_rf_safe calls it): the sample tap's transmit and both timers stopped, PB9 back to
// analog between tones
void d578uv_tone_stop(void)
{
#if CONFIG_APRS || CONFIG_AIR
	sample_tap_tx_stop();
#endif
#if CONFIG_DTMF
	if (mcu_tim_clocked(SAMPLE_TIM_N)) {
		NVIC_DisableIRQ(MCU_TIM5_IRQn);
		MCU_TIM_DIER(SAMPLE_TIMER) = 0;
		MCU_TIM_CR1(SAMPLE_TIMER) = 0;
		MCU_TIM_SR(SAMPLE_TIMER) = 0;
		NVIC_ClearPendingIRQ(MCU_TIM5_IRQn);
	}
#endif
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
	uint32_t a = (uint32_t)(level > 100u ? 100u : level) * AFSK_AMP_NOMINAL / 50u;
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
