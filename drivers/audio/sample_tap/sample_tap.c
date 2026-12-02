// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Audio sampled and sent at a fixed rate on one timer (sample_tap.h).
#include "config.h"
#if CONFIG_APRS || CONFIG_AIR	// its interrupt handler only where a feature samples or sends
#include "sample_tap.h"
#include "mcu_io.h"
#include "hal_time.h"
#include "audio/adc_pcm/adc_pcm.h"
#if CONFIG_APRS
#include "audio/tone_synth/tone_synth.h"
#endif

#define SAMPLE_TIM_N		6u
#define SAMPLE_TIMER		MCU_TIM(SAMPLE_TIM_N)
// The timer's clock: the core clock (APB1 at half of it, so its timers run at twice that)
#define SAMPLE_TAP_TIMER_HZ	SystemCoreClock
#define SAMPLE_IRQ_PRIORITY	3

// --- Receive ---
static adc_pcm_t ring;
static volatile uint32_t ticks;		// samples taken since the start, dropped ones too
static uint32_t start_us, rate_hz, dropped_seen;
static uint8_t pin_ch = 0xFFu;
static bool rx_on;

static uint8_t over_n, over_ph, over_got;
static bool over_started;		// the tick before started a conversion (mcu_adc_sample_start refuses during a read)
static uint32_t over_acc;
static uint16_t over_last;

// The levels for sample_tap_rx_levels, from the reader's side
static uint16_t lvl_peak;
static uint64_t lvl_sq;
static uint32_t lvl_n, lvl_read;

// --- Transmit: the ring of codes, read by the handler from head, written from tail ---
static sample_tap_out_t out;
static void *tx_ring;
static bool tx_wide;			// two bytes a code
static uint16_t tx_mask;
static volatile uint16_t tx_head, tx_tail, tx_last;
static volatile bool tx_on;
static int32_t (*volatile tx_next)(void);	// sample_tap_tx_play's source, until its end

// hot: in the GD32F303's fast flash (common.ld). From the slow flash at 64 kHz the handler starved the tasks: the
// watchdog fired
__attribute__((hot)) void MCU_TIM6_HANDLER(void)
{
	MCU_TIM_SR(SAMPLE_TIMER) = 0;
	if (tx_on) {
		int32_t (*next)(void) = tx_next;
		if (next != NULL) {
			int32_t v = next();
			if (v == SAMPLE_TAP_END) {
				tx_next = NULL;
				*out.reg = out.center;
			} else {
				*out.reg = sample_tap_code(&out, v);
			}
			return;
		}
		uint16_t h = tx_head;
		if (h != tx_tail) {
			tx_last = tx_wide ? ((const uint16_t *)tx_ring)[h] : ((const uint8_t *)tx_ring)[h];
			tx_head = (uint16_t)((h + 1u) & tx_mask);
		}
		*out.reg = tx_last;
		return;
	}
	if (over_started) {
		over_acc += mcu_adc_sample_value();
		over_got++;
	}
	over_started = mcu_adc_sample_start();
	if (++over_ph < over_n) {
		return;
	}
	ticks++;
	// A sample whose readings a task's conversion took (mcu_io.h) repeats the last one
	if (over_got != 0u) {
		over_last = (uint16_t)((over_acc + over_got / 2u) / over_got);
	}
	adc_pcm_put(&ring, over_last);
	over_acc = 0;
	over_ph = 0;
	over_got = 0;
}

static void timer_stop(void)
{
	NVIC_DisableIRQ(MCU_TIM6_IRQn);
	MCU_TIM_DIER(SAMPLE_TIMER) = 0;
	MCU_TIM_CR1(SAMPLE_TIMER) = 0;
	MCU_TIM_SR(SAMPLE_TIMER) = 0;
	NVIC_ClearPendingIRQ(MCU_TIM6_IRQn);
}

// The timer running at hz with its interrupt on; the caller set the direction's state first
static void timer_start(uint32_t hz)
{
	MCU_TIM_CR1(SAMPLE_TIMER) = MCU_TIM_CR1_URS;
	MCU_TIM_PSC(SAMPLE_TIMER) = 0;
	MCU_TIM_ARR(SAMPLE_TIMER) = SAMPLE_TAP_TIMER_HZ / hz - 1u;
	MCU_TIM_EGR(SAMPLE_TIMER) = MCU_TIM_EGR_UG;
	MCU_TIM_SR(SAMPLE_TIMER) = 0;
	MCU_TIM_DIER(SAMPLE_TIMER) = MCU_TIM_DIER_UIE;
	NVIC_SetPriority(MCU_TIM6_IRQn, SAMPLE_IRQ_PRIORITY);
	NVIC_EnableIRQ(MCU_TIM6_IRQn);
}

bool sample_tap_rx_start(uint8_t ch, uint32_t hz, uint16_t *buf, uint16_t len)
{
	if (rx_on || tx_on || hz == 0u) {
		return false;
	}
	if (ch != pin_ch) {
		mcu_adc_sample_init(ch);
		pin_ch = ch;
	}
	mcu_tim_clock_on(SAMPLE_TIM_N);
	timer_stop();
	adc_pcm_init(&ring, buf, len, 12, 2048);
	ticks = 0;
	dropped_seen = 0;
	rate_hz = hz;
	lvl_peak = 0;
	lvl_sq = 0;
	lvl_n = 0;
	lvl_read = 0;
	over_started = mcu_adc_sample_start();		// the first tick reads a real conversion
	over_last = 2048u;
	over_n = hz >= SAMPLE_TAP_OVER_MIN_HZ ? SAMPLE_TAP_OVER_N : 1u;
	over_ph = 0;
	over_got = 0;
	over_acc = 0;
	timer_start(hz * over_n);
	start_us = hal_micros();	// reading 0 is the conversion started above
	MCU_TIM_CR1(SAMPLE_TIMER) |= MCU_TIM_CR1_CEN;
	rx_on = true;
	return true;
}

uint16_t sample_tap_rx_read(int16_t *buf, uint16_t max)
{
	if (!rx_on) {
		return 0;
	}
	uint32_t dropped = ring.dropped;
	if (dropped != dropped_seen) {
		dropped_seen = dropped;
		adc_pcm_flush(&ring);
		return 0;
	}
	uint16_t n = adc_pcm_read(&ring, buf, max);
	for (uint16_t i = 0; i < n; i++) {
		int32_t x = buf[i];
		uint16_t a = (uint16_t)(x < 0 ? -x : x);
		if (a > lvl_peak) {
			lvl_peak = a;
		}
		lvl_sq += (uint64_t)(x * x);
	}
	lvl_n += n;
	lvl_read += n;
	return n;
}

void sample_tap_rx_flush(void)
{
	if (rx_on) {
		dropped_seen = ring.dropped;
		adc_pcm_flush(&ring);
	}
}

uint32_t sample_tap_rx_time_us(void)
{
	uint32_t t, n;
	do {
		t = ticks;
		n = adc_pcm_count(&ring);
	} while (t != ticks);
	// The oldest sample held is sample t - n; a 64-bit divide, once a read
	return start_us + (uint32_t)((uint64_t)(t - n) * 1000000u / rate_hz);
}

static uint16_t isqrt32(uint32_t v)
{
	uint32_t r = 0, b = 1u << 30;
	while (b > v) {
		b >>= 2;
	}
	while (b != 0u) {
		if (v >= r + b) {
			v -= r + b;
			r = (r >> 1) + b;
		} else {
			r >>= 1;
		}
		b >>= 2;
	}
	return (uint16_t)r;
}

void sample_tap_rx_levels(uint16_t *peak, uint16_t *rms, uint32_t *read, uint32_t *dropped)
{
	*peak = lvl_peak;
	*rms = lvl_n != 0u ? isqrt32((uint32_t)(lvl_sq / lvl_n)) : 0u;
	*read = lvl_read;
	*dropped = ring.dropped;
	lvl_peak = 0;
	lvl_sq = 0;
	lvl_n = 0;
}

void sample_tap_rx_stop(void)
{
	if (rx_on && mcu_tim_clocked(SAMPLE_TIM_N)) {
		timer_stop();
	}
	rx_on = false;
}

bool sample_tap_rx_running(void)
{
	return rx_on;
}

void sample_tap_tx_ring(const sample_tap_out_t *o, void *mem, uint16_t bytes)
{
	uint16_t len = 1;

	tx_on = false;
	out = *o;
	tx_wide = o->max > 0xFFu;
	if (mem != NULL) {
		uint16_t n = tx_wide ? (uint16_t)(bytes / 2u) : bytes;
		while ((uint16_t)(len * 2u) != 0u && (uint16_t)(len * 2u) <= n) {
			len = (uint16_t)(len * 2u);
		}
	}
	tx_ring = len > 1u ? mem : NULL;
	tx_mask = (uint16_t)(len - 1u);
	tx_head = tx_tail = 0;
	tx_last = o->center;
}

uint16_t sample_tap_tx_put(const int16_t *s, uint16_t n)
{
	if (tx_ring == NULL) {
		return 0;
	}
	uint16_t t = tx_tail, room = (uint16_t)((tx_head - t - 1u) & tx_mask), k;
	if (n > room) {
		n = room;
	}
	for (k = 0; k < n; k++) {
		uint16_t c = sample_tap_code(&out, s[k]);
		if (tx_wide) {
			((uint16_t *)tx_ring)[t] = c;
		} else {
			((uint8_t *)tx_ring)[t] = (uint8_t)c;
		}
		t = (uint16_t)((t + 1u) & tx_mask);
	}
	tx_tail = t;
	return n;
}

static bool tx_go(uint32_t hz)
{
	mcu_tim_clock_on(SAMPLE_TIM_N);
	timer_stop();
	*out.reg = tx_last;
	tx_on = true;
	timer_start(hz);
	MCU_TIM_CR1(SAMPLE_TIMER) |= MCU_TIM_CR1_CEN;
	return true;
}

bool sample_tap_tx_start(uint32_t hz)
{
	if (rx_on || tx_on || tx_ring == NULL || out.reg == NULL || hz == 0u) {
		return false;
	}
	return tx_go(hz);
}

bool sample_tap_tx_play(const sample_tap_out_t *o, uint32_t hz, int32_t (*next)(void))
{
	if (rx_on || tx_on || o->reg == NULL || next == NULL || hz == 0u) {
		return false;
	}
	sample_tap_tx_ring(o, NULL, 0);
	tx_next = next;
	return tx_go(hz);
}

void sample_tap_tx_stop(void)
{
	if (!tx_on) {
		return;
	}
	if (mcu_tim_clocked(SAMPLE_TIM_N)) {
		timer_stop();
	}
	tx_on = false;
	tx_next = NULL;
	*out.reg = out.center;
	tx_ring = NULL;
}

bool sample_tap_tx_running(void)
{
	return tx_on;
}

bool sample_tap_tx_playing(void)
{
	return tx_on && tx_next != NULL;
}

#if CONFIG_APRS
static afsk_tx_t afsk;

static int32_t afsk_next(void)
{
	int32_t d = afsk_tx_next(&afsk);

	return d < 0 ? SAMPLE_TAP_END : (d - 128) * 256;
}

bool sample_tap_afsk(const sample_tap_out_t *o, uint32_t hz, const uint8_t *tones, uint16_t nbits, uint16_t baud,
		     uint16_t mark_hz, uint16_t space_hz, uint8_t amp)
{
	if (nbits == 0u || baud == 0u || hz == 0u || rx_on || tx_on) {
		return false;
	}
	afsk_tx_init(&afsk, tones, nbits, baud, mark_hz, space_hz, amp, SAMPLE_TAP_TIMER_HZ / hz, SAMPLE_TAP_TIMER_HZ);
	return sample_tap_tx_play(o, hz, afsk_next);
}
#endif

#endif
