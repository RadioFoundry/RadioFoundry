// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The transmit line (line_tap.h)
#include "config.h"
#include "line_tap.h"
#include "../sample_tap/sample_tap.h"
#include "hal_time.h"
#if CONFIG_APRS
#include "packet/afsk.h"
#endif

static const line_tap_cfg_t *line;
static bool pwm_on;		// the pin on the PWM (pwm_start)

void line_tap_setup(const line_tap_cfg_t *c)
{
	line = c;
}

// The pin on the PWM at the center duty. The beeps leave the timer at their own period, so it is set up each time
static void pwm_start(void)
{
	if (mcu_pwm_init(line->tim, line->ch, SystemCoreClock / line->period, line->period)) {
		mcu_pwm_set(line->tim, line->ch, (uint16_t)(line->period / 2u));
		mcu_pin_af(line->pin.port, line->pin.mask, line->af, false);
		pwm_on = true;
	}
}

// The sample tap's output: the duty, half the period the center; a sample unit of 256 a level step at gain 2^16 (Q24)
static sample_tap_out_t pwm_out(int32_t gain)
{
	sample_tap_out_t o = {
		.reg = line->ccr, .min = 1u, .max = (uint16_t)(line->period - 1u), .center = (uint16_t)(line->period / 2u),
		.gain = gain * (int32_t)(line->period / 256u),
	};
	return o;
}

void line_tap_stop(void)
{
	sample_tap_tx_stop();
	if (pwm_on) {
		pwm_on = false;
		mcu_pin_analog(line->pin.port, line->pin.mask);
	}
}

#if CONFIG_DTMF || CONFIG_FM_TX_TONES
bool line_tap_tones(uint16_t f1, uint8_t a1, uint16_t f2, uint8_t a2)
{
	bool playing = sample_tap_tones_playing();

	if (line == NULL || (sample_tap_tx_running() && !playing)) {
		return false;
	}
	if (!playing) {
		pwm_start();
	}
	sample_tap_out_t o = pwm_out(1 << 16);
	if (!sample_tap_tones(&o, line->hz, f1, a1, f2, a2)) {
		if (!playing) {
			line_tap_stop();
		}
		return false;
	}
	return true;
}
#endif

#if CONFIG_APRS
bool line_tap_afsk_start(const uint8_t *tones, uint16_t nbits, uint16_t baud, uint16_t mark_hz, uint16_t space_hz,
			 uint8_t level)
{
	if (line == NULL || sample_tap_tx_running() || nbits == 0 || baud != AFSK_BAUD || mark_hz != AFSK_MARK_HZ ||
	    space_hz != AFSK_SPACE_HZ || !line->afsk_line(true)) {
		return false;
	}
	uint32_t a = (uint32_t)(level > 100u ? 100u : level) * line->afsk_amp / 50u;
	sample_tap_out_t o = pwm_out(1 << 16);
	pwm_start();
	if (!sample_tap_afsk(&o, line->hz, tones, nbits, baud, mark_hz, space_hz, (uint8_t)(a > 127u ? 127u : a))) {
		line_tap_afsk_stop();
		return false;
	}
	return true;
}

bool line_tap_afsk_busy(void)
{
	return sample_tap_tx_playing();
}

void line_tap_afsk_stop(void)
{
	line_tap_stop();
	line->afsk_line(false);
}
#endif

#if CONFIG_AIR
static bool tx_ready;		// the ring is set up and the memory taken (the first write after a stop)
static uint32_t pa_key_us;	// the air key-up's time (line_tap_pa_arm)
static volatile uint16_t pa_level;	// the PA's level pending, 0 none

// Only once the core's tx() keyed the transmitter for this path (rule 3, hal_air.h), the receive tap stopped
static bool tx_prepare(void)
{
	if (tx_ready) {
		return true;
	}
	if (line == NULL || !line->air_keyed() || !tap_lend_take()) {
		return false;
	}
	sample_tap_out_t o = pwm_out(line->air_invert ? -(1 << 16) : 1 << 16);
	sample_tap_tx_ring(&o, line->duty, line->duty_bytes);
	tx_ready = true;
	return true;
}

static void pa_due(void)
{
	if (pa_level == 0 || (uint32_t)(hal_micros() - pa_key_us) < line->dark_ms * 1000u) {
		return;
	}
	uint32_t m = line->lock();
	if (pa_level != 0 && (uint32_t)(hal_micros() - pa_key_us) >= line->dark_ms * 1000u) {
		line->pa_on(pa_level);
		pa_level = 0;
	}
	line->unlock(m);
}

bool line_tap_tx_start(void)
{
	if (line == NULL || !line->air_keyed() || !tx_prepare() || sample_tap_tx_running()) {
		return false;
	}
	pwm_start();
	return sample_tap_tx_start(line->hz);
}

uint16_t line_tap_tx_write(const int16_t *buf, uint16_t n)
{
	if (!tx_prepare()) {
		return 0;	// no samples: the PA stays dark rather than key a bare carrier
	}
	pa_due();
	return sample_tap_tx_put(buf, n);
}

void line_tap_tx_stop(void)
{
	line_tap_stop();
	if (tx_ready) {
		tx_ready = false;
		tap_lend_give();
	}
}

void line_tap_pa_arm(uint16_t level)
{
	uint32_t m = line->lock();
	pa_key_us = hal_micros();
	pa_level = level;
	line->unlock(m);
}

void line_tap_pa_cancel(void)
{
	pa_level = 0;
}
#endif
