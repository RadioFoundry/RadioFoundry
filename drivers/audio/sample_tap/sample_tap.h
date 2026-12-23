// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Audio sampled and sent by the MCU at a fixed rate: the receive audio on an ADC pin for a task to read as PCM (APRS
// receive, hal_afsk.h rx_read; the air tap's receive, hal_baseband_t), and samples written to an output register (a
// DAC's data register or a PWM channel's duty) for the transmitter (the air tap's transmit, APRS's tones). For the
// radios whose RF chip's audio reaches an ADC pin, and whose transmitter takes a DAC or PWM output.
//
// One direction at a time (the users are half duplex): a start in one direction fails while the other runs.
//
// Receive: the platform's ADC stream (mcu_io.h: its own ADC, a hardware trigger, DMA into a circular buffer), so the
// sample times carry no interrupt latency and the key ladders' and knobs' reads never cost a sample. The DMA's half
// and full interrupts (SAMPLE_IRQ priority 3, no RTOS call) put the readings in a ring (drivers/audio/adc_pcm) that a
// task reads as PCM with the bias removed. At SAMPLE_TAP_OVER_MIN_HZ and up, SAMPLE_TAP_OVER_N readings are averaged
// into each sample: the pin carries noise past the sample rate, and a single reading folds it into the band. Below
// it, single readings. The board's receive memory holds both: the DMA's buffer in its first half, the ring in the
// second.
//
// Transmit: the timer mcu_io.h calls MCU_TIM6 at SAMPLE_IRQ priority 3, above the syscall level so no critical section
// delays a sample (jitter on the tones); its handler makes no RTOS call.
// Transmit: each tick writes a code to the output register, from a ring the board's task fills ahead (the soft
// modem's samples) or from a source called in the handler (tones made per sample, tone_synth.h). A code is
// center + s x gain / 2^24 for a sample s, within the output's min..max; a ring of codes that fit a byte takes a byte
// each. An empty ring holds the last code (by DMA, the center: the codes behind the writer's are set to it as the DMA
// frees them, as a write to all of them would cost a ring per write); the end of a source holds the center. Where the platform has the output stream, the ring goes out by DMA (below), with no interrupt per code.
//
// The board owns the rings' memory (a power of two of entries), so it can share it with other users of the same RAM
// while the tap is stopped. A board adds drivers/audio/sample_tap and drivers/audio/adc_pcm to BOARD_DIRS.
#ifndef SAMPLE_TAP_H
#define SAMPLE_TAP_H

#include <stdint.h>
#include <stdbool.h>
#include "../adc_pcm/adc_pcm.h"

#define SAMPLE_TAP_OVER_N	4u
#define SAMPLE_TAP_OVER_MIN_HZ	16000u

// --- Receive ---
// Start sampling ADC channel ch (the board has set its pin analog) at hz into ring (len readings: the DMA's buffer and
// the ring, len / 2 each, len a power of two). False when either direction runs
bool sample_tap_rx_start(uint8_t ch, uint32_t hz, uint16_t *ring, uint16_t len);
// Up to max samples since the last read; 0 when none. Readings lost to a full ring drop what is held, and the next
// read starts after the hole (sample_tap_rx_time_us says where)
uint16_t sample_tap_rx_read(int16_t *buf, uint16_t max);
// Forget what is held (the reader's side: while the board doesn't receive what the reader wants)
void sample_tap_rx_flush(void);
// When the oldest sample held was taken, on hal_micros
uint32_t sample_tap_rx_time_us(void);
// Levels of the samples read since the last call, for a view: peak and RMS in PCM units, the count read and lost
void sample_tap_rx_levels(uint16_t *peak, uint16_t *rms, uint32_t *read, uint32_t *dropped);
void sample_tap_rx_stop(void);
bool sample_tap_rx_running(void);

// The DMA's readings from *at up to to (a circular buffer of len, len a multiple of n), n averaged (rounded) into each
// sample put in ring; returns the samples put. A part of n left over waits for the next call (pure: the host tests
// check it)
static inline uint16_t sample_tap_average(const volatile uint16_t *buf, uint16_t len, uint16_t *at, uint16_t to, uint8_t n,
					  adc_pcm_t *ring)
{
	uint16_t a = *at, put = 0;

	while ((uint16_t)((to + len - a) % len) >= n) {
		uint32_t acc = 0;
		for (uint8_t k = 0; k < n; k++) {
			acc += buf[a];
			if (++a == len) {
				a = 0;
			}
		}
		adc_pcm_put(ring, (uint16_t)((acc + n / 2u) / n));
		put++;
	}
	*at = a;
	return put;
}

// --- Transmit ---
typedef struct {
	volatile uint32_t *reg;		// written each tick: a DAC's data register, a PWM channel's compare register
	uint16_t min, max;		// the codes it takes
	uint16_t center;		// the code for silence: written at the end and the stop
	int32_t gain;			// Q24: codes a sample unit
} sample_tap_out_t;

#define SAMPLE_TAP_END		INT32_MIN	// a source's end

// The code for sample s (pure: the host tests check it)
static inline uint16_t sample_tap_code(const sample_tap_out_t *o, int32_t s)
{
	int32_t c = (int32_t)o->center + (int32_t)(((int64_t)s * o->gain + (1 << 23)) >> 24);

	return (uint16_t)(c < (int32_t)o->min ? o->min : c > (int32_t)o->max ? o->max : c);
}

// The ring by DMA (platforms with mcu_io.h's MCU_OUT_STREAM): the timer's update moves the next code to the output,
// so the DMA's position runs on whether or not the writer kept up, and a circular DMA would replay old codes. So each
// write also fills the rest of the ring with a hold code (a code it wrote) up to the code before the DMA's,
// and the DMA's half and full interrupts stop it, the output holding its last code, once that fill would not last
// the next half (the writer gone for half a ring). A writer the DMA has caught up with moves on to
// SAMPLE_TAP_RING_LEAD codes ahead of it; after a stop the next write starts the ring again from its first code.
// The counts are of codes since the start, so they never wrap in a ring's length. Pure: the host tests check them
#define SAMPLE_TAP_RING_LEAD	4u	// codes: room for the writer's own delay between reading the DMA and writing
typedef struct {
	volatile uint32_t base;	// the codes the DMA had taken at its last half
	uint32_t w;		// the codes written
	volatile uint32_t fill;	// the codes in place, written then held, up to here
	uint16_t len;		// a power of two
} sample_tap_ring_t;

static inline void sample_tap_ring_init(sample_tap_ring_t *r, uint16_t len)
{
	r->base = 0;
	r->w = 0;
	r->fill = 0;
	r->len = len;
}

// The codes the DMA has taken, its next one at pos (any base from its last lap gives the same)
static inline uint32_t sample_tap_ring_done(const sample_tap_ring_t *r, uint16_t pos)
{
	uint32_t b = r->base;

	return b + ((uint32_t)(pos - b) & (r->len - 1u));
}

// The codes that fit before the DMA taken done. A running DMA (moving) that has caught up with the writer, or
// nearly, moves the writer to SAMPLE_TAP_RING_LEAD codes ahead of it
static inline uint16_t sample_tap_ring_room(sample_tap_ring_t *r, uint32_t done, bool moving)
{
	if (moving && (int32_t)(r->w - (done + SAMPLE_TAP_RING_LEAD)) < 0) {
		r->w = done + SAMPLE_TAP_RING_LEAD;
	}
	return (uint16_t)(done + r->len - 1u - r->w);
}

// After a write: the hold code on to the code before done's, which the DMA has taken. Only the codes not yet in
// place, the ones the DMA has freed since, so the hold code must not change while the ring runs
static inline void sample_tap_ring_hold(sample_tap_ring_t *r, void *mem, bool wide, uint32_t done, uint16_t code)
{
	uint32_t end = done + r->len - 1u;
	uint16_t mask = (uint16_t)(r->len - 1u);
	uint32_t from = (int32_t)(r->fill - r->w) > 0 ? r->fill : r->w;

	for (uint32_t i = from; (int32_t)(end - i) > 0; i++) {
		if (wide) {
			((uint16_t *)mem)[i & mask] = code;
		} else {
			((uint8_t *)mem)[i & mask] = (uint8_t)code;
		}
	}
	r->fill = end;
}

// The DMA's half or full interrupt, its next code at pos: true when it must stop, as what is in place won't last the
// half now playing
static inline bool sample_tap_ring_half(sample_tap_ring_t *r, uint16_t pos)
{
	uint32_t done = sample_tap_ring_done(r, pos);
	uint32_t half = r->len / 2u;

	r->base = done - (done & (half - 1u));
	return (int32_t)(r->fill - (r->base + half)) < 0;
}

// Set the output and the ring (bytes of memory, the board's), the clock stopped. The ring takes the largest power of
// two of codes that fits
void sample_tap_tx_ring(const sample_tap_out_t *out, void *mem, uint16_t bytes);
// Queue up to n samples; returns how many fit
uint16_t sample_tap_tx_put(const int16_t *s, uint16_t n);
// Start clocking the queued codes out at hz. False while receiving, without a ring, or already running
bool sample_tap_tx_start(uint32_t hz);
// Or each tick's sample from next(), called in the handler (no RTOS call, no division), until it returns
// SAMPLE_TAP_END; then the center, until sample_tap_tx_stop. False while either direction runs
bool sample_tap_tx_play(const sample_tap_out_t *out, uint32_t hz, int32_t (*next)(void));
// The same without a ring, so like the tones it plays while the receive side runs (CONFIG_NET_USRP). False while the
// transmit side runs
bool sample_tap_tx_source(const sample_tap_out_t *out, uint32_t hz, int32_t (*next)(void));
// A reader in the receive side's own interrupt (crossband repeat): hook, NULL for none, runs after each half of the DMA's
// buffer went into the ring and takes the samples with sample_tap_rx_next. Not together with a task's
// sample_tap_rx_read. Set it before the start; the stop clears it
void sample_tap_rx_hook(void (*hook)(void));
bool sample_tap_rx_next(int16_t *s);
// The clock stopped, the output at its center, the ring forgotten. Plain register writes: safe from any context,
// and nothing when the tap isn't transmitting (the receive side keeps running)
void sample_tap_tx_stop(void);
bool sample_tap_tx_running(void);
// A source plays and has not yet returned its end
bool sample_tap_tx_playing(void);

// Up to two sines summed, played at hz from tone_synth.h: f1 at peak a1 and f2 at peak a2 (a1 + a2 at most 127), in
// sample units of 256 (the output's gain sets the deviation). FM transmit's tones: DTMF's pair, a single tone (f2 or
// a2 0: the 1750 Hz burst, a roger beep; CONFIG_DTMF or CONFIG_FM_TX_TONES) and a keyed tone (the same frequencies with both peaks 0: a silent carrier,
// the phases kept). Called while its tones play, the new ones follow on phase continuous; otherwise they start at
// phase 0. Needs no ring, so it plays while the receive side runs (its own ADC and timer). False while a ring or
// another source transmits. Plays until sample_tap_tx_stop
bool sample_tap_tones(const sample_tap_out_t *out, uint32_t hz, uint16_t f1, uint8_t a1, uint16_t f2, uint8_t a2);
// sample_tap_tones() is what plays now
bool sample_tap_tones_playing(void);

// APRS's tones (hal_afsk.h tx_start's arguments; CONFIG_APRS) played at hz from tone_synth.h's AFSK, peak amp (at
// most 127) in sample units of 256: the output's gain sets the deviation. sample_tap_tx_playing() until the last symbol
bool sample_tap_afsk(const sample_tap_out_t *out, uint32_t hz, const uint8_t *tones, uint16_t nbits, uint16_t baud,
		     uint16_t mark_hz, uint16_t space_hz, uint8_t amp);

#endif
