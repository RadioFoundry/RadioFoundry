// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// SCT3288 receive tap (sct_tap.h, docs/spec/modem-sct.md 8)
#include "sct_tap.h"
#include <string.h>

// The receive ADC's two halves in the chip's data memory (16-bit word addresses), 480 samples each, and the word
// holding the address of the next 32-sample block the chip fills
#define HALF_A		0x0350u
#define HALF_B		0x0710u
#define HALF_N		480u
#define FILL_PTR	0x10E4u
#define POS_N		(2u * HALF_N)
#define DECIM		3u
#define SAMPLE_US	125u	// one sample at 8 kHz
#define CHIP_US_X3	125u	// three samples at 24 kHz
#define F_MEMORY_RW	0x3Fu
// The tap's reads go as TYPE 0x30 (a read, bit 5), which the chip echoes in each reply: a field query's (TYPE 0x20)
// replies stay the query's
#define TYPE_TAP	0x30u
// The chip's 20 ms audio task clears the half the task-half word points at. In idle work mode (WORK_MODE 0: FM, and
// the digital modes the chip doesn't demodulate) nothing moves that word, so the task clears half A every frame just
// after the receive ADC leaves it. The tap points the word at the microphone ADC's half (receive doesn't use the
// microphone), so both receive halves keep their samples, and puts it back at the stop. In the other work modes the
// chip sets the word itself each frame, and a write there would cost a frame: the tap writes the word only when a
// read shows work mode 0 and the word not yet as wanted. It reads both at the start and every CHECK_US (a chip
// restart, a mode change), and before the restore
#define TASK_HALF	0x1071u
#define WORK_MODE_W	0x1072u
#define TASK_HALF_MIC	0x0170u
#define TASK_HALF_A	HALF_A
// Often: a vocoder play (its loop-back work mode moves the word) leaves the chip idle with the word on a receive half,
// which the chip then clears every frame until the next check. Two reads every few requests
#define CHECK_US	50000u
#define TYPE_WRITE	0x00u
// A request unanswered this long is dropped (a reply lost on the link): the next starts afresh
#define REPLY_US	40000u
// The pointer moves a 32-sample block at a time (1.3 ms), and a reply's time is when the link's task took the packet,
// late by whatever that task did meanwhile. The reads follow on position by position, so the stream is whole unless
// the tap fell a half behind (a resync): an estimate further than this from the running count is a late reply and
// doesn't move the count
#define JITTER_US	3000u
// The most the running count moves toward the estimate a request: a tenth of a sample
#define SLEW_US		8

uint32_t diag_gap_resync, diag_gap_jit; int32_t diag_err_max; uint32_t diag_bh_max, diag_bh_sum, diag_bh_n, diag_k_sum, diag_zero_pos[8]; int16_t diag_cap[16384]; volatile uint16_t diag_cap_n = 16384;	// DIAG: write 0 to diag_cap_n to capture

void sct_tap_start(sct_tap_t *t, int16_t *buf, uint16_t len)
{
	t->on = false;
	t->buf = buf;
	t->len = len;
	t->tail = t->head;
	t->have_ptr = false;
	t->clocked = false;
	t->out = false;
	t->checked = false;
	t->fix = 0;
	t->restore = false;
	t->on = true;
}

void sct_tap_stop(sct_tap_t *t)
{
	t->on = false;
	t->fix = 0;
	t->restore = true;	// the next sct_tap_request checks the task-half word, to put it back
}

bool sct_tap_running(const sct_tap_t *t)
{
	return t->on;
}

bool sct_tap_waiting(const sct_tap_t *t)
{
	return t->out;
}

// The read fields a request has room for (sct_pkt keeps 3 bytes spare). The samples get what the extra reads leave,
// up to SCT_TAP_READS_MAX
#define FIELDS_MAX	((SCT_PKT_MAX - 3u - SCT_HDR_BYTES) / 3u)
_Static_assert(SCT_TAP_READS_MAX + 1u <= FIELDS_MAX && SCT_TAP_EXTRA_MAX < FIELDS_MAX, "a tap request fits a packet");

// The replies a request gets: its samples', then the fill pointer's when it reads one, then the task-half word's and
// the work mode's when it checks them
static uint8_t replies(const sct_tap_t *t)
{
	return (uint8_t)(t->asked + (t->ptr ? 1u : 0u) + (t->checking ? 2u : 0u));
}

uint16_t sct_tap_reply_bytes(const sct_tap_t *t)
{
	if (!t->out || t->acking) {
		return 0;
	}
	return (uint16_t)((replies(t) - t->got) * SCT_TAP_REPLY_BYTES);
}

static uint16_t addr_of(uint16_t pos)
{
	return (uint16_t)(pos < HALF_N ? HALF_A + pos : HALF_B + (pos - HALF_N));
}

// The fill pointer as a position; false for a value outside both halves
static bool pos_of(uint16_t a, uint16_t *pos)
{
	if (a >= HALF_A && a <= HALF_A + HALF_N) {
		*pos = (uint16_t)(a - HALF_A);
	} else if (a >= HALF_B && a <= HALF_B + HALF_N) {
		*pos = (uint16_t)(HALF_N + (a - HALF_B));
	} else {
		return false;
	}
	if (*pos == POS_N) {
		*pos = 0;
	}
	return true;
}

static void add_read(sct_pkt_t *p, uint16_t a)
{
	const uint8_t f[3] = { F_MEMORY_RW, (uint8_t)(a >> 8), (uint8_t)a };

	sct_pkt_add_raw(p, f, sizeof(f));
}

// A data memory word written, its acknowledgment awaited like a read's reply
static uint16_t write_word(sct_tap_t *t, sct_pkt_t *p, uint16_t a, uint16_t v, uint32_t now_us)
{
	const uint8_t f[5] = { F_MEMORY_RW, (uint8_t)(a >> 8), (uint8_t)a, (uint8_t)(v >> 8), (uint8_t)v };

	sct_pkt_begin(p, TYPE_WRITE);
	sct_pkt_add_raw(p, f, sizeof(f));
	uint16_t len = sct_pkt_end(p, false);
	if (len != 0) {
		t->acking = true;
		t->out = true;
		t->asked_us = now_us;
	}
	return len;
}

uint16_t sct_tap_request(sct_tap_t *t, sct_pkt_t *p, uint32_t now_us)
{
	if (t->out) {
		if (now_us - t->asked_us < REPLY_US) {
			return 0;
		}
		t->out = false;		// lost: start again from the fill pointer
		t->have_ptr = false;
		if (t->acking) {
			t->acking = false;
			t->checked = false;	// the write may not have landed: read again first
		}
		t->timeouts++;
	}
	if (t->fix != 0) {
		uint16_t v = t->fix;

		t->fix = 0;
		return write_word(t, p, TASK_HALF, v, now_us);
	}
	if (!t->on && !t->restore) {
		return 0;
	}
	bool check = !t->on || !t->checked || now_us - t->check_us >= CHECK_US;
	uint8_t k = 0;

	sct_pkt_begin(p, TYPE_TAP);
	if (t->on && t->have_ptr) {
		uint16_t avail = (uint16_t)((t->fill_pos + POS_N - t->next) % POS_N);

		if (avail > HALF_N) {
			// More than a half behind: the chip has written over what wasn't read. Go on from the fill pointer
			t->next = (uint16_t)(t->fill_pos - t->fill_pos % DECIM);
			t->gaps++; diag_gap_resync++;	// DIAG
			t->clocked = false;
			avail = (uint16_t)(t->fill_pos - t->next);
		}
		uint16_t n = (uint16_t)((avail + DECIM - 1u) / DECIM), room = (uint16_t)(FIELDS_MAX - 1u - (check ? 2u : 0u));

		if (room > SCT_TAP_READS_MAX) {
			room = SCT_TAP_READS_MAX;
		}
		k = (uint8_t)(n > room ? room : n);
		for (uint8_t i = 0; i < k; i++) {
			add_read(p, addr_of((uint16_t)((t->next + i * DECIM) % POS_N)));
		}
	}
	if (t->on) {
		add_read(p, FILL_PTR);
	}
	if (check) {
		add_read(p, TASK_HALF);
		add_read(p, WORK_MODE_W);
	}
	uint16_t len = sct_pkt_end(p, false);
	if (len == 0) {
		return 0;
	}
	if (check) {
		t->check_us = now_us;
	}
	t->asked = k;
	t->ptr = t->on;
	t->checking = check;
	t->for_restore = !t->on;
	t->got = 0;
	t->acking = false;
	t->out = true;
	t->asked_us = now_us;
	return len;
}

// The samples of a request whose replies are all in: into the ring, timed back from the fill pointer read last
static void commit(sct_tap_t *t, uint16_t ptr, uint32_t now_us)
{
	uint16_t fill;

	if (!pos_of(ptr, &fill)) {
		t->have_ptr = false;
		t->stalls++;	// an answer, but not the sampler's: counts against the chip's health
		return;
	}
	if (!t->have_ptr || fill != t->fill_pos) {
		t->moved_us = now_us;
	} else if (now_us - t->moved_us >= SCT_TAP_STALL_US) {
		t->moved_us = now_us;
		t->stalls++;
	}
	if (!t->have_ptr) {
		// The first pointer: start at the newest whole samples, a new stream
		t->next = (uint16_t)(fill - fill % DECIM);
		t->clocked = false;
		t->fill_pos = fill;
		t->have_ptr = true;
		return;
	}
	if (t->asked != 0) {
		// The time of the first sample read: the pointer's, less the samples between them
		uint16_t behind = (uint16_t)((fill + POS_N - t->next) % POS_N);
		diag_bh_n++; diag_bh_sum += behind; diag_k_sum += t->asked; if (behind > diag_bh_max) diag_bh_max = behind;	// DIAG
		for (uint8_t i = 0; i < t->asked; i++) if (t->val[i] == 0) { uint16_t zp = (uint16_t)((t->next + i * DECIM) % POS_N); diag_zero_pos[(zp / 120u) % 8u]++; }	// DIAG
		uint32_t first_us = now_us - (uint32_t)behind * CHIP_US_X3 / DECIM;
		uint16_t h = t->head, room = (uint16_t)(t->len - 1u - (uint16_t)((h + t->len - t->tail) % t->len));

		t->head_seq++;
		if (room < t->asked) {
			t->overruns++;	// the reader is behind: these go, and the reader sees the gap in the times
		} else {
			int32_t err = (int32_t)(first_us - t->head_us);

			if (!t->clocked) {
				t->head_us = first_us;
				t->clocked = true;
			} else if (err > (int32_t)JITTER_US || err < -(int32_t)JITTER_US) {
				diag_gap_jit++; if (err > diag_err_max) diag_err_max = err; if (-err > diag_err_max) diag_err_max = -err;	// DIAG
			} else {
				// The same stream: the running count holds (a reader takes a jump of half a sample as lost
				// samples), pulled toward the estimate a little a request for the two crystals' drift
				t->head_us += (uint32_t)(err > SLEW_US ? SLEW_US : err < -SLEW_US ? -SLEW_US : err);
			}
			for (uint8_t i = 0; i < t->asked; i++) {
				t->buf[h] = t->val[i];
				h = (uint16_t)((h + 1u) % t->len);
			}
			t->head_us += (uint32_t)t->asked * SAMPLE_US;
			t->head = h;
			t->samples += t->asked;
		}
		t->head_seq++;
		t->next = (uint16_t)((t->next + t->asked * DECIM) % POS_N);
	}
	t->fill_pos = fill;
}

// The task-half word and the work mode read: the word set as wanted, in work mode 0 only (the next request writes it)
static void check_done(sct_tap_t *t, uint16_t mode)
{
	uint16_t want = t->for_restore ? TASK_HALF_A : TASK_HALF_MIC;

	t->checked = true;
	if (t->for_restore) {
		t->restore = false;
		// Restored only from the tap's own value: anything else is the chip's
		t->fix = mode == 0 && t->half_val == TASK_HALF_MIC ? want : 0;
		return;
	}
	t->fix = mode == 0 && t->half_val != want ? want : 0;
	t->redirects += t->fix != 0 ? 1u : 0u;
}

bool sct_tap_reply(sct_tap_t *t, const uint8_t *pkt, uint16_t len, uint32_t now_us)
{
	// 84 A9 61 00 02 TYPE 17 code: a refusal. While a request is out nothing else waits for an answer (the board
	// holds its other packets), so it is the request's: dropped, and counted, so a chip that refuses every read is
	// seen as one that doesn't answer (the board restarts it)
	if (t->out && len >= 8u && pkt[4] == 2u && pkt[6] == SCT_F_ACK && pkt[7] != 0u) {
		t->out = false;
		t->acking = false;
		t->have_ptr = false;
		t->checked = false;
		t->refusals++;
		return true;
	}
	if (t->out && t->acking) {
		// 84 A9 61 00 02 TYPE 3F status: the write's acknowledgment
		if (len < 8u || pkt[4] != 2u || (pkt[5] & SCT_TYPE_READ) != 0 || pkt[6] != F_MEMORY_RW) {
			return false;
		}
		t->acking = false;
		t->out = false;
		t->answers++;
		return true;
	}
	// 84 A9 61 00 03 TYPE 3F hi lo: one reply per read field, in the request's order
	if (len < 9u || pkt[4] != 3u || pkt[5] != TYPE_TAP || pkt[6] != F_MEMORY_RW) {
		return false;
	}
	if (!t->out) {
		return false;	// a late one to a dropped request
	}
	uint16_t v = (uint16_t)(pkt[7] << 8 | pkt[8]), i = t->got++;

	if (i < t->asked) {
		t->val[i] = (int16_t)v;
	} else if (t->ptr && i == t->asked) {
		t->ptr_val = v;
	} else if (t->checking && i + 2u == replies(t)) {
		t->half_val = v;
	} else if (t->checking && i + 1u == replies(t)) {
		check_done(t, v);
	}
	if (t->got < replies(t)) {
		return true;
	}
	t->out = false;
	t->answers++;
	if (t->on && t->ptr) {
		commit(t, t->ptr_val, now_us);
	}
	return true;
}

uint16_t sct_tap_read(sct_tap_t *t, int16_t *buf, uint16_t max)
{
	uint16_t n = 0, tail = t->tail, head = t->head;

	while (n < max && tail != head) {
		buf[n++] = t->buf[tail];
		tail = (uint16_t)((tail + 1u) % t->len);
	}
	t->tail = tail;
	return n;
}

uint32_t sct_tap_time_us(const sct_tap_t *t)
{
	uint32_t seq, us;
	uint16_t held;

	do {
		seq = t->head_seq;
		us = t->head_us;
		held = (uint16_t)((t->head + t->len - t->tail) % t->len);
	} while ((seq & 1u) != 0 || seq != t->head_seq);
	return us - (uint32_t)held * SAMPLE_US;
}

void sct_tap_flush(sct_tap_t *t)
{
	t->tail = t->head;
}
