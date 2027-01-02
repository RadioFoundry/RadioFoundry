// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DMR receive chain end to end on the host: a model of the HR_C6000's receive reports (the bench call of
// 2026-10-10: 8 voice LC headers, 16 superframes, 3 terminators, CC 2, MS sync, direct mode) drives the real slot engine
// (drivers/modem/hrc_common/hrc6000_dmr.c) through its interrupt entry points; a board-like task drains the engine's
// events into the real call stack (core/dmr/call/dmr_call.c) at its own pace (several bursts per batch when it runs
// late), and the stack's poll runs on yet another cadence. The voice sink checks that every burst on air comes out
// once, in order, with nothing concealed.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "modem/hrc_common/hrc6000_dmr.h"
#include "modem/hrc6000/hrc6000.h"
#include "dmr/fec/dmrCach.h"
#include "dmr/call/dmr_call.h"
#include "dmr/call/dmr_lc.h"
#include "dmr/fec/dmrFec.h"

static int failures;

// The stack's RX trace lines (dlog, built with DMR_RX_TRACE=1)
static char trace[16384];
static size_t trace_len;

void dlog(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(trace + trace_len, sizeof(trace) - trace_len, fmt, ap);
	va_end(ap);
	if (n > 0 && trace_len + (size_t)n + 1 < sizeof(trace)) {
		trace_len += (size_t)n;
		trace[trace_len++] = '\n';
		trace[trace_len] = '\0';
	}
}

// Trace entries (words after "crx @slot"), and how many have the given 'what' character (third character)
static int trace_entries(char what)
{
	int n = 0;
	const char *p = trace;
	while ((p = strstr(p, "crx @")) != NULL) {
		const char *eol = strchr(p, '\n');
		const char *q = strchr(p + 5, ' ');
		while (q != NULL && q < eol) {
			q++;
			if (what == 0 || q[2] == what) {
				n++;
			}
			q = strchr(q, ' ');
		}
		p = eol;
	}
	return n;
}

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// --- Fake chip buses: reads come from rd[page][reg], voice reads from voice_rx ---

static uint8_t rd[8][256];
static uint8_t voice_rx[DMR_VOICE_BYTES];

static uint8_t slot_ctl;	// the slot control last written (0x41)

static bool fake_transfer(void *ctx, const uint8_t *hdr, uint8_t hdr_len, const uint8_t *tx, uint8_t *rx, uint16_t len)
{
	uint8_t page = hdr[0] & 7u, reg = hdr[1];
	if ((hdr[0] & 0x80u) != 0 && rx != NULL) {
		for (uint16_t i = 0; i < len; i++) {
			rx[i] = rd[page][(uint8_t)(reg + i)];
		}
	} else if (page == 4 && reg == 0x41 && tx != NULL && len >= 1) {
		slot_ctl = tx[0];
	} else if (page == 4 && reg == 0x83 && tx != NULL && len == 1) {
		rd[4][0x82] &= (uint8_t)~tx[0];	// flags cleared: the system interrupt line goes high when none is left
	}
	return true;
}

static bool fake_voice(void *ctx, bool write, uint8_t *buf, uint8_t len)
{
	if (!write) {
		memcpy(buf, voice_rx, len);
	}
	return true;
}

static void no_delay(uint32_t v) { (void)v; }

static const hrc_bus_t bus = { fake_transfer, no_delay, no_delay, NULL, fake_voice };
static hrc_t dev;
static hrc6000_dmr_t eng;
static uint32_t t_us;

static bool fake_rf(void *ctx, bool tx) { return true; }
static uint32_t fake_now(void *ctx) { return t_us; }

static bool fake_sys_line_low(void *ctx) { return rd[4][0x82] != 0; }

static const hrc6000_dmr_ops_t ops = { fake_rf, fake_now, NULL, NULL, NULL, fake_sys_line_low, NULL, NULL, NULL };

// --- The board glue (what platform/cortexm/hrc/dmr_glue.c does): hal_dmr_modem_t over the engine, a draining task ---

static dmr_event_cb_t stack_cb;
static void *stack_ctx;

static bool m_start(const dmr_config_t *cfg, dmr_event_cb_t cb, void *ctx)
{
	hrc6000_dmr_configure(&eng, cfg);
	stack_cb = cb;
	stack_ctx = ctx;
	return true;
}
static void m_stop(void) { stack_cb = NULL; }
static void m_configure(const dmr_config_t *cfg) { hrc6000_dmr_configure(&eng, cfg); }
static void m_rx_restart(void) { hrc6000_dmr_rx_restart(&eng); }
static void m_rx_lock_slot(int8_t ts) { hrc6000_dmr_rx_lock_slot(&eng, ts); }
static unsigned call_ends;
static void m_rx_call_ended(void) { call_ends++; hrc6000_dmr_rx_call_ended(&eng); }
static bool m_tx_begin(dmr_timing_t t, int8_t ts, dmr_access_t a) { return hrc6000_dmr_tx_begin(&eng, t, ts, a); }
static bool m_tx_queue(const dmr_tx_burst_t *b) { return hrc6000_dmr_tx_queue(&eng, b); }
static uint8_t m_tx_queue_space(void) { return hrc6000_dmr_tx_queue_space(&eng); }
static void m_tx_end(void) { hrc6000_dmr_tx_end(&eng); }
static void m_tx_abort(void) { hrc6000_dmr_tx_abort(&eng); }
static void m_set_embedded_lc(const uint8_t lc[9]) { hrc6000_dmr_set_embedded_lc(&eng, lc); }
static void m_set_cc_filter(int8_t cc) { hrc6000_dmr_set_cc_filter(&eng, cc); }
static bool m_is_transmitting(void) { return hrc6000_dmr_is_transmitting(&eng); }

static const hal_dmr_modem_t modem = {
	.start = m_start, .stop = m_stop, .configure = m_configure, .rx_restart = m_rx_restart,
	.rx_lock_slot = m_rx_lock_slot, .rx_call_ended = m_rx_call_ended, .tx_begin = m_tx_begin, .tx_queue = m_tx_queue,
	.tx_queue_space = m_tx_queue_space, .tx_end = m_tx_end, .tx_abort = m_tx_abort,
	.set_embedded_lc = m_set_embedded_lc, .set_cc_filter = m_set_cc_filter, .is_transmitting = m_is_transmitting,
};

static const hal_dmr_modem_t modem_no_end = {
	.start = m_start, .stop = m_stop, .configure = m_configure, .rx_restart = m_rx_restart,
	.rx_lock_slot = m_rx_lock_slot, .tx_begin = m_tx_begin, .tx_queue = m_tx_queue,
	.tx_queue_space = m_tx_queue_space, .tx_end = m_tx_end, .tx_abort = m_tx_abort,
	.set_embedded_lc = m_set_embedded_lc, .set_cc_filter = m_set_cc_filter, .is_transmitting = m_is_transmitting,
};

static unsigned task_voice_events;

static void board_task(void)
{
	dmr_event_t ev;
	dmr_burst_t b;
	if (rd[4][0x82] != 0) {
		hrc6000_dmr_isr_sys_late(&eng);	// a flag still holds the line low: no edge will come (the board pends it)
	}
	while (hrc6000_dmr_pop(&eng, &ev, &b)) {
		if (ev.kind == DMR_EV_BURST_RX && b.kind == DMR_BURST_VOICE) {
			task_voice_events++;
		}
		if (stack_cb != NULL) {
			stack_cb(&ev, stack_ctx);
		}
	}
}

// --- Voice sink: frames carry (burst number, frame in burst) in their first two bytes ---

static bool sink_verbose = true;	// print the first frame out of order

static struct {
	unsigned begins, ends, frames, losts;
	unsigned next_burst;	// burst number expected next (1-based)
	unsigned next_frame;
	bool in_order;
	bool from_any;		// a late entry: the first frame played sets the burst expected (later ones in order)
	unsigned first_burst;	// the burst number of the first frame played
} sk;

static void s_begin(const dmr_caller_t *c, void *ctx) { sk.begins++; }
static void s_end(void *ctx) { sk.ends++; }
static void s_lost(void *ctx) { sk.losts++; }
static void s_frame(const uint8_t f[DMR_AMBE_FRAME_BYTES], void *ctx)
{
	if (sk.frames == 0) {
		sk.first_burst = f[0];
		if (sk.from_any) {
			sk.next_burst = f[0];
		}
	}
	if (f[0] != (uint8_t)sk.next_burst || f[1] != sk.next_frame) {
		if (sk.in_order && sink_verbose) {
			printf("  sink: frame %u.%u, expected %u.%u\n", f[0], f[1], sk.next_burst & 0xFFu, sk.next_frame);
		}
		sk.in_order = false;
	}
	sk.frames++;
	if (++sk.next_frame == 3) {
		sk.next_frame = 0;
		sk.next_burst++;
	}
}

static const dmr_voice_sink_t sink = { .begin = s_begin, .frame = s_frame, .lost = s_lost, .end = s_end };

// --- The chip model ---

typedef struct {
	bool a_cc_junk;		// burst A (no EMB, no CC on air): 0x52 holds a junk color code at its report
	uint8_t empty;		// the empty slot's report: 0 none, 1 class 0 without a number, 2 the last number again
	bool echo_a;		// the empty slot after an A reports voice sync again (class 1)
	uint8_t noise_a;	// lone voice-sync reports before and after the call
	uint32_t task_ms;	// the board task's period (it drains everything each time)
	uint32_t task_late_every;	// every n-th run is delayed by task_late_ms (0 = never)
	uint32_t task_late_ms;
	uint32_t poll_ms;	// the stack's poll period
	bool same_lc_before;	// the previous call heard had the same LC (late entry's stale LC)
	unsigned voice_lost_at;	// voice burst number whose report also flags voice sync lost on its slot (0 = none)
	uint32_t late_us;	// reports after the first serviced this long after their timeslot interrupt until a resync
				// puts the chip's timing back on the sender's (0 = 3.5 ms)
	bool late_junk;		// ... and read then: 0x52 holds CC 5 for voice, class 2 types read as 0 (the chip moved on)
	bool sticky;		// no system interrupt edge: a report waits with the line low until someone looks
	unsigned late;		// late entry: no headers, the first n voice bursts not sent (the receiver joins at n + 1)
	const uint8_t *page2_before;	// late: page 2 until this call's embedded LC is first complete (the sticky LC)
	bool page2_at_f;	// ... and the chip has written the LC to page 2 by the first F's report (else only after it:
				// the HIL behavior, see test_late_entry)
	bool post_access;	// the post-access interrupt flagged with the report after that F
	bool idle_other;	// the other slot carries idle bursts (a repeater's outbound), whose data overwrites page 2
				// at each report: the call's embedded LC is there only at the report after its F, which
				// comes with the post-access interrupt
	unsigned change_at;	// digital monitor on: at the report of this voice burst (0 none) the radio changes to
	unsigned back_at;	// TS2, and back to TS1 at this one
	bool no_call_ended;	// the board glue without rx_call_ended
	const uint8_t *embedded[16];	// LC of each superframe, NULL for the header's LC
	const uint8_t *header;	// full header as read, if different from the encoded call_lc
	const uint8_t *tap;	// B-E from the air when the chip's assembled LC differs
	uint32_t target;	// group to listen to, default 9
	bool no_tap;		// page 2 is the only source of embedded LC
	bool bad_header_copy;	// drop the low group bit after the chip checked the header, and once more at F
} chip_t;

typedef struct {
	uint8_t r51, r52;
	bool voice;
	unsigned burst_no;	// voice: 1-based number of the burst on air
	int8_t v;		// ... its voice index (A 0)
	uint8_t page2[12];
	bool post_access;
} report_t;

static report_t sched[4096];	// per tick: the report at that tick (r51 0xFF = none)

static const uint8_t call_lc[9] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x09, 0x23, 0x45, 0x67 };	// TG 9 from 0x234567

static const uint8_t *voice_lc(const chip_t *c, unsigned burst_no)
{
	const uint8_t *lc = c->embedded[(burst_no - 1u) / 6u];

	return lc != NULL ? lc : call_lc;
}

static unsigned build(const chip_t *c, unsigned start)
{
	for (unsigned i = 0; i < sizeof(sched) / sizeof(sched[0]); i++) {
		memset(&sched[i], 0, sizeof(sched[i]));
		sched[i].r51 = 0xFF;
	}
	unsigned k = start;
	uint8_t hdr[12], term[12];
	dmr_lc_encode_full(call_lc, DMR_RS_MASK_VOICE_HEADER, hdr);
	dmr_lc_encode_full(call_lc, DMR_RS_MASK_TERMINATOR, term);
	uint8_t last51 = 0;
	unsigned burst_no = 0;
	// noise before the call: lone voice sync reports, some ticks apart
	for (unsigned i = 0; i < c->noise_a; i++) {
		sched[start - 40 + i * 7].r51 = 0x91;
		sched[start - 40 + i * 7].r52 = 0x20;
		sched[start - 40 + i * 7].voice = true;
	}
	unsigned on_air_from = c->late;	// the first voice burst on air (0-based)
	for (int i = 0; i < 8 + 96 + 3; i++) {
		if (c->late != 0 && (i < 8 || (i < 8 + 96 && (unsigned)(i - 8) < c->late))) {
			if (i >= 8) {
				++burst_no;	// left out on air, numbered all the same
			}
			continue;
		}
		report_t *r = &sched[k];
		bool late_f = false;
		r->r52 = 0x20;
		if (i < 8) {
			r->r51 = 0x12;
			memcpy(r->page2, c->header != NULL ? c->header : hdr, 12);
		} else if (i < 8 + 96) {
			int v = (i - 8) % 6, sf = (i - 8) / 6;
			r->voice = true;
			r->burst_no = ++burst_no;
			r->v = (int8_t)v;
			if (v == 0) {
				r->r51 = 0x91;
				if (c->a_cc_junk) {
					r->r52 = (uint8_t)((sf % 3) == 0 ? 0x00 : 0x50);
				}
			} else {
				bool bit7 = ((sf + v) & 1) != 0;
				r->r51 = (uint8_t)(((bit7 ? 0x8 : 0x0) | (v + 1)) << 4);
			}
			memcpy(r->page2, voice_lc(c, r->burst_no), 9);	// the embedded LC, complete at F (and sticky)
			if (c->page2_before != NULL) {
				// Complete at the first F whose B-E were all on air: until then the chip holds the old LC (and
				// at that F's own report too, unless page2_at_f)
				unsigned first_full_f = (on_air_from / 6u + (on_air_from % 6u <= 1u ? 0u : 1u)) * 6u + 5u;
				unsigned n = (unsigned)(i - 8);
				if (n < first_full_f || (n == first_full_f && !c->page2_at_f)) {
					memcpy(r->page2, c->page2_before, 9);
				}
				late_f = n == first_full_f;
			}
		} else {
			r->r51 = 0x22;
			memcpy(r->page2, term, 12);
		}
		last51 = r->r51;
		// the empty slot
		report_t *e = &sched[k + 1];
		if (c->echo_a && (last51 & 3u) == 1u) {
			*e = *r;
			e->voice = false;
		} else if (c->empty == 1) {
			e->r51 = 0x00;
			e->r52 = 0x20;
		} else if (c->empty == 2) {
			e->r51 = (uint8_t)(last51 & 0x70);
			e->r52 = 0x20;
		}
		memcpy(e->page2, r->page2, 12);
		if (c->idle_other && r->voice) {
			static const uint8_t idle[12] = { 0xFF, 0x83, 0xDF, 0x17, 0x32, 0x09, 0x4E, 0x1C, 0xC1, 0x05, 0x6A, 0x90 };
			bool after_f = (r->burst_no - 1u) % 6u == 5u;
			e->r51 = 0x92;	// an idle burst (class 2, data type 9)
			e->r52 = 0x20;
			memcpy(e->page2, after_f ? r->page2 : idle, 12);
			e->post_access = after_f;
			if (r->burst_no > 1u) {
				memcpy(r->page2, idle, 12);	// the last idle burst's, as the call's report is read
			}
		}
		if (late_f) {
			memcpy(e->page2, call_lc, 9);	// written after F's report
			if (c->post_access) {
				e->post_access = true;
				if (e->r51 == 0xFF) {
					e->r51 = 0x00;	// a report for the interrupt to come with
					e->r52 = 0x20;
				}
			}
		}
		k += 2;
	}
	unsigned end = k;
	for (int i = 0; i < 20; i++) {	// after the call: the last status repeated
		sched[k].r51 = 0x60;
		sched[k].r52 = 0x50;
		k++;
	}
	for (unsigned i = 0; i < c->noise_a; i++) {
		sched[k + 30 + i * 9].r51 = 0x91;
		sched[k + 30 + i * 9].r52 = 0x20;
	}
	return end;
}

typedef struct {
	unsigned voice_events;	// voice bursts the engine delivered
	dmr_call_stats_t cs;
} result_t;

static unsigned vb_back;	// frames played before the change back (change_at)

// The receive tap as the HR_C6000 filled it on the bench: burst idx (B-F) of a superframe carrying the call's LC, its
// EMB around the 32 embedded bits after the CACH, each burst of the call in the second area
static void tap_put(int idx, const uint8_t lc[9])
{
	uint8_t frag[4][4];
	dmr_emb_lc_encode(lc, frag);
	uint16_t emb = dmrFecEmbEncode((uint8_t)eng.cc_cur, false, dmr_emb_lcss((uint8_t)idx));
	uint8_t *f = &rd[2][0x60 + 3];
	f[0] = (uint8_t)(emb >> 8);
	memcpy(&f[1], idx <= 4 ? frag[idx - 1] : (const uint8_t[4]){ 0 }, 4);
	f[5] = (uint8_t)emb;
}

static void run_call(const chip_t *c, result_t *res)
{
	memset(rd, 0, sizeof(rd));
	trace_len = 0;
	trace[0] = '\0';
	memset(&sk, 0, sizeof(sk));
	sk.next_burst = 1;
	sk.in_order = true;
	sk.from_any = c->late != 0 || c->header != NULL;
	task_voice_events = 0;
	vb_back = 0;
	t_us = 1000000;
	hrc6000_dmr_init(&eng, &dev, &ops);
	hrc6000_dmr_run(&eng);

	dmr_call_init(c->no_call_ended ? &modem_no_end : &modem);
	dmr_call_set_voice(&sink, NULL);
	dmr_call_config_t cfg;
	dmr_call_config_default(&cfg);
	cfg.own_id = 1234;
	cfg.cc = 2;
	cfg.ts = 1;
	cfg.talk_target.id = c->target != 0 ? c->target : 9;
	cfg.listen.both_ts = c->change_at != 0;
	dmr_call_configure(&cfg);
	CHECK(dmr_call_start());

	const unsigned start = 100;
	unsigned end = build(c, start);
	unsigned last_tick = end + 20 + 30 + c->noise_a * 9 + 40;

	if (c->same_lc_before) {
		// an earlier identical call that ended: the stack's stale LC is this call's
		uint32_t t0 = 0;
		dmr_burst_t h = { .kind = DMR_BURST_VOICE_LC_HEADER, .cc = 2, .sync = DMR_SYNC_MS, .crc_ok = true,
			.len = 12 };
		dmr_lc_encode_full(call_lc, DMR_RS_MASK_VOICE_HEADER, h.payload);
		dmr_event_t ev = { .kind = DMR_EV_BURST_RX, .burst = &h };
		stack_cb(&ev, stack_ctx);
		dmr_call_poll(t0 + 1);
		dmr_call_poll(t0 + 1000);	// faded out
		memset(&sk, 0, sizeof(sk));
		sk.next_burst = 1;
		sk.in_order = true;
		sk.from_any = c->late != 0;
	}
	dmr_call_reset_stats();
	trace_len = 0;
	trace[0] = '\0';

	uint32_t t_task = t_us, t_poll = t_us + 3000;
	unsigned runs = 0;
	uint32_t tick_t = t_us + 30000;
	bool r_seen = false;
	for (unsigned tick = 1; tick <= last_tick; tick++) {
		// everything due before this tick's interrupt
		while (t_task < tick_t || t_poll < tick_t) {
			if (t_task <= t_poll) {
				t_us = t_task;
				board_task();
				runs++;
				uint32_t d = c->task_ms * 1000u;
				if (c->task_late_every && runs % c->task_late_every == 0) {
					d += c->task_late_ms * 1000u;
				}
				t_task += d;
			} else {
				t_us = t_poll;
				dmr_call_poll(t_poll / 1000u);
				t_poll += c->poll_ms * 1000u;
			}
		}
		t_us = tick_t;
		hrc6000_dmr_isr_timeslot(&eng);
		const report_t *r = &sched[tick];
		if (r->r51 != 0xFF) {
			memcpy(&rd[2][0], r->page2, 12);
			if (c->bad_header_copy && (r->r51 == 0x12 || (r->voice && r->burst_no == 12)))
				rd[2][5] &= (uint8_t)~1u;	// TG 9 reads as 8, but its full header still corrects to 9
			if (r->voice && r->v > 0 && !c->no_tap) {
				tap_put(r->v, c->tap != NULL ? c->tap : voice_lc(c, r->burst_no));
			}
			memset(voice_rx, 0, sizeof(voice_rx));
			if (r->voice) {
				for (int f = 0; f < 3; f++) {
					voice_rx[f * 9] = (uint8_t)r->burst_no;
					voice_rx[f * 9 + 1] = (uint8_t)f;
				}
			}
			bool first = !r_seen;
			r_seen = true;
			uint32_t delay = first || c->late_us == 0 || eng.st.rs_why[HRC6000_RS_OOS] != 0 ? 3500 : c->late_us;
			t_us = tick_t + delay;
			rd[4][0x82] = r->post_access ? 0x18 : 0x08;
			if (c->voice_lost_at != 0 && r->voice && r->burst_no == c->voice_lost_at) {
				rd[4][0x82] = 0x08 | 0x02;	// received data, and voice abnormal: slot 0 voice sync lost
				rd[4][0x98] = 0x02;
			}
			rd[4][0x51] = r->r51;
			rd[4][0x52] = r->r52;
			rd[4][0x5F] = 0xF0;
			if (c->late_junk && !first && delay >= 12000) {
				if ((r->r51 & 3u) == 2u) {
					rd[4][0x51] = (uint8_t)(r->r51 & 0x0Fu);
				} else {
					rd[4][0x52] = 0x50;
				}
			}
			if (!c->sticky || first) {
				hrc6000_dmr_isr_sys(&eng);
				rd[4][0x82] = 0;
			}
			if (r->voice && (r->burst_no == c->change_at || r->burst_no == c->back_at)) {
				board_task();
				cfg.ts = r->burst_no == c->change_at ? 2 : 1;
				dmr_call_configure(&cfg);
				if (r->burst_no == c->back_at) {
					vb_back = sk.frames;
				}
			}
		}
		tick_t += 30000;
	}
	for (int i = 0; i < 100; i++) {	// let the stack fade the call out
		t_us += 10000;
		board_task();
		dmr_call_poll(t_us / 1000u);
	}
	res->voice_events = task_voice_events;
	dmr_call_get_stats(&res->cs);
}

static bool expect_clean(const char *name, const chip_t *c)
{
	result_t r;
	run_call(c, &r);
	bool ok = r.voice_events == 96 && eng.st.rx_voice == 96 && r.cs.rx_voice_bursts == 96 &&
		  r.cs.rx_lost_frames == 0 && sk.frames == 288 && sk.losts == 0 && sk.in_order && sk.begins == 1 &&
		  r.cs.rx_late_entries == 0;
	if (!ok) {
		printf("  %s: driver V%u (events %u) nc %u st %u sf %u sj %u dup %u | call voice %u lost %u dup %u late %u"
		       " calls %u | sink frames %u lost %u begins %u in_order %d\n", name, eng.st.rx_voice,
		       r.voice_events, eng.st.rx_no_call, eng.st.rx_stale, eng.st.rx_seq_fill, eng.st.rx_seq_jump,
		       eng.st.rx_dup, r.cs.rx_voice_bursts, r.cs.rx_lost_frames, r.cs.rx_dup_dropped,
		       r.cs.rx_late_entries, r.cs.rx_calls, sk.frames, sk.losts, sk.begins, sk.in_order);
		printf("    restarts:");
		for (int k = 0; k < HRC6000_RS_COUNT; k++) {
			printf(" %u", eng.st.rs_why[k]);
		}
		printf(" oos %u at %u\n", eng.st.rx_out_of_step, eng.st.sys_at_tick);
	}
	return ok;
}

static const chip_t base = { .empty = 1, .task_ms = 10, .poll_ms = 20 };

static void test_clean_chain(void)
{
	chip_t c = base;
	CHECK(expect_clean("clean", &c));
	// The trace: every burst once (8 headers, 96 voice, 3 terminators), the first header starts the call, all voice
	// played, the first terminator ends it
	CHECK(trace_entries(0) == 107);
	CHECK(trace_entries('p') == 96 && trace_entries('h') == 1 && trace_entries('k') == 1);
	CHECK(strstr(trace, " H1h") != NULL && strstr(trace, " A1p/2 B1p/2") != NULL);
	c.empty = 2;	// the empty slot repeats the last number
	CHECK(expect_clean("empty repeats", &c));
	c.empty = 0;
	CHECK(expect_clean("no empty reports", &c));
}

// Burst A carries no color code on air (voice sync, no EMB): whatever 0x52 holds at its report must not drop it
static void test_burst_a_cc(void)
{
	chip_t c = base;
	c.a_cc_junk = true;
	CHECK(expect_clean("A cc junk", &c));
}

// The board task runs late (higher priority work, flash writes): bursts reach the stack several at a time, with the
// same arrival time; the stack's poll is slower still
static void test_batched_delivery(void)
{
	chip_t c = base;
	c.a_cc_junk = true;
	c.task_ms = 10;
	c.task_late_every = 5;
	c.task_late_ms = 110;	// four bursts in one batch
	c.poll_ms = 25;
	CHECK(expect_clean("batched", &c));
	c.task_ms = 45;
	c.task_late_every = 0;
	c.poll_ms = 50;
	CHECK(expect_clean("slow task", &c));
}

// Lone voice sync reports (noise, the other slot's echo of A) are not bursts on air
static void test_lone_voice_sync(void)
{
	chip_t c = base;
	c.noise_a = 3;
	CHECK(expect_clean("noise A", &c));
	c.noise_a = 0;
	c.echo_a = true;
	CHECK(expect_clean("echo A", &c));
}

// The same call again (same LC as the last one heard): the header starts it, nothing lost to the stale LC rule
// The chip flags voice sync lost after a burst: the next burst is concealed (three frames), and when it still comes
// it is that burst again by its index and slot counter, so it is dropped, whatever its arrival time. Before, a burst
// arriving 40 ms or more after the last one in arrival time (the task batching) cost five more bursts of concealment
// Bench 2026-10-10 on 90ce091: reports 12-22 ms after the timeslot interrupt (outside the chip's normal 1-12 ms),
// read when 0x52 held CC 5 and class 2 types had gone to 0. The driver took only every other voice burst (B, D, F:
// the ones between were "extra reports" by delay alone) and gave them CC 5, which the stack dropped:
//   drx @16995 F15 B15/4 D15/4 F15/4 ...      crx @16995 F1x B1x/4 D1x/4 ...
// Every burst must still come through once, with the call's CC. Those reports were the chip's timing off the sender's
// (gotchas 1.5): the receiver resyncs at the second, and the chip's reports come in step after it (bench)
static void test_late_reports(void)
{
	chip_t c = base;
	c.late_us = 15000;
	c.late_junk = true;
	// The call starts again at the resync, in its headers: no voice lost
	result_t r;
	run_call(&c, &r);
	CHECK(eng.st.rs_why[HRC6000_RS_OOS] == 1 && r.voice_events == 96 && r.cs.rx_lost_frames == 0 && sk.frames == 288 &&
	      sk.losts == 0 && sk.in_order && sk.begins == 2);
	if (getenv("RXCHAIN_TRACE") != NULL) {
		printf("%s", trace);
	}
	// No edge at all: each report waits with the line low; the timeslot interrupt services it for its own slot
	c = base;
	c.sticky = true;
	c.task_ms = 40;
	CHECK(expect_clean("sticky line", &c));
	CHECK(eng.st.sys_at_tick >= 40);	// the rest were pended by the board's task before the next tick
	c.task_ms = 95;
	CHECK(expect_clean("sticky line, slow task", &c));
}

static void test_voice_lost(void)
{
	chip_t c = base;
	c.voice_lost_at = 40;
	sink_verbose = false;
	c.task_late_every = 3;
	c.task_late_ms = 50;
	result_t r;
	run_call(&c, &r);
	CHECK(r.voice_events == 96 && r.cs.rx_voice_bursts == 95 && r.cs.rx_lost_frames == 3 && r.cs.rx_dup_dropped == 1);
	CHECK(sk.frames == 285 && sk.losts == 3);
	sink_verbose = true;
}

static void test_same_call_again(void)
{
	chip_t c = base;
	c.same_lc_before = true;
	CHECK(expect_clean("same LC again", &c));
}

// The LC trace entry i of the last reception as "<ev><res>" (or "" past the end)
static const char *lc_tr(unsigned i)
{
	static char t[3];
	t[0] = t[1] = t[2] = '\0';
	if (i < eng.st.lc_n) {
		t[0] = eng.st.lc_tr[i].ev;
		t[1] = eng.st.lc_tr[i].res;
	}
	return t;
}

static void late_run(const char *name, const chip_t *c, result_t *r)
{
	run_call(c, r);
	printf("  late entry, %s: played %u from burst %u (late %u, calls %u, in order %d) cap %c lc", name,
	       r->cs.rx_voice_bursts, sk.first_burst, r->cs.rx_late_entries, r->cs.rx_calls, sk.in_order,
	       eng.st.lc_cap_how ? eng.st.lc_cap_how : '?');
	for (unsigned i = 0; i < eng.st.lc_n; i++) {
		printf(" %c%c@%u", eng.st.lc_tr[i].ev, eng.st.lc_tr[i].res, eng.st.lc_tr[i].tk);
	}
	printf("\n");
	CHECK(r->cs.rx_calls == 1 && r->cs.rx_late_entries == 1 && sk.begins == 1 && sk.in_order && sk.losts == 0);
}

// Late entry (HIL test_late_entry). No header; the first 8 bursts are not sent, so the receiver hears from burst C of
// the second superframe. The engine takes voice only from a burst A on (C-F before it are status the chip reports with
// no superframe open: the capture of the sticky LC is made at the first of them), so the first embedded LC it can give
// comes from the third superframe's B-E (bursts 14-17).
//   - HIL 2026-10-10 on c8c9b23: a new LC (another talker before) was taken only at burst 24, 13 bursts played, where
//     this model then had page 2 updated by the first F's report and predicted 18 / 19 bursts. The chip writes the LC
//     after F's (first) report: page 2 still holds the old LC when F is read, and the new one from the next report on.
//     The engine looks again at the next burst A while it has no LC: played from burst 19, 18 bursts.
//   - With page 2 written by F's report (the earlier model): played from F, burst 18.
//   - The previous call had the same LC: held back at F (unchanged), then taken at the next A, a whole superframe of
//     this reception having closed with a good F (page 2 holds its LC by then): burst 19, as a new LC. It waited for
//     the second F (burst 24) before HIL 2026-11-14
//   - The post-access interrupt with the report after F: the LC is kept and handed over with the next voice burst (A)
static void test_late_entry(void)
{
	static const uint8_t other_lc[9] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x09, 0x11, 0x11, 0x11 };
	chip_t c = base;
	c.late = 8;
	c.page2_before = other_lc;
	result_t r;
	late_run("new LC", &c, &r);
	CHECK(sk.first_burst == 19 && r.cs.rx_voice_bursts == 96 - 18);
	// The trace: capture at a status report, held back at F (same as the capture), taken at the next A
	CHECK(eng.st.lc_cap_how == '0' && eng.st.lc_cap_src == 0x111111);
	CHECK(eng.st.lc_n == 3 && strcmp(lc_tr(0), "As") == 0 && strcmp(lc_tr(1), "Fs") == 0 &&
	      strcmp(lc_tr(2), "An") == 0);
	CHECK(eng.st.lc_tr[2].src == 0x234567 && eng.st.lc_tr[2].vss == 7 && eng.st.lc_f_stale == 1 &&
	      eng.st.lc_a_new == 1);

	c.page2_at_f = true;
	late_run("new LC, page 2 by F", &c, &r);
	CHECK(sk.first_burst == 18 && r.cs.rx_voice_bursts == 96 - 17);
	CHECK(eng.st.lc_n == 2 && strcmp(lc_tr(1), "Fn") == 0);

	c.page2_at_f = false;
	c.post_access = true;
	late_run("new LC, post access", &c, &r);
	CHECK(sk.first_burst == 19 && r.cs.rx_voice_bursts == 96 - 18);
	CHECK(eng.st.late_entry == 1 && eng.st.lc_pa_new == 1 && eng.st.lc_kept == 1);
	CHECK(eng.st.lc_n == 3 && strcmp(lc_tr(2), "Pk") == 0);

	c.post_access = false;
	c.page2_before = call_lc;
	c.same_lc_before = true;
	late_run("same LC", &c, &r);
	CHECK(sk.first_burst == 19 && r.cs.rx_voice_bursts == 96 - 18);
	CHECK(eng.st.lc_n == 3 && strcmp(lc_tr(1), "Fs") == 0 && strcmp(lc_tr(2), "Av") == 0);
}

// A slot change and back mid-call with digital monitor on (HIL test_outbound_voice_monitor_slot_change), on a
// repeater's outbound: the other slot's idle bursts overwrite page 2, so the call's embedded LC is there only at the
// post-access interrupt after its F (the bench: every LC after the change came from that read, none at F). The core
// ends its call at each change and needs the LC again to join the call still on the air. Without rx_call_ended the
// modem's look stayed closed after the header gave the LC, and the rest of the call stayed silent. (With page 2
// holding the call's LC throughout, as the other tests model, the LC unchanged at F was taken by count either way.)
static void monitor_change_run(bool call_ended, result_t *r)
{
	chip_t c = base;
	c.idle_other = true;
	c.change_at = 40;
	c.back_at = 64;
	c.no_call_ended = !call_ended;
	sink_verbose = false;
	run_call(&c, r);
	sink_verbose = true;
	printf("  monitor slot change%s: %u frames, %u after the change back; calls %u, late %u, resumed %u\n",
	       call_ended ? "" : ", no rx_call_ended", sk.frames, sk.frames - vb_back, r->cs.rx_calls,
	       r->cs.rx_late_entries, r->cs.rx_calls_resumed);
}

static void test_monitor_slot_change(void)
{
	result_t r;
	monitor_change_run(true, &r);
	CHECK(r.cs.rx_late_entries + r.cs.rx_calls_resumed == 2);	// joined on TS2 and again back on TS1
	CHECK(sk.frames - vb_back >= 3u * (96u - 64u - 7u));		// played from the second F at the latest
	CHECK(eng.st.lc_kept >= 2);					// each LC from the post-access read
	monitor_change_run(false, &r);
	CHECK(r.cs.rx_late_entries + r.cs.rx_calls_resumed == 0 && sk.frames == 3u * 39u);	// silent from burst 40
}

// The stack tells the modem when a receive change ended its call (issue 1759): a call still on the air must be
// reported again with its LC, and with digital monitor on (the slot lock stays open) or a core-only change (own ID,
// key) nothing else does. A change that keeps the call (digital monitor on or off, a new talk target) doesn't
static void test_rx_call_ended(void)
{
	memset(rd, 0, sizeof(rd));
	t_us = 1000000;
	hrc6000_dmr_init(&eng, &dev, &ops);
	hrc6000_dmr_run(&eng);
	dmr_call_init(&modem);
	dmr_call_config_t cfg;
	dmr_call_config_default(&cfg);
	cfg.own_id = 1234;
	cfg.cc = 2;
	cfg.ts = 1;
	cfg.rmo = true;
	cfg.listen.both_ts = true;
	dmr_call_configure(&cfg);
	CHECK(dmr_call_start());
	call_ends = 0;
	cfg.ts = 2;		// a slot change: the lock stays open
	dmr_call_configure(&cfg);
	CHECK(call_ends == 1);
	cfg.own_id = 1235;
	dmr_call_configure(&cfg);
	CHECK(call_ends == 2);
	cfg.crypt_ctx = &call_ends;	// another key
	dmr_call_configure(&cfg);
	CHECK(call_ends == 3);
	cfg.listen.any_cc = true;	// filters only
	dmr_call_configure(&cfg);
	cfg.talk_target.id = 91;
	dmr_call_configure(&cfg);
	CHECK(call_ends == 3);
	cfg.listen.both_ts = false;	// digital monitor off: the lock closes, the call stays, so does the reception
	dmr_call_configure(&cfg);
	CHECK(call_ends == 3 && eng.lock_ts == 2);
	cfg.ts = 1;		// a slot change with the lock closed: the lock alone no longer call_ends
	dmr_call_configure(&cfg);
	CHECK(call_ends == 4 && eng.lock_ts == 1);
	cfg.listen.both_ts = true;	// digital monitor on again
	dmr_call_configure(&cfg);
	CHECK(call_ends == 4 && eng.lock_ts == 0);
	// A call that fades (a gap, such as a receiver restart on a filter change) may still be on the air: the modem
	// gives its LC again, or the rest of the call stays silent (bench: digital monitor on mid-call)
	cfg.rmo = false;
	dmr_call_configure(&cfg);
	CHECK(call_ends == 5);
	dmr_burst_t h = { .kind = DMR_BURST_VOICE_LC_HEADER, .cc = 2, .ts = 1, .sync = DMR_SYNC_MS, .crc_ok = true,
		.len = 12 };
	dmr_lc_encode_full(call_lc, DMR_RS_MASK_VOICE_HEADER, h.payload);
	dmr_event_t ev = { .kind = DMR_EV_BURST_RX, .burst = &h };
	dmr_call_reset_stats();
	stack_cb(&ev, stack_ctx);
	dmr_call_poll(5001);
	dmr_call_stats_t st;
	dmr_call_get_stats(&st);
	CHECK(st.rx_calls == 1 && call_ends == 5);
	dmr_call_poll(6000);	// faded out
	dmr_call_get_stats(&st);
	CHECK(st.rx_end_fade == 1 && call_ends == 6);
	// Digital monitor off with the call on the channel's slot: the call stays, nothing to tell
	stack_cb(&ev, stack_ctx);
	dmr_call_poll(7001);
	cfg.listen.both_ts = false;
	dmr_call_configure(&cfg);
	dmr_call_get_stats(&st);
	CHECK(st.rx_calls == 2 && call_ends == 6);
	dmr_call_poll(8000);	// faded out
	CHECK(call_ends == 7);
	// ... with the call on the other slot: the stack now drops that slot, so the call ends and the modem is told
	cfg.listen.both_ts = true;
	dmr_call_configure(&cfg);
	h.ts = 2;
	h.sync = DMR_SYNC_TS2;	// direct mode TS2 sync: the slot is known
	stack_cb(&ev, stack_ctx);
	dmr_call_poll(9001);
	dmr_call_get_stats(&st);
	CHECK(st.rx_calls == 3 && call_ends == 7);
	cfg.listen.both_ts = false;
	dmr_call_configure(&cfg);
	CHECK(call_ends == 8);
	dmr_call_poll(10000);
	dmr_call_get_stats(&st);
	CHECK(st.rx_end_fade == 2 && call_ends == 8);	// ended at the change, not by a fade
	// ... with the call in another color code: the same, the code filter now drops it
	cfg.listen.both_ts = true;
	dmr_call_configure(&cfg);
	h.ts = 1;
	h.cc = 3;
	h.sync = DMR_SYNC_MS;
	stack_cb(&ev, stack_ctx);
	dmr_call_poll(11001);
	dmr_call_get_stats(&st);
	CHECK(st.rx_calls == 4 && call_ends == 8);
	cfg.listen.any_cc = false;
	cfg.listen.both_ts = false;
	dmr_call_configure(&cfg);
	CHECK(call_ends == 9);
	dmr_call_poll(12000);
	dmr_call_get_stats(&st);
	CHECK(st.rx_end_fade == 2 && call_ends == 9);
	// ... but not a call whose slot label is a guess (direct mode, MS sync): nothing drops it after the change, so
	// ending it would only cut it and join it again
	cfg.listen.both_ts = true;
	dmr_call_configure(&cfg);
	h.ts = 2;
	h.cc = 2;
	stack_cb(&ev, stack_ctx);
	dmr_call_poll(13001);
	dmr_call_get_stats(&st);
	CHECK(st.rx_calls == 5 && call_ends == 9);
	cfg.listen.both_ts = false;
	dmr_call_configure(&cfg);
	CHECK(call_ends == 9);
	dmr_call_poll(14000);
	dmr_call_get_stats(&st);
	CHECK(st.rx_end_fade == 3 && call_ends == 10);	// it went on to its fade
	// Any color code from the code in force and back (digital monitor on and off) keeps the sync: no restart, whose
	// gap would end a call heard across it. Only a new code restarts (5.1)
	eng.restart_pending = false;
	hrc6000_dmr_set_cc_filter(&eng, -1);
	hrc6000_dmr_set_cc_filter(&eng, (int8_t)eng.cc_cur);
	CHECK(!eng.restart_pending);
	hrc6000_dmr_set_cc_filter(&eng, (int8_t)((eng.cc_cur + 1) & 15));
	CHECK(eng.restart_pending);
	dmr_call_stop();
	cfg.ts = 2;		// not running: nothing to tell
	dmr_call_configure(&cfg);
	CHECK(call_ends == 10);
	hrc6000_dmr_halt(&eng);
}

// The CACH short LC (DMR_EV_SHORT_LC): read from page 2 0x2B-0x2F while both slots of a BS signal are received,
// reported when it changes, and its CRC checked by the stack
static void put_slc(uint32_t slc, uint8_t crc)
{
	uint64_t v = (((uint64_t)(slc & 0x0FFFFFFFu) << 8) | crc) << 4;
	for (int i = 0; i < 5; i++) {
		rd[2][0x2B + i] = (uint8_t)(v >> (8 * (4 - i)));
	}
}

static void ticks(unsigned n)
{
	for (unsigned i = 0; i < n; i++) {
		t_us += 30000;
		hrc6000_dmr_isr_timeslot(&eng);
		board_task();
		dmr_call_poll(t_us / 1000u);
	}
}

static void test_short_lc(void)
{
	memset(rd, 0, sizeof(rd));
	t_us = 1000000;
	hrc6000_dmr_init(&eng, &dev, &ops);
	hrc6000_dmr_run(&eng);
	dmr_call_init(&modem);
	dmr_call_set_voice(&sink, NULL);
	dmr_call_config_t cfg;
	dmr_call_config_default(&cfg);
	cfg.own_id = 1234;
	cfg.cc = 2;
	cfg.ts = 1;
	cfg.rmo = true;
	cfg.both_slots = true;
	dmr_call_configure(&cfg);
	CHECK(dmr_call_start());
	uint32_t slc, bad;
	uint32_t n0 = dmr_call_short_lc(&slc, &bad), bad0 = bad;
	const uint32_t parms = 0x2A5C3E1u;	// C_SYS_Parms (SLCO 2), CSC 0x1E1
	put_slc(parms, dmrShortLcCrc8(parms));
	ticks(6);
	CHECK(dmr_call_short_lc(&slc, &bad) == n0 + 1u && slc == parms && bad == bad0);
	CHECK(eng.st.slc_reads == 1u);	// read every slot, reported once
	put_slc(parms + 1u, dmrShortLcCrc8(parms));	// a bad CRC: counted, not taken
	ticks(2);
	CHECK(dmr_call_short_lc(&slc, &bad) == n0 + 1u && slc == parms && bad == bad0 + 1u);
	put_slc(parms + 4u, dmrShortLcCrc8(parms + 4u));
	ticks(2);
	CHECK(dmr_call_short_lc(&slc, &bad) == n0 + 2u && slc == parms + 4u);

	// One slot only (a conventional repeater channel): the short LC isn't read
	cfg.both_slots = false;
	dmr_call_configure(&cfg);
	ticks(2);
	uint32_t reads = eng.st.slc_reads;
	put_slc(parms + 8u, dmrShortLcCrc8(parms + 8u));
	ticks(6);
	CHECK(eng.st.slc_reads == reads && dmr_call_short_lc(&slc, &bad) == n0 + 2u);
	dmr_call_stop();
	hrc6000_dmr_halt(&eng);
}

// A long over through a repeater, which the stack hears between our bursts (tx_listen_split): the receiver is locked to
// our slot, and the only bursts heard while we send are the other slot's. The over must last as long as the PTT, and end
// when the repeater stops
static bool m_tx_listen_split(void)
{
	hrc6000_dmr_tx_listen(&eng);
	return true;
}

static bool src_next(uint8_t f[DMR_AMBE_FRAME_BYTES], void *ctx)
{
	memset(f, 0x55, DMR_AMBE_FRAME_BYTES);
	return true;
}

typedef struct {
	uint8_t kind;		// a dmr_burst_kind_t (DMR_BURST_IDLE by default)
	unsigned v;		// voice: its number in the call
	const uint8_t *lc;
} air_burst_t;

static struct {
	uint8_t next, now, ended, before;	// the slot controls the chip has latched
	unsigned slot;
	uint32_t tick;
	air_burst_t (*burst)(int ts, unsigned frame);	// what the repeater sends
	bool one_slot;				// a direct mode sender with BS sync: every other slot, the TC always tc
	uint8_t tc;
	bool ghosts;				// once it stopped, the chip reports voice with no sync and a random TC in every slot
	uint32_t restarts;			// the receiver's, so far
	bool search;				// restarted: no slot interrupt until a burst with a sync comes
	unsigned sent;				// our bursts on air
	int sent_ts;				// ... their slot, -1 once they were in both
	bool no_poll;				// the call stack is busy: events wait in its queue
} air;

// The HR_C5000: no voice reports, 0x52 holds a burst's TC from its report's time on (at the tick, still the one before),
// and an over's first listened slots read color code 0 (at most two on the bench)
static bool no_voice_read(hrc_t *d, uint8_t out[27]) { return false; }
static void no_decode(hrc_t *d, bool on) { }

static bool no_voice(void)
{
	return hrc_voice_at_ticks(&dev);
}

static const hal_dmr_modem_t *split_modem(void)
{
	static hal_dmr_modem_t split;
	split = modem;
	split.tx_listen_split = m_tx_listen_split;
	return &split;
}

// The radio on a repeater's channel, both slots idle until air.burst is set
static void repeater_channel(int ts, bool monitor)
{
	static const dmr_voice_source_t source = { .next = src_next };
	memset(rd, 0, sizeof(rd));
	memset(&air, 0, sizeof(air));
	memset(&sk, 0, sizeof(sk));
	air.next = air.now = air.ended = air.before = slot_ctl = 0x50;
	t_us = air.tick = 1000000;
	hrc6000_dmr_init(&eng, &dev, &ops);
	hrc6000_dmr_run(&eng);
	dmr_call_init(split_modem());
	dmr_call_set_voice(&sink, &source);
	dmr_call_config_t cfg;
	dmr_call_config_default(&cfg);
	cfg.own_id = 1234;
	cfg.cc = 2;
	cfg.ts = (uint8_t)ts;
	cfg.rmo = true;
	cfg.talk_target.id = 9;
	cfg.listen.both_ts = monitor;
	dmr_call_configure(&cfg);
	CHECK(dmr_call_start());
	dmr_call_reset_stats();
}

static bool lc_post_only;	// page 2 has the embedded LC only at the post-access interrupt: idle bursts overwrite it

// A burst as the chip reports it: its type (0x51), and its LC in page 2 or the receive tap
static void burst_put(const air_burst_t *b)
{
	memset(voice_rx, 0, sizeof(voice_rx));
	if (b->kind == DMR_BURST_VOICE_LC_HEADER || b->kind == DMR_BURST_TERMINATOR_LC) {
		bool header = b->kind == DMR_BURST_VOICE_LC_HEADER;
		rd[4][0x51] = header ? 0x12 : 0x22;
		dmr_lc_encode_full(b->lc, header ? DMR_RS_MASK_VOICE_HEADER : DMR_RS_MASK_TERMINATOR, rd[2]);
	} else if (b->kind == DMR_BURST_VOICE) {
		unsigned idx = b->v % 6u;
		rd[4][0x51] = (uint8_t)((idx + 1u) << 4 | (idx == 0));
		for (unsigned i = 0; i < sizeof(voice_rx); i++) {
			voice_rx[i] = (uint8_t)(b->v * 31u + i * 7u);
		}
		if (idx != 0) {
			tap_put((int)idx, b->lc);
		}
		if (idx == 5 && !lc_post_only) {
			memcpy(rd[2], b->lc, 9);
		}
	} else {
		if (lc_post_only) {
			memset(rd[2], 0xFF, 12);
		}
		rd[4][0x51] = 0x92;
	}
}

static bool post_access;	// the chip's late entry interrupt, at each burst F

static void repeater_slots(unsigned n, bool up)
{
	for (; n > 0; n--) {
		uint32_t tick = air.tick += 30000;
		bool first = false;	// after the search: its TC reads 0
		if (up && air.restarts != eng.st.rx_restarts) {
			air.search = eng.tx_state == 0;
		}
		air.restarts = eng.st.rx_restarts;
		if (up && air.search && !air.one_slot && (air.next & 0x40u) != 0) {
			// Joined in mid-voice, that is the next voice sync: up to 360 ms with one call, the slots not yet numbered
			air_burst_t b = { .kind = DMR_BURST_IDLE };
			if (air.burst != NULL) {
				b = air.burst((int)(air.slot & 1u) + 1, air.slot / 2u);
			}
			air.search = b.kind == DMR_BURST_VOICE && b.v % 6u != 0;
			if (air.search) {
				air.slot++;
				t_us = tick + 5000;
				board_task();
				if (!air.no_poll) {
					dmr_call_poll(t_us / 1000u);
				}
				continue;
			}
			first = true;
		}
		if (air.next == 0x80) {
			t_us = tick - 1500;
			hrc6000_dmr_isr_rftx(&eng);
		}
		unsigned slot = air.slot++;
		bool rx = (air.now & 0x40u) != 0;	// of the slot that ends at this tick
		air.before = air.ended;
		air.ended = air.now;
		air.now = air.next;
		uint8_t tc = (uint8_t)(slot & 1u), junk = (uint8_t)((slot * 7u >> 2) & 1u);
		bool tc_ok = rx && up && (air.before & 0x40u) != 0;
		if (air.one_slot) {
			tc_ok = false;
			junk = air.tc;
		}
		t_us = tick;
		uint32_t noise = tick / 30000u * 2654435761u;
		uint8_t cc = up ? 2 : (uint8_t)(noise >> 28);	// with no signal the color code is junk too
		if (no_voice() && eng.tx_state > 1 && air.sent <= 2) {
			cc = 0;
		}
		rd[4][0x52] = (uint8_t)(cc << 4 | (first ? 0 : tc_ok ? tc ^ no_voice() : junk) << 2);
		hrc6000_dmr_isr_timeslot(&eng);
		air.next = slot_ctl;
		if (air.now == 0x80) {
			int ts = (int)((slot + 1u) & 1u) + 1;
			air.sent_ts = air.sent == 0 || air.sent_ts == ts ? ts : -1;
			air.sent++;
		}
		if (rx && up && !(air.one_slot && (slot & 1u) != 0)) {
			air_burst_t b = { .kind = DMR_BURST_IDLE };
			if (air.burst != NULL) {
				b = air.burst(tc + 1, slot / 2u);
			}
			burst_put(&b);
			if (!no_voice() || b.kind != DMR_BURST_VOICE) {
				if (no_voice() && tc_ok) {
					rd[4][0x52] ^= 4;
				}
				t_us = tick + (b.kind == DMR_BURST_VOICE ? 3400 : 4300);
				rd[4][0x5F] = 0x01;
				rd[4][0x82] = post_access && b.kind == DMR_BURST_VOICE && b.v % 6u == 5u ? 0x18 : 0x08;
				hrc6000_dmr_isr_sys(&eng);
				rd[4][0x82] = 0;
				if (lc_post_only && b.kind == DMR_BURST_VOICE && b.v % 6u == 5u) {
					t_us += 9000;
					memcpy(rd[2], b.lc, 9);
					rd[4][0x82] = 0x10;
					hrc6000_dmr_isr_sys(&eng);
					rd[4][0x82] = 0;
				}
			}
		}
		if (rx && !up && air.ghosts) {
			rd[4][0x51] = (uint8_t)((noise >> 20) & 0xF0u);
			rd[4][0x5F] = 0x01;
			rd[4][0x82] = 0x08;
			t_us = tick + 3400;
			hrc6000_dmr_isr_sys(&eng);
			rd[4][0x82] = 0;
		}
		t_us = tick + 5000;
		board_task();
		if (!air.no_poll) {
			dmr_call_poll(t_us / 1000u);
		}
	}
}

static const uint8_t other_lc[9] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x09, 0x11, 0x22, 0x33 };	// TG 9 from 0x112233

static air_burst_t call_on(int ts, int on, unsigned frame)
{
	return ts == on ? (air_burst_t){ DMR_BURST_VOICE, frame, other_lc } : (air_burst_t){ .kind = DMR_BURST_IDLE };
}
static air_burst_t call_on_1(int ts, unsigned frame) { return call_on(ts, 1, frame); }
static air_burst_t call_on_2(int ts, unsigned frame) { return call_on(ts, 2, frame); }

static void test_long_over(void)
{
	for (int k = 0; k < 6; k++) {
		int ts = k % 2 + 1;
		bool monitor = k >= 4;		// the receiver isn't locked then
		repeater_channel(ts, monitor);
		if (k == 2 || k == 3) {
			air.burst = ts == 1 ? call_on_2 : call_on_1;
		}
		repeater_slots(40, true);
		CHECK(eng.lock_ts == (monitor ? 0 : ts));
		dmr_call_ptt(true);
		repeater_slots(1000, true);	// 30 s
		dmr_call_view_t st = *dmr_call_view();
		dmr_call_stats_t cs;
		dmr_call_get_stats(&cs);
		if (st.phase != DMR_CALL_PHASE_TX_VOICE || air.sent < 480 || air.sent_ts != ts || cs.tx_rpt_drops != 0) {
			printf("FAIL long over %d: phase %u error %u, %u bursts on TS%d, %u drops, %u heard\n", k, st.phase,
			       st.tx_error, air.sent, air.sent_ts, cs.tx_rpt_drops, cs.rx_in_tx);
			failures++;
		}
		repeater_slots(30, false);	// 0.9 s: the repeater is gone
		dmr_call_get_stats(&cs);
		CHECK(cs.tx_rpt_drops == 1 && dmr_call_view()->phase != DMR_CALL_PHASE_TX_VOICE);
		dmr_call_ptt(false);
		repeater_slots(60, false);
		dmr_call_stop();
		hrc6000_dmr_halt(&eng);
	}
}

// Overs of 3 s beside a call on the other slot, begun at every point of its superframe (its next burst with a sync comes
// up to 360 ms into the over): not taken for a repeater that dropped. One that does drop is found, although the chip goes
// on reporting voice, or never reports any
static void test_over_other_busy(void)
{
	const hrc_chip_t *c6000 = dev.chip;
	hrc_chip_t c5000 = *c6000;
	c5000.rx_voice_read = no_voice_read;
	c5000.rx_decode = no_decode;
	for (unsigned i = 0; i < 4 * 12; i++) {
		int ts = (int)(i & 1u) + 1;
		for (int cut = 0; cut <= 2; cut++) {	// the repeater stops: never, 1.5 s into the over, as it starts
			dev.chip = (i & 2u) != 0 ? &c5000 : c6000;
			repeater_channel(ts, false);
			air.ghosts = !no_voice();
			air.burst = ts == 1 ? call_on_2 : call_on_1;
			repeater_slots(40 + i / 4, true);
			dmr_call_ptt(true);
			while (air.sent < 3) {	// past a wake-up
				repeater_slots(1, true);
			}
			if (cut == 0) {
				repeater_slots(100, true);
			} else {
				repeater_slots(cut == 1 ? 50 : 1, true);
				repeater_slots(30, false);
			}
			dmr_call_stats_t cs;
			dmr_call_get_stats(&cs);
			CHECK(cs.tx_rpt_drops == (cut != 0));
			dmr_call_ptt(false);
			repeater_slots(60, false);
			dmr_call_stop();
			hrc6000_dmr_halt(&eng);
		}
	}
	dev.chip = c6000;
}

// A repeater channel left during a call on slot 2 for one with another talker, digital monitor on: joined at each point of
// the superframe, with up to three bursts still queued, and the old call's LC reported just after the receiver's restart, before
// or after the first two slots
static unsigned change_at;
static int change_ts;
static air_burst_t channel_change(int ts, unsigned frame)
{
	if (frame < change_at) {
		return ts == 2 ? (air_burst_t){ DMR_BURST_VOICE, frame, call_lc } : (air_burst_t){ .kind = DMR_BURST_IDLE };
	}
	return call_on(ts, change_ts, frame + 1);
}

static void test_channel_change(void)
{
	for (unsigned i = 0; i < 3 * 3 * 4 * 6; i++) {
		bool direct = i % 3 == 2;	// to a direct channel, a call with BS sync
		change_ts = direct ? 1 : (int)(i % 3) + 1;
		change_at = 40 + i / 36;
		repeater_channel(2, true);
		air.burst = channel_change;
		unsigned queued = i / 9 % 4;
		repeater_slots(2 * change_at - 2 * queued, true);
		air.no_poll = true;
		repeater_slots(2 * queued, true);
		air.no_poll = false;
		m_rx_restart();
		dmr_call_moved();
		dmr_call_config_t cfg;
		dmr_call_config_default(&cfg);
		cfg.own_id = 1234;
		cfg.cc = 2;
		cfg.ts = 1;
		cfg.rmo = !direct;
		cfg.listen.both_ts = true;
		cfg.talk_target.id = 9;
		dmr_call_configure(&cfg);
		air.one_slot = direct;
		unsigned late = i / 3 % 3;
		sk.frames = sk.begins = 0;
		if (late == 2) {
			memset(rd[2], 0xFF, 12);
			repeater_slots(2, true);
		}
		if (late != 0) {
			memcpy(rd[2], call_lc, 9);
			rd[4][0x82] = 0x10;
			hrc6000_dmr_isr_sys(&eng);
			rd[4][0x82] = 0;
		}
		repeater_slots(100, true);
		air.one_slot = false;
		uint32_t src = dmr_call_view()->caller.src;
		if (sk.begins != 1 || sk.frames < 60 || src != 0x112233) {
			printf("FAIL channel change at %u, %u queued, old LC %u, to %s%d: %u frames, %u calls, from %06X\n", change_at,
			       queued, late, direct ? "direct " : "TS", change_ts, sk.frames, sk.begins, (unsigned)src);
			failures++;
		}
		dmr_call_stop();
		hrc6000_dmr_halt(&eng);
	}
}

static unsigned joined_at;
static air_burst_t call_joined_1(int ts, unsigned frame) { return call_on(ts, 1, frame + joined_at); }
static air_burst_t call_joined_2(int ts, unsigned frame) { return call_on(ts, 2, frame + joined_at); }

// A repeater's call joined at each burst of its superframe, with digital monitor off, on, and turned on just after. Its
// first burst can come before the CACH numbers the slots, and its LC is given once: the numbered bursts are still its own
static void test_join_before_slot_number(void)
{
	lc_post_only = true;
	for (unsigned i = 0; i < 3 * 2 * 2 * 6; i++) {
		int ts = (int)(i & 1u) + 1;
		unsigned monitor = i / 24;
		joined_at = i / 4 % 6;
		dmr_call_config_t cfg;
		dmr_call_config_default(&cfg);
		cfg.own_id = 1234;
		cfg.cc = 2;
		cfg.ts = (uint8_t)ts;
		cfg.rmo = true;
		cfg.talk_target.id = 9;
		repeater_channel(ts, false);
		air.burst = ts == 1 ? call_joined_1 : call_joined_2;
		air.slot = i >> 1 & 1u;
		air.search = true;
		if (monitor == 2) {
			repeater_slots(3, true);
		}
		cfg.listen.both_ts = cfg.listen.any_cc = cfg.listen.hear_all = monitor != 0;
		dmr_call_configure(&cfg);
		repeater_slots(200, true);
		CHECK(sk.begins == 1 && sk.frames > 200);
		dmr_call_stop();
		hrc6000_dmr_halt(&eng);
	}
	lc_post_only = false;
}

// A header, two superframes from a different talker without a header, then back to the first.
// Both the chip's assembled LC and the tap carry the new voice LC at each F.
static void test_return_to_header(void)
{
	const uint8_t other[9] = { 0, 0, 0, 0, 0, 96, 0x23, 0x45, 0x68 };
	chip_t c = base;
	c.embedded[3] = c.embedded[4] = other;
	result_t r;
	sink_verbose = false;
	run_call(&c, &r);
	// The talk group changes at F of superframes 4 and 6. Only bursts 24 through 35 are for the other group.
	printf("  return to header: %u starts, %u frames, %u voice bursts\n", sk.begins, sk.frames, r.voice_events);
	CHECK(r.voice_events == 96 && sk.begins == 2 && sk.frames == 3 * (96 - 12));
	c.no_tap = true;
	run_call(&c, &r);
	sink_verbose = true;
	CHECK(r.voice_events == 96 && sk.begins == 2 && sk.frames == 3 * (96 - 12));
}

// A normal LC between two emergency indications must reach the call stack. Otherwise the second
// indication confirms the first as though they came in consecutive superframes (issue 1652).
static void test_emergency_confirmation(void)
{
	uint8_t emergency[DMR_LC_BYTES];
	chip_t c = base;
	result_t r;

	memcpy(emergency, call_lc, sizeof(emergency));
	emergency[2] |= DMR_SVC_EMERGENCY;
	c.embedded[3] = c.embedded[5] = emergency;
	sink_verbose = false;
	run_call(&c, &r);
	printf("  separated indications: %u emergencies\n", (unsigned)r.cs.rx_emergency_calls);
	CHECK(r.voice_events == 96 && r.cs.rx_emergency_calls == 0 && sk.frames == 288);

	c.embedded[5] = NULL;
	c.embedded[4] = emergency;
	run_call(&c, &r);
	printf("  consecutive indications: %u emergencies\n", (unsigned)r.cs.rx_emergency_calls);
	CHECK(r.voice_events == 96 && r.cs.rx_emergency_calls == 1 && sk.frames == 288);
	sink_verbose = true;
}

// A header repaired by the call stack did not establish the raw group read from the chip.
// The first F has the right identity, the second repeats the damaged header and the rest are good.
static void test_damaged_header_copy(void)
{
	chip_t c = base;
	c.bad_header_copy = true;
	result_t r;
	sink_verbose = false;
	run_call(&c, &r);
	sink_verbose = true;
	printf("  damaged header copy: %u starts, %u frames, %u voice bursts\n", sk.begins, sk.frames, r.voice_events);
	CHECK(r.voice_events == 96 && sk.begins == 1 && sk.frames == 288 && sk.in_order);
}

// Issue 2441: the chip accepted the header, but its copy reads TG 96 from 873 and fails full LC
// decoding. The assembled LC still reads 96. B-E independently give TG 100 from 1001 each time.
static void test_damaged_group(void)
{
	const uint8_t header[12] = { 0, 0, 0, 0, 0, 96, 0, 3, 0x69, 0x73, 0x1C, 0x3B };
	const uint8_t wrong[9] = { 0, 0, 0, 0, 0, 96, 0, 3, 0xE9 };
	const uint8_t good[9] = { 0, 0, 0, 0, 0, 100, 0, 3, 0xE9 };
	chip_t c = base;
	result_t r;

	c.header = header;
	c.tap = good;
	for (unsigned i = 0; i < 16; ++i)
		c.embedded[i] = wrong;
	c.target = 100;
	run_call(&c, &r);
	printf("  damaged group: %u starts, %u frames from burst %u\n", sk.begins, sk.frames, sk.first_burst);
	// Two matching tap LCs name the call at the second F. All frames from there on are in order.
	CHECK(r.voice_events == 96 && sk.begins == 1 && sk.first_burst == 12 && sk.frames == 255 && sk.in_order);
	c.target = 96;
	run_call(&c, &r);
	CHECK(r.voice_events == 96 && sk.begins == 0 && sk.frames == 0);
}

// A caller ID that changes only in the chip's assembled LC must not restart the voice decoder.
// When the same changes are on the air too, each new talker must still start a call.
static void test_caller_change(void)
{
	const uint8_t other[9] = { 0, 0, 0, 0, 0, 9, 0x23, 0x45, 0x65 };
	chip_t c = base;
	result_t r;

	for (unsigned i = 1; i < 16; i += 2)
		c.embedded[i] = other;
	c.tap = call_lc;
	run_call(&c, &r);
	printf("  steady caller: %u starts, %u frames\n", sk.begins, sk.frames);
	CHECK(r.voice_events == 96 && sk.begins == 1 && sk.frames == 288 && sk.in_order);
	c.tap = NULL;
	run_call(&c, &r);
	CHECK(r.voice_events == 96 && sk.begins == 16 && sk.frames == 288 && sk.in_order);
}

int main(void)
{
	hrc6000_attach(&dev, &bus);
	test_damaged_group();
	test_caller_change();
	test_damaged_header_copy();
	test_return_to_header();
	test_emergency_confirmation();
	test_clean_chain();
	test_burst_a_cc();
	test_batched_delivery();
	test_lone_voice_sync();
	test_same_call_again();
	test_voice_lost();
	test_late_reports();
	test_late_entry();
	test_monitor_slot_change();
	test_rx_call_ended();
	test_short_lc();
	test_long_over();
	test_over_other_busy();
	test_channel_change();
	test_join_before_slot_number();
	if (failures) {
		printf("# dmrRxChainTest: %d FAILED\n", failures);
		return 1;
	}
	printf("# dmrRxChainTest: PASSED\n");
	return 0;
}
