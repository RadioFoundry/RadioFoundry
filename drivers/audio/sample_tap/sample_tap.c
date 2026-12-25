// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Audio sampled by DMA and sent at a fixed rate on one timer (sample_tap.h).
#include "config.h"
// Its interrupt handlers only where a feature samples or sends
#define TAP_TONES		(CONFIG_DTMF || CONFIG_FM_TX_TONES)
#if CONFIG_APRS || CONFIG_AIR || TAP_TONES || CONFIG_NET_USRP
#include "sample_tap.h"
#include "mcu_io.h"
#include "hal_time.h"
#if CONFIG_APRS || TAP_TONES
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
static bool rx_on;
static void (*volatile rx_hook)(void);

// The DMA's buffer of readings (the first half of the board's ring; the ring of samples is the second) and the next
// reading to take from it
static uint16_t *dma_buf;
static uint16_t dma_len, dma_at;
static uint8_t over_n;

// The levels for sample_tap_rx_levels, from the reader's side
static uint16_t lvl_peak;
static uint64_t lvl_sq;
static uint32_t lvl_n, lvl_read;

// --- Transmit: the ring of codes, read by the handler from head, written from tail ---
static sample_tap_out_t out;
static void *tx_ring;
static bool tx_wide;			// two bytes a code
static uint16_t tx_mask;
static volatile uint16_t tx_last;
static volatile bool tx_on;
static int32_t (*volatile tx_next)(void);	// sample_tap_tx_play's source, until its end
#if defined(MCU_OUT_STREAM)
// The ring by DMA (sample_tap.h): the interrupt handler only plays the sources
#define TX_DMA			1
static sample_tap_ring_t txr;
static volatile bool tx_dma_on;		// the DMA runs the ring: false before the start and after a stop
#else
#define TX_DMA			0
static volatile uint16_t tx_head, tx_tail;
#endif

// Each half of the DMA's buffer: its readings, over_n averaged into each sample, into the ring. Up to where the DMA is
// now, so one late call takes both halves
__attribute__((hot)) void MCU_ADC_STREAM_HANDLER(void)
{
	mcu_adc_stream_ack();
	ticks += sample_tap_average(dma_buf, dma_len, &dma_at, mcu_adc_stream_pos(dma_len), over_n, &ring);
	if (rx_hook != NULL) {
		rx_hook();
	}
}

// hot: in the GD32F303's fast flash (common.ld). From the slow flash at 64 kHz the handler starved the tasks: the
// watchdog fired
__attribute__((hot)) void MCU_TIM6_HANDLER(void)
{
	MCU_TIM_SR(SAMPLE_TIMER) = 0;
	if (!tx_on) {
		return;
	}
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
#if !TX_DMA
	uint16_t h = tx_head;
	if (h != tx_tail) {
		tx_last = tx_wide ? ((const uint16_t *)tx_ring)[h] : ((const uint8_t *)tx_ring)[h];
		tx_head = (uint16_t)((h + 1u) & tx_mask);
	}
	*out.reg = tx_last;
#endif
}

#if TX_DMA
// Each half of the ring played: stopped once what is in place won't last the next half (the writer gone). The
// output keeps the last code the DMA moved
__attribute__((hot)) void MCU_OUT_STREAM_HANDLER(void)
{
	mcu_out_stream_ack();
	if (sample_tap_ring_half(&txr, mcu_out_stream_pos(txr.len))) {
		mcu_out_stream_stop();
		tx_dma_on = false;
	}
}

static void dma_stop(void)
{
	NVIC_DisableIRQ(MCU_OUT_STREAM_IRQn);
	mcu_out_stream_stop();
	tx_dma_on = false;
	NVIC_ClearPendingIRQ(MCU_OUT_STREAM_IRQn);
}

// The ring from its first code
static void dma_start(void)
{
	txr.base = 0;
	tx_dma_on = true;
	NVIC_ClearPendingIRQ(MCU_OUT_STREAM_IRQn);
	NVIC_SetPriority(MCU_OUT_STREAM_IRQn, SAMPLE_IRQ_PRIORITY);
	NVIC_EnableIRQ(MCU_OUT_STREAM_IRQn);
	mcu_out_stream_start(out.reg, tx_ring, txr.len, tx_wide);
}
#endif

static void timer_stop(void)
{
	NVIC_DisableIRQ(MCU_TIM6_IRQn);
	MCU_TIM_DIER(SAMPLE_TIMER) = 0;
	MCU_TIM_CR1(SAMPLE_TIMER) = 0;
	MCU_TIM_SR(SAMPLE_TIMER) = 0;
	NVIC_ClearPendingIRQ(MCU_TIM6_IRQn);
}

// The timer running at hz with its interrupt on, or with its update's DMA request instead (dma); the caller set the
// direction's state first
static void timer_start(uint32_t hz, bool dma)
{
	MCU_TIM_CR1(SAMPLE_TIMER) = MCU_TIM_CR1_URS;
	MCU_TIM_PSC(SAMPLE_TIMER) = 0;
	MCU_TIM_ARR(SAMPLE_TIMER) = SAMPLE_TAP_TIMER_HZ / hz - 1u;
	MCU_TIM_EGR(SAMPLE_TIMER) = MCU_TIM_EGR_UG;
	MCU_TIM_SR(SAMPLE_TIMER) = 0;
#if TX_DMA
	if (dma) {
		MCU_TIM_DIER(SAMPLE_TIMER) = MCU_TIM_DIER_UDE;
		return;
	}
#else
	(void)dma;
#endif
	MCU_TIM_DIER(SAMPLE_TIMER) = MCU_TIM_DIER_UIE;
	NVIC_SetPriority(MCU_TIM6_IRQn, SAMPLE_IRQ_PRIORITY);
	NVIC_EnableIRQ(MCU_TIM6_IRQn);
}

bool sample_tap_rx_start(uint8_t ch, uint32_t hz, uint16_t *buf, uint16_t len)
{
	if (rx_on || tx_on || hz == 0u || len < 4u) {
		return false;
	}
	over_n = hz >= SAMPLE_TAP_OVER_MIN_HZ ? SAMPLE_TAP_OVER_N : 1u;
	// Half the memory each, the DMA's a whole number of samples a half
	dma_buf = buf;
	dma_len = (uint16_t)(len / 2u / (2u * over_n) * (2u * over_n));
	dma_at = 0;
	adc_pcm_init(&ring, buf + len / 2u, (uint16_t)(len / 2u), 12, 2048);
	ticks = 0;
	dropped_seen = 0;
	rate_hz = hz;
	lvl_peak = 0;
	lvl_sq = 0;
	lvl_n = 0;
	lvl_read = 0;
	NVIC_ClearPendingIRQ(MCU_ADC_STREAM_IRQn);
	NVIC_SetPriority(MCU_ADC_STREAM_IRQn, SAMPLE_IRQ_PRIORITY);
	NVIC_EnableIRQ(MCU_ADC_STREAM_IRQn);
	start_us = hal_micros();	// reading 0 is the first trigger's, a period after the start
	mcu_adc_stream_start(ch, hz * over_n, dma_buf, dma_len);
	rx_on = true;
	return true;
}

__attribute__((hot)) uint16_t sample_tap_rx_read(int16_t *buf, uint16_t max)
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

__attribute__((hot)) uint32_t sample_tap_rx_time_us(void)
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
	if (rx_on) {
		mcu_adc_stream_stop();
		NVIC_DisableIRQ(MCU_ADC_STREAM_IRQn);
	}
	rx_hook = NULL;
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
	tx_last = o->center;
#if TX_DMA
	sample_tap_ring_init(&txr, len);
#else
	tx_head = tx_tail = 0;
#endif
}

#if TX_DMA
// The codes at the writer's place, then the center behind them. Before the start, and after the interrupt stopped
// the DMA (the writer was gone), the DMA's position is the ring's first code; the second starts the ring over with
// these codes first, as the interrupt path plays the next code at once after it ran dry
static uint16_t dma_put(const int16_t *s, uint16_t n)
{
	bool restart = tx_on && !tx_dma_on;
	bool moving = tx_dma_on;

	if (restart) {
		sample_tap_ring_init(&txr, txr.len);
	}
	uint32_t done = moving ? sample_tap_ring_done(&txr, mcu_out_stream_pos(txr.len)) : 0u;
	uint16_t room = sample_tap_ring_room(&txr, done, moving);

	if (n > room) {
		n = room;
	}
	for (uint16_t k = 0; k < n; k++) {
		uint16_t c = sample_tap_code(&out, s[k]), i = (uint16_t)((txr.w + k) & tx_mask);
		if (tx_wide) {
			((uint16_t *)tx_ring)[i] = c;
		} else {
			((uint8_t *)tx_ring)[i] = (uint8_t)c;
		}
	}
	txr.w += n;
	sample_tap_ring_hold(&txr, tx_ring, tx_wide, done, out.center);
	if (restart) {
		dma_start();
	} else if (moving && !tx_dma_on) {
		return 0;	// stopped meanwhile: these go again, from the ring's first code
	}
	return n;
}
#endif

uint16_t sample_tap_tx_put(const int16_t *s, uint16_t n)
{
	if (tx_ring == NULL) {
		return 0;
	}
#if TX_DMA
	return dma_put(s, n);
#else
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
#endif
}

static bool tx_go(uint32_t hz, bool dma)
{
	mcu_tim_clock_on(SAMPLE_TIM_N);
	timer_stop();
	*out.reg = tx_last;
	tx_on = true;
	timer_start(hz, dma);
	MCU_TIM_CR1(SAMPLE_TIMER) |= MCU_TIM_CR1_CEN;
	return true;
}

bool sample_tap_tx_start(uint32_t hz)
{
	if (rx_on || tx_on || tx_ring == NULL || out.reg == NULL || hz == 0u) {
		return false;
	}
#if TX_DMA
	// What was written before the start, then the center; the DMA's first request comes a tick after the timer's
	sample_tap_ring_hold(&txr, tx_ring, tx_wide, 0u, out.center);
	*out.reg = out.center;
	dma_start();
	return tx_go(hz, true);
#else
	return tx_go(hz, false);
#endif
}

bool sample_tap_tx_play(const sample_tap_out_t *o, uint32_t hz, int32_t (*next)(void))
{
	if (rx_on || tx_on || o->reg == NULL || next == NULL || hz == 0u) {
		return false;
	}
	sample_tap_tx_ring(o, NULL, 0);
	tx_next = next;
	return tx_go(hz, false);
}

void sample_tap_rx_hook(void (*hook)(void))
{
	rx_hook = hook;
}

__attribute__((hot)) bool sample_tap_rx_next(int16_t *s)
{
	return adc_pcm_read(&ring, s, 1) == 1u;
}

void sample_tap_tx_stop(void)
{
	if (!tx_on) {
		return;
	}
	if (mcu_tim_clocked(SAMPLE_TIM_N)) {
		timer_stop();
	}
#if TX_DMA
	dma_stop();
#endif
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

#if CONFIG_NET_USRP
bool sample_tap_tx_source(const sample_tap_out_t *o, uint32_t hz, int32_t (*next)(void))
{
	if (tx_on || o->reg == NULL || next == NULL || hz == 0u) {
		return false;
	}
	sample_tap_tx_ring(o, NULL, 0);
	tx_next = next;
	return tx_go(hz, false);
}
#endif

#if TAP_TONES
// The tones' state: written by a task while the handler plays them, a value at a time. A sample made between two of
// the writes mixes the old tone and the new for one sample
static volatile uint16_t tone_ph1, tone_ph2, tone_step1, tone_step2;
static volatile uint8_t tone_a1, tone_a2;

static int32_t tones_next(void)
{
	uint16_t p1 = (uint16_t)(tone_ph1 + tone_step1), p2 = (uint16_t)(tone_ph2 + tone_step2);

	tone_ph1 = p1;
	tone_ph2 = p2;
	return (tone_sine(p1, tone_a1) + tone_sine(p2, tone_a2)) * 256;
}

bool sample_tap_tones_playing(void)
{
	return tx_on && tx_next == tones_next;
}

bool sample_tap_tones(const sample_tap_out_t *o, uint32_t hz, uint16_t f1, uint8_t a1, uint16_t f2, uint8_t a2)
{
	if (hz == 0u || o->reg == NULL || (tx_on && tx_next != tones_next)) {
		return false;
	}
	uint32_t clocks = SAMPLE_TAP_TIMER_HZ / hz;
	tone_step1 = tone_step(f1, clocks, SAMPLE_TAP_TIMER_HZ);
	tone_step2 = tone_step(f2, clocks, SAMPLE_TAP_TIMER_HZ);
	tone_a1 = a1;
	tone_a2 = f2 != 0u ? a2 : 0u;
	if (tx_on) {
		return true;	// the tones playing: phase continuous
	}
	tone_ph1 = tone_ph2 = 0;
	sample_tap_tx_ring(o, NULL, 0);
	tx_next = tones_next;
	return tx_go(hz, false);
}
#endif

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
