// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// BERT's PRBS9 and the running error count (docs/spec/m17.md 8.1). The frame codec stays in m17_frame.c.
#ifndef RFOUNDRY_M17_BERT_H
#define RFOUNDRY_M17_BERT_H

#include <stdint.h>

#include "config.h"

#if CONFIG_M17

#include "m17.h"

// Register M17_PRBS9_SEED (0x110: spec G.1's phase), low bit out, feedback (r ^ (r >> 4)) & 1 into bit 8. Every output bit then obeys
// b[n] = b[n-5] XOR b[n-9]. The receiver locks from the bits it got, so the fill only has to be this one.
typedef struct {
	uint16_t reg;
} m17_prbs9_t;

void m17_prbs9_init(m17_prbs9_t *g);
void m17_prbs9_bits(m17_prbs9_t *g, uint8_t *bits, uint16_t n);

// The receiver of M17 G.2 (docs/spec/m17.md 8.1). One shift register of the last nine bits and one run of correct
// predictions: unsynced, it takes the received bits in and syncs when M17_BERT_SYNC_RUN predictions (b[n-5] ^ b[n-9])
// in a row came true; synced, it steps on its own prediction and counts every received bit that differs. A sliding
// window of the last 128 compared bits holds the errors; when it reaches M17_BERT_RESYNC_ERRS the receiver starts
// anew, and what arrives while it syncs is not counted. A frame is 197 bits, one stream: the sequence runs on
// across frames.
// lost is a frame placed by counting: no bits, the sequence is advanced past it.
#define M17_BERT_SYNC_RUN	18
#define M17_BERT_WINDOW		128
#define M17_BERT_RESYNC_ERRS	25

typedef struct {
	uint32_t bits;		// compared while synced
	uint32_t errors;	// differing bits, the one that triggers a resync included
	uint32_t frames;
	uint32_t lost;
	uint16_t reg;		// the last nine bits, newest in bit 0
	uint8_t run;		// consecutive true predictions while unsynced
	uint8_t synced;
	uint8_t pos;		// next slot of the window
	uint8_t win_errs;	// errors now in the window
	uint8_t win[M17_BERT_WINDOW / 8];
} m17_bert_count_t;

void m17_bert_count_init(m17_bert_count_t *c);
void m17_bert_count_bit(m17_bert_count_t *c, uint8_t bit);
void m17_bert_count_frame(m17_bert_count_t *c, const uint8_t *bits);
void m17_bert_count_lost(m17_bert_count_t *c);

#endif
#endif
