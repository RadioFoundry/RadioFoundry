// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GMSK for D-STAR DV (docs/spec/dstar-modem.md 2): 4800 bps, BT = 0.5, modulation index 0.5 (+-1200 Hz), sent as
// audio into an FM modulator with a flat path and received as the FM discriminator's output, the way a radio without
// an I/Q path carries it. 1 is a positive deviation (JARL D-STAR standard, appendix 1.5); the board says whether its
// paths invert.
//   - the modulator is the soft modem's transmitter (core/air/air_softmodem.h) on D-STAR's profile (dstar_air.h),
//     opened on the board's transmit path as a hal_baseband_t: its rate, band and any high-pass corner to undo
//     (tx_hp_dhz) are the board's description, and the transmitter undoes the corner. Here: bits to its symbols, and
//     its samples handed out as a board's pull asks for them
//   - the demodulator takes discriminator samples at 8 to 96 kHz and hands soft bits to the deframer: the bit clock
//     from the zero crossings (a phase and frequency loop, so the transmitter's clock may be a few hundred ppm off),
//     the decisions sampled between samples by interpolation, the DC (a frequency offset) and the level tracked from
//     the decisions
// Integer only (the HR_C7000's CK803S has no FPU). No RTOS, no board.
#ifndef RFOUNDRY_DSTAR_GMSK_H
#define RFOUNDRY_DSTAR_GMSK_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "air/air_softmodem.h"

#define DSTAR_BAUD		4800u
#define DSTAR_DEV_HZ		1200u	// the deviation of a long run of one value
#define DSTAR_RATE_MIN		8000u	// the demodulator's rates
#define DSTAR_RATE_MAX		96000u

// --- modulator ---

// The next air bit: 0 or 1, -1 when there are no more (dstar_tx_bit fits)
typedef int (*dstar_bit_pull_t)(void *ctx);

typedef struct {
	air_softmodem_tx_t tx;	// the soft modem's transmitter on D-STAR's profile
	dstar_bit_pull_t pull;
	void *ctx;
	int16_t pend[AIR_SOFTMODEM_TX_SPS_MAX];	// a symbol's samples not yet handed out
	uint8_t pend_n, pend_at;
	uint8_t tail;		// once the bits ran out: the transmitter's tail symbols still to send + 1 (0 before)
	bool done;
	uint32_t bits, samples;
} dstar_gmsk_mod_t;

// Start a transmission on the board's transmit path bb (its tx_* description, read here only: the samples go by the
// caller's route) at cpk counts a kHz. False when D-STAR's profile doesn't fit it (air_softmodem_tx_fit_path: no
// scale, a rate it can't make, a band too narrow)
bool dstar_gmsk_mod_open(dstar_gmsk_mod_t *m, const hal_baseband_t *bb, uint16_t cpk, dstar_bit_pull_t pull,
			 void *ctx);
// Up to max samples. Returns the number written; fewer than max (0 at last) once the bits ran out and the last
// pulse is out
size_t dstar_gmsk_mod(dstar_gmsk_mod_t *m, int16_t *out, size_t max);

// --- demodulator ---

// One bit: soft positive for 1, negative for 0, unit the magnitude of a clean bit (dstar_rx_bit fits)
typedef void (*dstar_soft_push_t)(void *ctx, int16_t soft, int16_t unit);

#define DSTAR_BOX_MAX		10u	// the pre-filter's length limit: half a bit at 96 kHz

typedef struct {
	uint32_t step;		// nominal bit time per sample
	int32_t adj;		// the frequency loop's correction to step
	int64_t phase;		// 0 = a bit boundary, 2^31 = the middle of a bit, 2^32 the next boundary
	bool decided;		// this bit's middle is past and its decision made
	int32_t prev;		// the previous sample less the DC
	int32_t dc, lev;	// DC and level, Q8
	int32_t kdc;		// the searching DC average's weight, Q16
	bool locked;		// slow loops (the deframer found a sync)
	bool invert;		// the board's discriminator is inverted
	uint8_t box_n, box_pos;
	int32_t box[DSTAR_BOX_MAX], box_sum;
	dstar_soft_push_t push;
	void *ctx;
	uint32_t bits, crossings;
} dstar_gmsk_demod_t;

bool dstar_gmsk_demod_init(dstar_gmsk_demod_t *d, uint32_t rate, dstar_soft_push_t push, void *ctx);
void dstar_gmsk_demod(dstar_gmsk_demod_t *d, const int16_t *s, size_t n);
// The loops' speed: fast while looking for a transmission, slow once one is found (the deframer's lock)
static inline void dstar_gmsk_demod_lock(dstar_gmsk_demod_t *d, bool locked)
{
	d->locked = locked;
}
// The tracked clock error in ppm (positive: the transmitter's bits come faster than nominal)
int32_t dstar_gmsk_demod_ppm(const dstar_gmsk_demod_t *d);

#endif
