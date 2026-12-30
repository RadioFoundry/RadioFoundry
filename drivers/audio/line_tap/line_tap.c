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

bool line_tap_pin_taken(void)
{
	return pwm_on;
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

#if CONFIG_NET_USRP
// The pulled samples in blocks of PCM_BLOCK, interpolated 3x between the last two; pre-emphasis (750 us at 8 kHz,
// y = x - 0.8 x[-1], normalized at 1 kHz) on each sample as it is pulled
#define PCM_BLOCK	8u
#define PCM_UP		3u
static void (*volatile pcm_pull)(int16_t *pcm, uint16_t n);
static int16_t pcm_buf[PCM_BLOCK];
static uint8_t pcm_at = PCM_BLOCK, pcm_ph;
static int32_t pcm_prev, pcm_cur, pcm_x1;
static bool pcm_emph;

static int32_t pcm_next(void)
{
	if (pcm_ph == 0u) {
		if (pcm_at >= PCM_BLOCK) {
			pcm_pull(pcm_buf, PCM_BLOCK);
			pcm_at = 0;
		}
		int32_t x = pcm_buf[pcm_at++];
		pcm_prev = pcm_cur;
		if (pcm_emph) {
			// gain 1 at 1 kHz: |1 - 0.8 e^-jw| = 0.73 at w = pi/4, so x 1.37 (Q8 351, the 0.8 Q8 205)
			pcm_cur = ((x * 256 - pcm_x1 * 205) >> 8) * 351 >> 8;
			pcm_x1 = x;
		} else {
			pcm_cur = x;
		}
	}
	static const uint16_t w[PCM_UP] = { 85, 171, 256 };	// (ph + 1) / 3, Q8: no division in the handler
	int32_t v = pcm_prev + (((pcm_cur - pcm_prev) * w[pcm_ph]) >> 8);
	pcm_ph = pcm_ph + 1u == PCM_UP ? 0u : (uint8_t)(pcm_ph + 1u);
	return v;
}

bool line_tap_pcm_start(void (*pull)(int16_t *pcm, uint16_t n), bool voice)
{
	if (line == NULL || pull == NULL || line->hz != 24000u || sample_tap_tx_running()) {
		return false;
	}
	pcm_pull = pull;
	pcm_at = PCM_BLOCK;
	pcm_ph = 0;
	pcm_prev = pcm_cur = pcm_x1 = 0;
	pcm_emph = voice && line->pcm_preemph;
	sample_tap_out_t o = pwm_out(1 << 16);
	pwm_start();
	if (!sample_tap_tx_source(&o, line->hz, pcm_next)) {
		line_tap_stop();
		return false;
	}
	return true;
}

void line_tap_pcm_stop(void)
{
	line_tap_stop();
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
