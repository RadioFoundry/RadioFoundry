// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// SCT3288 symbol ring reader (docs/spec/modem-sct.md 8.2): the chip's own 4-level demodulator, run without a DMR sync,
// for P25 and NXDN. The chip's DMR receiver (sct_dmr_raw_rx) slices every symbol into a 108-word ring in its data
// memory once a few demodulator words are set: the sync gate open, the timing loop held on, the gain the profile's
// deviation needs, and for 2400 symbols/s the half-rate path. The reader reads the words behind the chip's write
// pointer over the host link, one MEMORY_RW read field each, and hands on dibits in air order with their time.
//
// The task that owns the link drives it, as for the receive tap (sct_tap.h): sct_ring_request builds the next packet
// (none while one is out), and each received packet goes to sct_ring_reply first. Any task reads the dibits (one
// reader).
//
// Cost: 13 link bytes a word of 4 symbols, about 1,200 reads a second at 4800 symbols/s.
#ifndef SCT_RING_H
#define SCT_RING_H
#include <stdint.h>
#include <stdbool.h>
#include "sct_pkt.h"

#define SCT_RING_WORDS		108u	// the chip's ring: 90 ms at 4800 symbols/s
#define SCT_RING_READS_MAX	76u	// words a request reads at most (the request and its replies fit as sct_tap's)
#define SCT_RING_EXTRA_MAX	7u	// the write pointer's read, and the demodulator words a check reads (up to 6)
#define SCT_RING_REPLY_BYTES	10u	// one read's reply: the 9-byte packet and its pad
#define SCT_RING_STALL_US	100000u	// a write pointer still this long: the demodulator stopped (re-armed)
#define SCT_RING_WRITES_MAX	6u
#define SCT_RING_ALIGN_PATS	169u	// sct_ring_align's patterns: 13 timings x 13 offsets

typedef struct {
	uint16_t addr, val;
} sct_ring_write_t;

typedef struct {
	uint8_t *buf;			// dibits, one a byte, for the reader
	uint16_t len;
	volatile uint16_t head, tail;	// written by the link's task / the reader
	volatile uint32_t head_us;	// the time of the dibit at head (seqlock with head_seq)
	volatile uint32_t head_seq;
	volatile bool on;
	// The link's task only
	uint16_t gain;			// the demodulator gain the profile needs (Q16.11 x 16: 0x0800 = x1)
	bool half_rate;			// 2400 symbols/s
	uint32_t word_q16;		// microseconds a word, x 65536
	uint32_t frac_q16;		// head_us's fraction
	bool have_ptr, clocked;
	uint16_t wp;			// the chip's write position, 0-107
	uint16_t next;			// the next position to read
	uint8_t asked, got;
	bool ptr, checking, out, acking, check_now;
	sct_ring_write_t wq[SCT_RING_WRITES_MAX];	// writes the next requests send, in order
	uint8_t wq_n;
	bool wq_out;			// wq[0] is the write out (false once a start or a stop replaced the queue)
	uint16_t ptr_val, chk[6];
	uint8_t nchk;			// the demodulator words the request out reads back
	// sct_ring_align's
	uint64_t align_pat[SCT_RING_ALIGN_PATS];
	uint64_t align_reg;
	int16_t align_tsum[SCT_RING_ALIGN_PATS];	// the sum of the timings a pattern stands for, and their count
	uint8_t align_tn[SCT_RING_ALIGN_PATS];
	uint8_t align_more[SCT_RING_ALIGN_PATS];	// a group's first pattern: how many follow it
	uint8_t align_pats;		// different patterns
	uint8_t align_syms, align_max, align_n;
	uint8_t align_tail;		// its last symbols that are the frame sync
	uint64_t align_nom;		// the pattern as sent
	int8_t shift;
	bool align_held, align_cand;	// align_cand: a match, the next symbol's still to compare
	bool align_seen, cand_in_call;
	uint32_t seen_us;		// the last frame sync
	uint8_t cand_errs;
	int8_t cand_t;
	uint32_t align_us;
	uint32_t asked_us, check_us, moved_us;
	uint32_t ptr_us;			// when the last write pointer came in
	uint32_t ring_us;		// the time the chip takes to fill the ring, less a margin
	uint16_t val[SCT_RING_READS_MAX];
	// Counters
	uint32_t words, gaps, overruns, timeouts, answers, refusals, rearms, stalls, aligns;
} sct_ring_t;

// Start: the set-up writes go out first, then the reads. buf (len dibits) is emptied. sym_rate 4800 or 2400
void sct_ring_start(sct_ring_t *r, uint8_t *buf, uint16_t len, uint16_t sym_rate, uint16_t gain);
// Before sct_ring_start: a transmission's opening pattern (packed dibits, the first in bits 7-6; up to 32 symbols),
// which sets the symbol timing where the ring sees it with up to max_errs symbols wrong. tail: how many of its
// last symbols are the frame sync that comes inside a call too, where the pattern sets nothing. nsyms 0: none
void sct_ring_align(sct_ring_t *r, const uint8_t *syms, uint8_t nsyms, uint8_t max_errs, uint8_t tail);
// Stop: the demodulator words are put back by the next requests (the chip's receiver may already be off)
void sct_ring_stop(sct_ring_t *r);
bool sct_ring_running(const sct_ring_t *r);
// Nothing left to send: stopped and every restore write acknowledged
bool sct_ring_idle(const sct_ring_t *r);
// Set-up or restore writes still to send
static inline bool sct_ring_writes_pending(const sct_ring_t *r)
{
	return r->wq_n != 0u;
}
// A request is out and its replies not all in: any other packet to the chip waits for them (sct_tap.h)
bool sct_ring_waiting(const sct_ring_t *r);
// The link bytes still owed for the read request out, for a bulk read; 0 for none or a write
uint16_t sct_ring_reply_bytes(const sct_ring_t *r);
// The next request in p (sct_pkt_end done): its length, 0 when none is due
uint16_t sct_ring_request(sct_ring_t *r, sct_pkt_t *p, uint32_t now_us);
// A packet from the chip: true when it was the ring's, which the caller then drops
bool sct_ring_reply(sct_ring_t *r, const uint8_t *pkt, uint16_t len, uint32_t now_us);
// Up to max dibits, oldest first
uint16_t sct_ring_read(sct_ring_t *r, uint8_t *buf, uint16_t max);
// The time of the first dibit the next sct_ring_read returns (the center of its symbol)
uint32_t sct_ring_time_us(const sct_ring_t *r);
// Drop what is held, for another channel: the next call sets the timing. Under the link's lock
void sct_ring_flush(sct_ring_t *r);
#endif
