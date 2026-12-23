// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// SCT3288 symbol ring reader (sct_ring.h, docs/spec/modem-sct.md 8.2)
#include "sct_ring.h"
#include <string.h>

// The ring (16-bit word addresses in the chip's data memory): 108 words, 4 dibits each in bits 7-0, the first in bits
// 7-6 (bits 15-13 carry the chip's own marks); the write pointer holds the address of the word the chip fills next or
// is filling, so every word before it is whole
#define RING_FIRST	0x2BAEu
#define RING_PTR	0x2BA8u
// The demodulator words: the sync gate (nonzero opens the symbol strobe, which only a DMR sync opens otherwise), the
// timing loop held on, the gain ahead of the fixed slicer, the rate (0: the half-rate path, 2400 symbols/s) and the
// work mode (the PCM stream's 3 turns the timing loop off: 1 keeps it on, and the stream plays on)
#define W_MODE		0x1072u
#define W_SYNC		0x3DE7u
#define W_TED		0x3DD6u
#define W_GAIN		0x3DE8u
#define W_RATE		0x342Au
#define W_PHASE		0x258Bu
#define PHASE_CYCLE	40u
#define GAIN_X1		0x0800u
#define F_MEMORY_RW	0x3Fu
// Reads go as TYPE 0x30 like the receive tap's (sct_tap.c): the chip echoes it in each reply. Only one of the two has
// a request out at a time (sct_link.c)
#define TYPE_READ	0x30u
#define TYPE_WRITE	0x00u
#define REPLY_US	40000u	// a request unanswered this long is dropped
#define CHECK_US	100000u	// how often the demodulator words are read back
// A pointer estimate further than this from the running count is a late reply (it doesn't move the count); the count
// moves toward the estimate at most SLEW_US a request, for the two crystals' drift
#define JITTER_US	3000u
#define SLEW_US		8
#define ALIGN_TAUS	13u
#define ALIGN_HOLD_US	200000u
#define ALIGN_RADIUS	6u	// align_group: about 18 compares a symbol in place of 125
#define ALIGN_CALL_US	400000u	// no frame sync for this long: the next opening pattern is a call's
#define N		SCT_RING_WORDS
#define FIELDS_MAX	((SCT_PKT_MAX - 3u - SCT_HDR_BYTES) / 3u)
_Static_assert(SCT_RING_READS_MAX + 1u <= FIELDS_MAX && SCT_RING_EXTRA_MAX < FIELDS_MAX, "a request fits a packet");

static void queue(sct_ring_t *r, uint16_t a, uint16_t v)
{
	for (uint8_t i = 0; i < r->wq_n; i++) {
		if (r->wq[i].addr == a) {
			r->wq[i].val = v;
			return;
		}
	}
	if (r->wq_n < SCT_RING_WRITES_MAX) {
		r->wq[r->wq_n].addr = a;
		r->wq[r->wq_n].val = v;
		r->wq_n++;
	}
}

// The writes to come replaced. One may still be out: its answer then takes nothing off the new queue
static void drop_writes(sct_ring_t *r)
{
	r->wq_n = 0;
	r->wq_out = false;
}

// The write out is answered
static void write_done(sct_ring_t *r)
{
	if (r->wq_out) {
		r->wq_n--;
		memmove(&r->wq[0], &r->wq[1], (size_t)r->wq_n * sizeof(r->wq[0]));
		r->wq_out = false;
	}
}

// The free-run's words, the gate last: it opens once the rest is in place
static void arm(sct_ring_t *r)
{
	queue(r, W_MODE, 1u);
	queue(r, W_TED, 1u);
	queue(r, W_RATE, r->half_rate ? 0u : 1u);	// both ways: the chip keeps the last session's rate
	queue(r, W_GAIN, r->gain);
	queue(r, W_SYNC, 1u);
}

// The next opening pattern is a call's
static void align_reset(sct_ring_t *r)
{
	r->align_n = 0;
	r->shift = 0;
	r->align_held = r->align_cand = r->align_seen = false;
}

void sct_ring_start(sct_ring_t *r, uint8_t *buf, uint16_t len, uint16_t sym_rate, uint16_t gain)
{
	r->on = false;
	r->buf = buf;
	r->len = len;
	r->tail = r->head;
	r->gain = gain;
	r->half_rate = sym_rate <= 2400u;
	r->word_q16 = (uint32_t)(4000000ull * 65536u / (sym_rate != 0u ? sym_rate : 4800u));
	r->ring_us = (uint32_t)(((uint64_t)(N - 8u) * r->word_q16) >> 16);
	r->have_ptr = false;
	r->clocked = false;
	r->check_now = true;
	drop_writes(r);
	align_reset(r);
	arm(r);
	r->on = true;
}

// A raised-cosine pulse (roll-off 0.2) at -8..8 symbols, offset -0.6..0.6 of a symbol in tenths, Q12
static const int16_t align_tap[ALIGN_TAUS][17] = {
	{ -8, 1, 17, -51, 109, -205, 367, -703, 2039, 3081, -823, 414, -230, 125, -61, 22, -1 },
	{ -9, 0, 20, -59, 123, -228, 410, -798, 2583, 2583, -798, 410, -228, 123, -59, 20, 0 },
	{ -8, -1, 22, -61, 125, -230, 414, -823, 3081, 2039, -703, 367, -205, 109, -51, 17, 1 },
	{ -6, -2, 21, -56, 113, -207, 374, -761, 3504, 1479, -556, 294, -164, 87, -40, 12, 2 },
	{ -4, -3, 17, -44, 88, -160, 289, -605, 3826, 935, -376, 202, -112, 59, -26, 7, 2 },
	{ -2, -2, 10, -25, 49, -89, 162, -350, 4027, 434, -185, 100, -56, 29, -13, 3, 1 },
	{ 0, 0, 0, 0, 0, 0, 0, 0, 4096, 0, 0, 0, 0, 0, 0, 0, 0 },
	{ 1, 3, -13, 29, -56, 100, -185, 434, 4027, -350, 162, -89, 49, -25, 10, -2, -2 },
	{ 2, 7, -26, 59, -112, 202, -376, 935, 3826, -605, 289, -160, 88, -44, 17, -3, -4 },
	{ 2, 12, -40, 87, -164, 294, -556, 1479, 3504, -761, 374, -207, 113, -56, 21, -2, -6 },
	{ 1, 17, -51, 109, -205, 367, -703, 2039, 3081, -823, 414, -230, 125, -61, 22, -1, -8 },
	{ 0, 20, -59, 123, -228, 410, -798, 2583, 2583, -798, 410, -228, 123, -59, 20, 0, -9 },
	{ -1, 22, -61, 125, -230, 414, -823, 3081, 2039, -703, 367, -205, 109, -51, 17, 1, -8 },
};

static uint8_t slice(int32_t y)
{
	return y > 2 * 4096 ? 1u : y > 0 ? 0u : y > -2 * 4096 ? 2u : 3u;
}

// Symbols that differ
static inline uint8_t sym_errs(uint32_t x)
{
	x = (x | (x >> 1)) & 0x55555555u;
	x = (x & 0x33333333u) + ((x >> 2) & 0x33333333u);
	x = (x + (x >> 4)) & 0x0F0F0F0Fu;
	return (uint8_t)((x * 0x01010101u) >> 24);
}

static uint8_t pat_errs(uint64_t x)
{
	return (uint8_t)(sym_errs((uint32_t)x) + sym_errs((uint32_t)(x >> 32)));
}

// The patterns in groups: a first one, then those within ALIGN_RADIUS symbols of it. Symbols further than that and the
// errors allowed from the first match none of its group, so a symbol costs a compare a group, not one a pattern
static __attribute__((noinline)) void align_group(sct_ring_t *r)
{
	for (uint8_t first = 0, i; first < r->align_pats; first = i) {
		i = first + 1u;
		for (uint8_t k = i; k < r->align_pats; k++) {
			if (pat_errs(r->align_pat[k] ^ r->align_pat[first]) > ALIGN_RADIUS) {
				continue;
			}
			uint64_t v = r->align_pat[k];
			int16_t tsum = r->align_tsum[k];
			uint8_t tn = r->align_tn[k];

			r->align_pat[k] = r->align_pat[i];
			r->align_tsum[k] = r->align_tsum[i];
			r->align_tn[k] = r->align_tn[i];
			r->align_pat[i] = v;
			r->align_tsum[i] = tsum;
			r->align_tn[i] = tn;
			i++;
		}
		r->align_more[first] = (uint8_t)(i - first - 1u);
	}
}

__attribute__((noinline)) void sct_ring_align(sct_ring_t *r, const uint8_t *syms, uint8_t nsyms, uint8_t max_errs, uint8_t tail)
{
	static const int8_t level[4] = { 1, 3, -1, -3 };

	r->align_syms = 0;
	r->align_pats = 0;
	if (syms == NULL || nsyms == 0u || nsyms > 32u) {
		return;
	}
	for (uint8_t t = 0; t < ALIGN_TAUS; t++) {
		for (uint8_t o = 0; o < SCT_RING_ALIGN_PATS / ALIGN_TAUS; o++) {
			uint8_t i = 0;
			int32_t dc = ((int32_t)o - 6) * 1024;	// -1.5..1.5 levels
			uint64_t v = 0;

			for (int n = 0; n < nsyms; n++) {
				int32_t y = dc;

				for (int m = n - 8 < 0 ? 0 : n - 8; m < nsyms && m <= n + 8; m++) {
					y += level[(syms[m >> 2] >> (6 - 2 * (m & 3))) & 3] * align_tap[t][n - m + 8];
				}
				v = (v << 2) | slice(y);
			}
			// Many timings and offsets slice alike: one entry, with the sum and count of its timings
			while (i < r->align_pats && r->align_pat[i] != v) {
				i++;
			}
			if (i == r->align_pats) {
				r->align_pat[i] = v;
				r->align_tsum[i] = 0;
				r->align_tn[i] = 0;
				r->align_pats++;
			}
			r->align_tsum[i] = (int16_t)(r->align_tsum[i] + (int)t - 6);
			r->align_tn[i]++;
		}
	}
	r->align_syms = nsyms;
	r->align_max = max_errs;
	r->align_tail = tail < nsyms ? tail : nsyms;
	r->align_nom = 0;
	for (uint8_t n = 0; n < nsyms; n++) {
		r->align_nom = (r->align_nom << 2) | ((syms[n >> 2] >> (6 - 2 * (n & 3))) & 3u);
	}
	align_group(r);		// last, a tail call: no frame of this function's under its own
}

// Not inlined, as sct_ring_align: their frames would add to callers on the deepest stacks
static __attribute__((noinline)) void align_step(sct_ring_t *r, uint8_t d, uint32_t now_us)
{
	uint64_t mask = r->align_syms >= 32u ? ~0ull : (1ull << (2u * r->align_syms)) - 1u;
	uint8_t best = r->align_max;
	int tsum = 0, tn = 0;

	r->align_reg = ((r->align_reg << 2) | d) & mask;
	if (r->align_n < r->align_syms) {
		r->align_n++;
		return;
	}
	// In a call: the frame sync came lately. A part of the pattern counts only without an error, as noise matches it
	// otherwise
	bool whole = r->align_tail == r->align_syms;
	bool in_call = r->align_seen && now_us - r->seen_us < ALIGN_CALL_US;

	if (!whole && r->align_tail != 0u && ((r->align_reg ^ r->align_nom) & ((1ull << (2u * r->align_tail)) - 1u)) == 0u) {
		r->align_seen = true;
		r->seen_us = now_us;
	}
	if (r->shift != 0 || (!whole && !r->align_cand && in_call) ||
	    (!whole && r->align_held && now_us - r->align_us < ALIGN_HOLD_US)) {
		return;
	}
	for (uint8_t i = 0, end; i < r->align_pats; i = end) {
		end = i + 1u + r->align_more[i];
		uint8_t e = pat_errs(r->align_reg ^ r->align_pat[i]);

		if (e > ALIGN_RADIUS + r->align_max) {
			continue;
		}
		for (uint8_t k = i; k < end; k++) {
			e = pat_errs(r->align_reg ^ r->align_pat[k]);
			if (e < best) {
				best = e;
				tsum = tn = 0;
			}
			if (e == best) {
				tsum += r->align_tsum[k];
				tn += r->align_tn[k];
			}
		}
	}
	// The mean timing of the closest patterns, in tenths of a symbol
	int t = tn == 0 ? 0 : (2 * tsum + (tsum < 0 ? -tn : tn)) / (2 * tn);

	// Near half a symbol late, the pattern also matches a symbol early: the next symbol's match is compared first. The
	// wrong one of the two costs a symbol
	if (!r->align_cand) {
		r->align_cand = tn != 0;
		r->cand_in_call = in_call;
		r->cand_errs = best;
		r->cand_t = (int8_t)t;
		return;
	}
	r->align_cand = false;
	if (tn == 0 || best > r->cand_errs ||
	    (best == r->cand_errs && (t < 0 ? -t : t) >= (r->cand_t < 0 ? -r->cand_t : r->cand_t))) {
		t = r->cand_t;
	}
	r->align_held = true;
	r->align_us = now_us;
	if (whole) {
		r->align_seen = true;
		r->seen_us = now_us;
	}
	// Inside a call the chip's loop has the timing by now. A tenth is left to it too: a sample is two
	if (r->cand_in_call || (t > -2 && t < 2)) {
		return;
	}
	r->shift = (int8_t)((t * 5 + (t < 0 ? -5 : 5)) / 10);	// in samples, 5 a symbol
	if (r->shift != 0) {
		r->check_now = true;
	}
}

void sct_ring_stop(sct_ring_t *r)
{
	if (!r->on) {
		return;
	}
	r->on = false;
	drop_writes(r);
	queue(r, W_SYNC, 0u);
	queue(r, W_TED, 0u);
	queue(r, W_GAIN, GAIN_X1);
	queue(r, W_RATE, 1u);
}

bool sct_ring_running(const sct_ring_t *r)
{
	return r->on;
}

bool sct_ring_idle(const sct_ring_t *r)
{
	return !r->on && r->wq_n == 0 && !r->out;
}

bool sct_ring_waiting(const sct_ring_t *r)
{
	return r->out;
}

// The free-run's words a check reads back
static const uint16_t check_addr[6] = { W_SYNC, W_TED, W_GAIN, W_MODE, W_RATE, W_PHASE };

static uint8_t replies(const sct_ring_t *r)
{
	return (uint8_t)(r->asked + (r->ptr ? 1u : 0u) + (r->checking ? r->nchk : 0u));
}

uint16_t sct_ring_reply_bytes(const sct_ring_t *r)
{
	if (!r->out || r->acking) {
		return 0;
	}
	return (uint16_t)((replies(r) - r->got) * SCT_RING_REPLY_BYTES);
}

static void add_read(sct_pkt_t *p, uint16_t a)
{
	const uint8_t f[3] = { F_MEMORY_RW, (uint8_t)(a >> 8), (uint8_t)a };

	sct_pkt_add_raw(p, f, sizeof(f));
}

uint16_t sct_ring_request(sct_ring_t *r, sct_pkt_t *p, uint32_t now_us)
{
	if (r->out) {
		if (now_us - r->asked_us < REPLY_US) {
			return 0;
		}
		r->out = false;		// lost: start again from the write pointer (a lost write goes again)
		r->acking = false;
		r->wq_out = false;
		r->have_ptr = false;
		r->timeouts++;
	}
	if (r->wq_n != 0) {
		const sct_ring_write_t *w = &r->wq[0];
		const uint8_t f[5] = { F_MEMORY_RW, (uint8_t)(w->addr >> 8), (uint8_t)w->addr, (uint8_t)(w->val >> 8),
				       (uint8_t)w->val };

		sct_pkt_begin(p, TYPE_WRITE);
		sct_pkt_add_raw(p, f, sizeof(f));
		uint16_t len = sct_pkt_end(p, false);

		if (len != 0) {
			r->acking = true;
			r->wq_out = true;
			r->out = true;
			r->asked_us = now_us;
		}
		return len;
	}
	if (!r->on) {
		return 0;
	}
	bool check = r->check_now || now_us - r->check_us >= CHECK_US;
	uint8_t k = 0, nchk = r->shift != 0 ? 6u : 5u;

	sct_pkt_begin(p, TYPE_READ);
	if (r->have_ptr) {
		uint16_t avail = (uint16_t)((r->wp + N - r->next) % N);
		uint16_t room = (uint16_t)(FIELDS_MAX - 1u - (check ? nchk : 0u));

		if (room > SCT_RING_READS_MAX) {
			room = SCT_RING_READS_MAX;
		}
		k = (uint8_t)(avail > room ? room : avail);
		for (uint8_t i = 0; i < k; i++) {
			add_read(p, (uint16_t)(RING_FIRST + (r->next + i) % N));
		}
	}
	add_read(p, RING_PTR);
	if (check) {
		for (uint8_t i = 0; i < nchk; i++) {
			add_read(p, check_addr[i]);
		}
	}
	uint16_t len = sct_pkt_end(p, false);

	if (len == 0) {
		return 0;
	}
	if (check) {
		r->check_us = now_us;
		r->check_now = false;
	}
	r->asked = k;
	r->ptr = true;
	r->checking = check;
	r->nchk = nchk;
	r->got = 0;
	r->acking = false;
	r->out = true;
	r->asked_us = now_us;
	return len;
}

// The words of a request whose replies are all in: into the dibit ring, timed back from the write pointer read last
static void commit(sct_ring_t *r, uint32_t now_us)
{
	uint16_t a = r->ptr_val, wp;

	if (!r->on) {
		return;
	}
	if (a < RING_FIRST || a >= RING_FIRST + N) {
		r->have_ptr = false;
		r->stalls++;
		return;
	}
	wp = (uint16_t)(a - RING_FIRST);
	if (!r->have_ptr || wp != r->wp) {
		r->moved_us = now_us;
	} else if (now_us - r->moved_us >= SCT_RING_STALL_US) {
		// The demodulator stopped filling the ring (a mode change or a carrier loss in the chip clears the gate)
		r->moved_us = now_us;
		r->stalls++;
		r->rearms++;
		arm(r);
	}
	if (!r->have_ptr || now_us - r->ptr_us > r->ring_us) {
		// The first pointer, or the chip went round the ring since the last: start at the newest words
		if (r->have_ptr) {
			r->gaps++;
		}
		r->next = wp;
		r->wp = wp;
		r->have_ptr = true;
		r->clocked = false;
		r->ptr_us = now_us;
		return;
	}
	if (r->asked != 0) {
		uint16_t behind = (uint16_t)((wp + N - r->next) % N);
		uint32_t first_us = now_us - (uint32_t)(((uint64_t)behind * r->word_q16) >> 16) + (r->word_q16 >> 19);
		uint16_t h = r->head, room = (uint16_t)(r->len - 1u - (uint16_t)((h + r->len - r->tail) % r->len));

		r->head_seq++;
		if (room < (uint16_t)(r->asked * 4u)) {
			r->overruns++;	// the reader is behind: these go, and it sees the gap in the times
			r->clocked = false;
		} else {
			int32_t err = (int32_t)(first_us - r->head_us);

			if (!r->clocked) {
				r->head_us = first_us;
				r->frac_q16 = 0;
				r->clocked = true;
			} else if (err >= -(int32_t)JITTER_US && err <= (int32_t)JITTER_US) {
				r->head_us += (uint32_t)(err > SLEW_US ? SLEW_US : err < -SLEW_US ? -SLEW_US : err);
			}
			for (uint8_t i = 0; i < r->asked; i++) {
				uint8_t w = (uint8_t)r->val[i];

				for (int s = 6; s >= 0; s -= 2) {
					r->buf[h] = (uint8_t)((w >> s) & 3u);
					h = (uint16_t)((h + 1u) % r->len);
					if (r->align_syms != 0u) {
						align_step(r, (uint8_t)((w >> s) & 3u), now_us);
					}
				}
			}
			uint64_t t = (uint64_t)r->asked * r->word_q16 + r->frac_q16;

			r->head_us += (uint32_t)(t >> 16);
			r->frac_q16 = (uint32_t)(t & 0xFFFFu);
			r->head = h;
			r->words += r->asked;
		}
		r->head_seq++;
		r->next = (uint16_t)((r->next + r->asked) % N);
	}
	r->wp = wp;
	r->ptr_us = now_us;
}

bool sct_ring_reply(sct_ring_t *r, const uint8_t *pkt, uint16_t len, uint32_t now_us)
{
	if (!r->out) {
		return false;
	}
	// 84 A9 61 00 02 TYPE 17 code: a refusal of the request out. A refused write is dropped: sent again it would be
	// refused again
	if (len >= 8u && pkt[4] == 2u && pkt[6] == SCT_F_ACK && pkt[7] != 0u) {
		write_done(r);
		r->out = false;
		r->acking = false;
		r->have_ptr = false;
		r->refusals++;
		return true;
	}
	if (r->acking) {
		// 84 A9 61 00 02 TYPE 3F status: the write's acknowledgment
		if (len < 8u || pkt[4] != 2u || (pkt[5] & SCT_TYPE_READ) != 0 || pkt[6] != F_MEMORY_RW) {
			return false;
		}
		write_done(r);
		r->acking = false;
		r->out = false;
		r->answers++;
		return true;
	}
	// 84 A9 61 00 03 TYPE 3F hi lo: one reply per read field, in the request's order
	if (len < 9u || pkt[4] != 3u || pkt[5] != TYPE_READ || pkt[6] != F_MEMORY_RW) {
		return false;
	}
	uint16_t v = (uint16_t)(pkt[7] << 8 | pkt[8]);
	uint8_t i = r->got++;

	if (i < r->asked) {
		r->val[i] = v;
	} else if (i == r->asked) {
		r->ptr_val = v;
	} else if (i <= r->asked + r->nchk) {
		r->chk[i - r->asked - 1u] = v;
		// The chip cleared a word (a mode change resets the demodulator) or set its own gain (a DMR sync it thought
		// it saw): set them again
		if (i == r->asked + r->nchk && r->nchk == 6u && r->shift != 0) {
			queue(r, W_PHASE, (uint16_t)(((int32_t)v + r->shift + (int32_t)PHASE_CYCLE) % (int32_t)PHASE_CYCLE));
			r->shift = 0;
			r->aligns++;
		}
		if (i == r->asked + r->nchk && r->on &&
		    (r->chk[0] == 0u || r->chk[1] == 0u || r->chk[2] != r->gain || r->chk[3] != 1u ||
		     r->chk[4] != (r->half_rate ? 0u : 1u))) {
			r->rearms++;
			arm(r);
		}
	}
	if (r->got < replies(r)) {
		return true;
	}
	r->out = false;
	r->answers++;
	commit(r, now_us);
	return true;
}

uint16_t sct_ring_read(sct_ring_t *r, uint8_t *buf, uint16_t max)
{
	uint16_t n = 0, tail = r->tail, head = r->head;

	while (n < max && tail != head) {
		buf[n++] = r->buf[tail];
		tail = (uint16_t)((tail + 1u) % r->len);
	}
	r->tail = tail;
	return n;
}

uint32_t sct_ring_time_us(const sct_ring_t *r)
{
	uint32_t seq, us;
	uint16_t held;

	do {
		seq = r->head_seq;
		us = r->head_us;
		held = (uint16_t)((r->head + r->len - r->tail) % r->len);
	} while ((seq & 1u) != 0 || seq != r->head_seq);
	return us - (uint32_t)(((uint64_t)held * r->word_q16) >> 18);
}

void sct_ring_flush(sct_ring_t *r)
{
	r->tail = r->head;
	align_reset(r);		// another channel, another transmitter's timing
}
