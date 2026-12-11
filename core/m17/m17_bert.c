// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// BERT PRBS9 and its receiver (docs/spec/m17.md 3.7, 8.1). The generator is the same shift as the frame codec's; that
// one restarts each frame, this one keeps the register so a transmission is one sequence.
#include "m17_bert.h"

#if CONFIG_M17

#include <string.h>

static uint8_t bit_get(const uint8_t *p, uint16_t i)
{
	return (uint8_t)((p[i >> 3] >> (7 - (i & 7))) & 1);
}

static void bit_put(uint8_t *p, uint16_t i, uint8_t b)
{
	uint8_t m = (uint8_t)(0x80u >> (i & 7));

	if (b)
		p[i >> 3] |= m;
	else
		p[i >> 3] &= (uint8_t)~m;
}

static uint16_t step(uint16_t s)
{
	return (uint16_t)((s >> 1) | (((s >> 4) ^ s) & 1) << 8);
}

void m17_prbs9_init(m17_prbs9_t *g)
{
	g->reg = M17_PRBS9_SEED;
}

void m17_prbs9_bits(m17_prbs9_t *g, uint8_t *bits, uint16_t n)
{
	uint16_t s = g->reg ? g->reg : M17_PRBS9_SEED;

	memset(bits, 0, (size_t)(n + 7) / 8);
	for (uint16_t i = 0; i < n; i++) {
		bit_put(bits, i, (uint8_t)(s & 1));
		s = step(s);
	}
	g->reg = s;
}

void m17_bert_count_init(m17_bert_count_t *c)
{
	memset(c, 0, sizeof *c);
}

static uint8_t predict(const m17_bert_count_t *c)
{
	return (uint8_t)(((c->reg >> 4) ^ (c->reg >> 8)) & 1);
}

static void shift_in(m17_bert_count_t *c, uint8_t bit)
{
	c->reg = (uint16_t)(((c->reg << 1) | bit) & 0x1FF);
}

void m17_bert_count_bit(m17_bert_count_t *c, uint8_t bit)
{
	uint8_t want = predict(c);

	if (!c->synced) {
		c->run = (uint8_t)(bit == want ? c->run + 1 : 0);
		shift_in(c, bit);
		if (c->run >= M17_BERT_SYNC_RUN) {
			c->synced = 1;
			c->pos = 0;
			c->win_errs = 0;
			memset(c->win, 0, sizeof c->win);
		}
		return;
	}
	// Synced: the register follows the sequence, not the received bits, so an error does not move it.
	uint8_t err = (uint8_t)(bit != want);
	uint8_t m = (uint8_t)(0x80u >> (c->pos & 7));
	uint8_t *w = &c->win[c->pos >> 3];

	shift_in(c, want);
	c->bits++;
	if (*w & m)
		c->win_errs--;
	if (err) {
		*w |= m;
		c->win_errs++;
		c->errors++;
	} else {
		*w &= (uint8_t)~m;
	}
	c->pos = (uint8_t)((c->pos + 1) % M17_BERT_WINDOW);
	if (c->win_errs >= M17_BERT_RESYNC_ERRS) {
		c->synced = 0;
		c->run = 0;
	}
}

void m17_bert_count_frame(m17_bert_count_t *c, const uint8_t *bits)
{
	for (uint16_t i = 0; i < M17_BERT_BITS; i++)
		m17_bert_count_bit(c, bit_get(bits, i));
	c->frames++;
}

void m17_bert_count_lost(m17_bert_count_t *c)
{
	c->lost++;
	if (c->synced) {
		for (uint16_t i = 0; i < M17_BERT_BITS; i++)
			shift_in(c, predict(c));
	} else {
		c->run = 0;
	}
}

#endif
