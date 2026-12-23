// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// SCT3288 receive tap (docs/spec/modem-sct.md 8): the baseband's input samples read over the host link, for a board
// whose MCU has no ADC on the discriminator. The chip's receive ADC fills two 480-word halves at 24 kHz, one after
// the other; the tap reads every third sample just behind the chip's fill pointer, with one MEMORY_RW read field
// (0x3F) per word, and hands them on at 8 kHz.
//
// The task that owns the link drives it: sct_tap_request builds the next read packet (none while one is out), and
// each received packet goes to sct_tap_reply first. Any task reads the samples (one reader).
//
// Cost: 13 link bytes a sample, about 8,000 reads a second, most of the link while the tap runs. The replies to a
// request are queued together, so a board can take them in one bulk read (sct_tap_reply_bytes).
#ifndef SCT_TAP_H
#define SCT_TAP_H
#include <stdint.h>
#include <stdbool.h>
#include "sct_pkt.h"

#define SCT_TAP_RATE_HZ		8000u	// the chip's 24 kHz, every third sample
// Samples a request reads at most: the request, 3 bytes a read with the extra reads', fits a packet (SCT_PKT_MAX; a
// request with every extra read takes fewer samples), and its replies, 5 words each, the chip's 650-word reply ring
#define SCT_TAP_READS_MAX	80u

// The reads a request adds to its samples': the fill pointer's, and the task-half word's and the work mode's
#define SCT_TAP_EXTRA_MAX	3u
// The fill pointer moves every sample (24 kHz): one still this long is a chip that stopped sampling
#define SCT_TAP_STALL_US	100000u
// One read's reply on the link: the 9-byte packet and the pad byte after it
#define SCT_TAP_REPLY_BYTES	10u

typedef struct {
	int16_t *buf;			// the ring the reader takes samples from
	uint16_t len;
	volatile uint16_t head, tail;	// written by the link's task / the reader
	volatile uint32_t head_us;	// the time of the sample at head (seqlock with head_seq)
	volatile uint32_t head_seq;
	volatile bool on;
	// The link's task only
	bool have_ptr;			// fill_pos is known
	bool clocked;			// head_us runs on from the stream's first sample
	uint16_t fill_pos;		// the chip's fill position, 0-959 over both halves
	uint16_t next;			// the next position to read
	uint8_t asked;			// samples in the request out
	uint8_t got;			// replies in for it
	bool ptr;			// it reads the fill pointer after the samples
	bool checking;			// it reads the task-half word and the work mode last (sct_tap.c)
	bool for_restore;		// that check is for the restore at the stop
	bool out;			// a request is out
	bool stale;			// it went out before the last start: its replies are dropped
	bool acking;			// the request out is a write: its acknowledgment awaited
	bool checked;			// the task-half word read since the start or a lost write
	bool restore;			// stopped: the word to be checked and put back
	uint16_t fix;			// a task-half value the next request writes (0: none)
	uint16_t ptr_val, half_val;
	uint32_t check_us;
	uint32_t asked_us;
	uint32_t moved_us;		// when the fill pointer last moved
	int16_t val[SCT_TAP_READS_MAX];
	// Counters
	uint32_t samples, gaps, overruns, timeouts;
	uint32_t answers;		// requests answered in full
	uint32_t refusals;		// requests the chip refused (an ACK with an error code)
	uint32_t redirects;		// task-half words written
	uint32_t stalls;		// fill pointers outside the halves, or one still for SCT_TAP_STALL_US
} sct_tap_t;

// Start filling buf (len samples) from the next request; the ring is emptied
void sct_tap_start(sct_tap_t *t, int16_t *buf, uint16_t len);
void sct_tap_stop(sct_tap_t *t);
bool sct_tap_running(const sct_tap_t *t);
// A request is out and its replies not all in. Any other packet to the chip waits for them: a write clocks out the
// bytes the chip is sending meanwhile, and the replies are lost
bool sct_tap_waiting(const sct_tap_t *t);
// The link bytes still owed for the read request out (its replies not in yet), for a bulk read; 0 for none or a write
uint16_t sct_tap_reply_bytes(const sct_tap_t *t);
// The next read request in p (sct_pkt_end done): its length, 0 when none is due
uint16_t sct_tap_request(sct_tap_t *t, sct_pkt_t *p, uint32_t now_us);
// A packet from the chip: true when it was the tap's (a reply to its read), which the caller then drops
bool sct_tap_reply(sct_tap_t *t, const uint8_t *pkt, uint16_t len, uint32_t now_us);
// Up to max samples, oldest first
uint16_t sct_tap_read(sct_tap_t *t, int16_t *buf, uint16_t max);
// The time of the first sample the next sct_tap_read returns
uint32_t sct_tap_time_us(const sct_tap_t *t);
// Drop what is held
void sct_tap_flush(sct_tap_t *t);
#endif
