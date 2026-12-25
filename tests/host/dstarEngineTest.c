// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The D-STAR engine (core/dstar/dstar_engine.c) and the air interface session under it: two engines on two made-up
// providers whose transmit queues feed each other's receivers a chunk at a time. A transmission from one is heard by
// the other with its header, its message and its voice in order; an encoder that stalls is covered with silence and
// never underruns the air; a late entry gets its header from the slow data; an inverted signal; a key-up with no
// voice; a hole in the symbols; a data transmission shown, not played; an abort. Then a transmission through the soft
// modem's transmitter (the Gaussian pulse) and a modeled discriminator tap into the soft modem's receiver, with
// noise, to where it breaks.
// Voice frames are made-up 72-bit patterns.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dstar/dstar_engine.h"
#include "air/air_syms.h"
#include "air/air_softmodem.h"

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t rng_state = 0xBADC0DE;
static uint32_t rng(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 17;
	rng_state ^= rng_state << 5;
	return rng_state;
}

// ── Two providers, each other's far end. A chunk is 30 ms of symbols ──
#define CHUNK_MAX	144
#define DEPTH		4
typedef struct {
	air_event_cb_t cb;
	void *ctx;
	bool open, on, begun_ev;
	uint16_t chunk;
	air_tx_chunk_t q[DEPTH];
	uint8_t qn;
	uint32_t underruns, sent_syms, now_us;
} prov_t;
static prov_t prov[2];
static bool link_invert;	// the far end hears every symbol's sign turned
static bool link_deaf;		// the far end hears nothing of the transmission (its receiver comes on late)
static bool link_gap;		// the next chunk delivered says symbols were lost before it
static bool link_hard;		// chunks carry no soft values
// What the transmitter put on air, for the soft modem test
static uint8_t *tap_syms;
static uint32_t tap_n, tap_max;

static void ev(prov_t *p, uint8_t kind, const air_chunk_t *c)
{
	air_event_t e = { .kind = kind, .t_us = p->now_us, .chunk = c };

	if (p->cb)
		p->cb(&e, p->ctx);
}

static void deliver(prov_t *to, const uint8_t *syms, uint16_t n)
{
	int8_t soft[CHUNK_MAX];
	uint8_t hard[CHUNK_MAX / 4];
	air_chunk_t c = { .t_us = to->now_us, .nsyms = n, .sync_at = -1, .hard = hard, .soft = link_hard ? NULL : soft };

	for (uint16_t i = 0; i < n; i++) {
		int8_t lv = air_sym_level(air_sym_get(syms, i));

		if (link_invert)
			lv = (int8_t)-lv;
		soft[i] = (int8_t)(32 * lv);
		air_sym_put(hard, i, lv > 0 ? 1u : 3u);
	}
	if (link_gap) {
		c.flags |= AIR_CHUNK_GAP;
		link_gap = false;
	}
	if (to->open && !to->on)
		ev(to, AIR_EV_RX, &c);
}

static void step(uint8_t i)
{
	prov_t *p = &prov[i], *far = &prov[i ^ 1];

	p->now_us += 30000;
	if (!p->on) {
		if (!far->on) {
			uint8_t noise[CHUNK_MAX / 4];

			for (uint8_t k = 0; k < sizeof(noise); k++)
				noise[k] = (uint8_t)(rng() | 0x55u);	// two levels: 01 and 11
			deliver(p, noise, p->chunk);
		}
		return;
	}
	if (!p->begun_ev) {
		p->begun_ev = true;
		ev(p, AIR_EV_TX_STARTED, NULL);
	}
	if (!p->qn) {
		uint8_t idle[CHUNK_MAX / 4];

		memset(idle, 0x77, sizeof(idle));
		p->underruns++;
		if (!link_deaf)
			deliver(far, idle, p->chunk);
		ev(p, AIR_EV_TX_UNDERRUN, NULL);
		return;
	}
	air_tx_chunk_t c = p->q[0];

	memmove(p->q, p->q + 1, (size_t)(--p->qn) * sizeof(c));
	p->sent_syms += c.nsyms;
	for (uint16_t k = 0; tap_syms && k < c.nsyms && tap_n < tap_max; k++)
		tap_syms[tap_n++] = air_sym_get(c.syms, k);
	if (!link_deaf)
		deliver(far, c.syms, c.nsyms);
	if (c.flags & AIR_TX_LAST) {
		p->on = false;
		ev(p, AIR_EV_TX_DONE, NULL);
	} else {
		ev(p, AIR_EV_TX_SPACE, NULL);
	}
}

static uint32_t p_fit(const air_profile_t *pr)
{
	return pr->sym_rate == 4800 && pr->levels == 2 ? AIR_FIT_RX | AIR_FIT_TX | AIR_FIT_SOFT : 0;
}
static bool p_open(uint8_t i, const air_profile_t *pr, air_event_cb_t cb, void *ctx)
{
	memset(&prov[i], 0, sizeof(prov[i]));
	prov[i].cb = cb;
	prov[i].ctx = ctx;
	prov[i].open = true;
	prov[i].chunk = (uint16_t)(pr->sym_rate * 3 / 100);
	return true;
}
static void p_close(uint8_t i) { prov[i].open = prov[i].on = false; prov[i].cb = NULL; }
static bool p_begin(uint8_t i) { if (!prov[i].qn) return false; prov[i].on = true; prov[i].begun_ev = false; return true; }
static bool p_queue(uint8_t i, const air_tx_chunk_t *c)
{
	if (prov[i].qn == DEPTH)
		return false;
	prov[i].q[prov[i].qn++] = *c;
	return true;
}
static void p_end(uint8_t i) { if (prov[i].qn) prov[i].q[prov[i].qn - 1].flags |= AIR_TX_LAST; }
static void p_abort(uint8_t i) { prov[i].qn = 0; prov[i].on = false; ev(&prov[i], AIR_EV_TX_DONE, NULL); }

#define PROVIDER(i) \
	static bool open##i(const air_profile_t *pr, air_event_cb_t cb, void *ctx) { return p_open(i, pr, cb, ctx); } \
	static void close##i(void) { p_close(i); } \
	static void restart##i(void) { } \
	static bool begin##i(void) { return p_begin(i); } \
	static bool queue##i(const air_tx_chunk_t *c) { return p_queue(i, c); } \
	static uint8_t space##i(void) { return (uint8_t)(DEPTH - prov[i].qn); } \
	static void end##i(void) { p_end(i); } \
	static void abort##i(void) { p_abort(i); } \
	static uint32_t now##i(void) { return prov[i].now_us; } \
	static hal_air_t air##i = { p_fit, open##i, close##i, restart##i, begin##i, queue##i, space##i, end##i, abort##i, \
				    now##i, NULL, NULL, NULL, NULL, NULL, NULL, 144, DEPTH, 60, 100 };
PROVIDER(0)
PROVIDER(1)

// ── The two radios ──
#define VMAX	400
typedef struct {
	dstar_engine_t e;
	uint8_t starts, updates, ends;
	dstar_call_t call;
	uint8_t voice[VMAX][DSTAR_VOICE_BYTES];
	uint16_t nvoice;
	uint16_t enc_made, enc_taken;
} radio_t;
static radio_t r[2];

// Voice frame n of a transmission: a pattern that tells the frames apart and their order
static void vframe(uint16_t n, uint8_t v[DSTAR_VOICE_BYTES])
{
	for (uint8_t k = 0; k < DSTAR_VOICE_BYTES; k++)
		v[k] = (uint8_t)(n * 7u + k * 31u + (n >> 3));
}

static void h_start(const dstar_call_t *c, void *ctx) { radio_t *x = ctx; x->starts++; x->call = *c; }
static void h_update(const dstar_call_t *c, void *ctx) { radio_t *x = ctx; x->updates++; x->call = *c; }
static void h_end(void *ctx) { radio_t *x = ctx; x->ends++; }
static void h_voice(const uint8_t v[DSTAR_VOICE_BYTES], void *ctx)
{
	radio_t *x = ctx;

	if (x->nvoice < VMAX)
		memcpy(x->voice[x->nvoice++], v, DSTAR_VOICE_BYTES);
}
static bool h_tx_voice(uint8_t v[DSTAR_VOICE_BYTES], void *ctx)
{
	radio_t *x = ctx;

	if (x->enc_taken == x->enc_made)
		return false;
	vframe(x->enc_taken++, v);
	return true;
}
static const dstar_engine_hooks_t hooks = { h_start, h_update, h_voice, h_end, h_tx_voice };

static void cfg_of(dstar_engine_cfg_t *c, uint8_t flag1, const char *msg)
{
	memset(c, 0, sizeof *c);
	dstar_header_set(&c->tx, flag1, "Q0RPT  G", "Q0RPT  B", "CQCQCQ", "Q0TST", "D74");
	if (msg) {
		memset(c->msg, ' ', sizeof c->msg);
		memcpy(c->msg, msg, strlen(msg));
		c->has_msg = true;
	}
}

static void radios(uint8_t flag1, const char *msg)
{
	dstar_engine_cfg_t c;

	memset(r, 0, sizeof r);
	link_invert = link_deaf = link_gap = link_hard = false;
	cfg_of(&c, flag1, msg);
	CHECK(dstar_engine_begin(&r[0].e, &air0, &c, &hooks, &r[0]), "begin 0");
	CHECK(dstar_engine_begin(&r[1].e, &air1, &c, &hooks, &r[1]), "begin 1");
}

static void radios_end(void)
{
	dstar_engine_end(&r[0].e);
	dstar_engine_end(&r[1].e);
}

// Both ends for n chunks; the transmitter's encoder makes a frame every 20 ms from enc_from on (1.5 frames a chunk)
static uint32_t enc_acc;
static bool enc_on;
static void run(uint16_t n)
{
	for (uint16_t i = 0; i < n; i++) {
		if (enc_on) {
			enc_acc += 3;
			while (enc_acc >= 2) {
				enc_acc -= 2;
				r[0].enc_made++;
			}
		}
		step(0);
		step(1);
	}
}

static bool key(void)
{
	if (!dstar_engine_tx_prepare(&r[0].e))
		return false;
	return dstar_engine_tx_go(&r[0].e);
}

// Run until the transmission is off the air
static void finish(void)
{
	enc_on = false;
	dstar_engine_tx_stop(&r[0].e);
	for (uint16_t i = 0; i < 200 && dstar_engine_tx_state(&r[0].e) != AIR_TX_DONE; i++)
		run(1);
	CHECK(dstar_engine_tx_state(&r[0].e) == AIR_TX_DONE, "the transmission ends");
	dstar_engine_tx_clear(&r[0].e);
	run(2);
}

static bool field_is(const char *f, const char *want, size_t n)
{
	char b[DSTAR_MSG_LEN + 1];

	memset(b, ' ', n);
	memcpy(b, want, strlen(want));
	return memcmp(f, b, n) == 0;
}

// The voice heard is the transmitter's frames in order from frame `from` on, with at most `filler` silence frames among
// them (the encoder was behind). Returns the frames matched
static uint16_t voice_in_order(const radio_t *x, uint16_t from, uint16_t *filler)
{
	uint16_t at = from, ok = 0;

	*filler = 0;
	for (uint16_t i = 0; i < x->nvoice; i++) {
		uint8_t v[DSTAR_VOICE_BYTES];

		vframe(at, v);
		if (memcmp(x->voice[i], v, DSTAR_VOICE_BYTES) == 0) {
			at++;
			ok++;
		} else if (memcmp(x->voice[i], dstar_voice_silence, DSTAR_VOICE_BYTES) == 0) {
			(*filler)++;
		} else {
			return ok;
		}
	}
	return ok;
}

static void test_call(void)
{
	dstar_engine_view_t v;
	uint16_t filler, ok;

	printf("a transmission, heard whole\n");
	radios(DSTAR_FLAG1_REPEATER, "Hello from the test");
	run(20);
	CHECK(r[1].starts == 0 && r[0].starts == 0, "noise starts nothing (%u %u)", r[0].starts, r[1].starts);
	enc_on = true;
	enc_acc = 0;
	CHECK(key(), "key");
	run(100);		// 3 s
	finish();
	CHECK(r[1].starts == 1 && r[1].ends == 1, "one transmission heard: starts %u ends %u", r[1].starts, r[1].ends);
	CHECK(r[1].call.has_header && !r[1].call.from_slow, "its header came coded");
	CHECK(field_is(r[1].call.h.my, "Q0TST", 8) && field_is(r[1].call.h.suffix, "D74", 4), "MY");
	CHECK(field_is(r[1].call.h.ur, "CQCQCQ", 8) && field_is(r[1].call.h.rpt1, "Q0RPT  B", 8) &&
	      field_is(r[1].call.h.rpt2, "Q0RPT  G", 8), "UR, RPT1, RPT2");
	CHECK(r[1].call.h.flag[0] == DSTAR_FLAG1_REPEATER, "flag 1 %02X", r[1].call.h.flag[0]);
	CHECK(r[1].call.has_msg && field_is(r[1].call.msg, "Hello from the test", DSTAR_MSG_LEN), "the message");
	ok = voice_in_order(&r[1], 0, &filler);
	CHECK(ok + filler == r[1].nvoice && ok == r[0].enc_taken && ok > 130, "voice in order: %u of %u, %u silence, %u encoded",
	      ok, r[1].nvoice, filler, r[0].enc_taken);
	CHECK(prov[0].underruns == 0, "the air never ran dry (%u)", prov[0].underruns);
	dstar_engine_view(&r[1].e, &v);
	CHECK(!v.rx_active && v.rx_calls == 1 && v.rx.has_header && field_is(v.rx.h.my, "Q0TST", 8),
	      "the view keeps the last transmission heard");
	dstar_engine_view(&r[0].e, &v);
	CHECK(v.tx_calls == 1 && v.tx == AIR_TX_IDLE, "the sender's view");
	CHECK(r[0].starts == 0, "the sender hears nothing of its own");
	// The same again: a second transmission starts clean
	enc_on = true;
	CHECK(key(), "key again");
	run(40);
	finish();
	CHECK(r[1].starts == 2 && r[1].ends == 2, "a second one: starts %u ends %u", r[1].starts, r[1].ends);
	radios_end();
}

static void test_stall(void)
{
	uint16_t filler, ok;
	dstar_engine_view_t v;

	printf("an encoder that stalls\n");
	radios(0, NULL);
	enc_on = true;
	enc_acc = 0;
	CHECK(key(), "key");
	run(30);
	enc_on = false;		// 300 ms with no frames
	run(10);
	enc_on = true;
	run(30);
	finish();
	ok = voice_in_order(&r[1], 0, &filler);
	dstar_engine_view(&r[0].e, &v);
	// (15 frames stayed away; what was queued ahead of the air covers the first of them)
	CHECK(ok + filler == r[1].nvoice && filler >= 4 && filler <= 15, "silence covers the stall: %u frames, %u silence",
	      ok, filler);
	CHECK(v.tx_filler == filler, "the filler is counted (%u, heard %u)", (unsigned)v.tx_filler, filler);
	CHECK(prov[0].underruns == 0, "the air never ran dry (%u)", prov[0].underruns);
	CHECK(!r[1].call.has_msg, "no message sent, none heard");
	radios_end();
}

static void test_late(void)
{
	uint16_t filler, ok;

	printf("late entry\n");
	radios(DSTAR_FLAG1_REPEATER, "Late entry message");
	enc_on = true;
	enc_acc = 0;
	link_deaf = true;
	CHECK(key(), "key");
	run(20);		// the header and the first frames go unheard
	link_deaf = false;
	run(100);
	finish();
	CHECK(r[1].starts == 1 && r[1].ends == 1, "heard from the middle: starts %u ends %u", r[1].starts, r[1].ends);
	CHECK(r[1].call.has_header && r[1].call.from_slow && field_is(r[1].call.h.my, "Q0TST", 8),
	      "the header came from the slow data");
	CHECK(r[1].call.has_msg && field_is(r[1].call.msg, "Late entry message", DSTAR_MSG_LEN), "the message");
	CHECK(r[1].nvoice > 100, "voice plays (%u frames)", r[1].nvoice);
	// The first frame heard is some frame of the transmission; from there they are in order
	ok = 0;
	for (uint16_t from = 0; from < 60 && ok == 0; from++)
		ok = voice_in_order(&r[1], from, &filler);
	CHECK(ok == r[1].nvoice, "in order from where it entered (%u of %u)", ok, r[1].nvoice);
	CHECK(r[1].e.rx.late_entries == 1, "counted as a late entry");
	radios_end();
}

static void test_invert(void)
{
	uint16_t filler, ok;

	printf("an inverted signal, and hard symbols only\n");
	for (uint8_t pass = 0; pass < 2; pass++) {
		radios(0, "Inverted");
		link_invert = pass == 0;
		link_hard = pass == 1;
		enc_on = true;
		enc_acc = 0;
		CHECK(key(), "key");
		run(50);
		finish();
		ok = voice_in_order(&r[1], 0, &filler);
		CHECK(r[1].starts == 1 && r[1].ends == 1 && r[1].call.has_header && !r[1].call.from_slow, "pass %u: heard", pass);
		CHECK(ok + filler == r[1].nvoice && ok == r[0].enc_taken, "pass %u: voice in order (%u)", pass, ok);
		radios_end();
	}
}

static void test_kerchunk(void)
{
	printf("a key-up with no voice\n");
	radios(0, NULL);
	CHECK(key(), "key");
	dstar_engine_tx_stop(&r[0].e);	// let go before the header is out
	for (uint16_t i = 0; i < 100 && dstar_engine_tx_state(&r[0].e) != AIR_TX_DONE; i++)
		run(1);
	CHECK(dstar_engine_tx_state(&r[0].e) == AIR_TX_DONE, "it ends by itself");
	dstar_engine_tx_clear(&r[0].e);
	run(2);
	CHECK(r[1].starts == 1 && r[1].ends == 1 && r[1].call.has_header, "the header is heard, and the end: %u %u",
	      r[1].starts, r[1].ends);
	CHECK(r[1].nvoice <= 1, "no voice to speak of (%u)", r[1].nvoice);
	CHECK(prov[0].sent_syms >= DSTAR_TX_PREAMBLE + DSTAR_FRAME_SYNC_BITS + DSTAR_HEADER_BITS + DSTAR_END_BITS,
	      "preamble, sync, header and end pattern went out (%u symbols)", (unsigned)prov[0].sent_syms);
	// After its transmission the sender takes no late entry and no start of the other polarity for a while (its own
	// tail from a repeater), by the provider's clock: on a channel gone quiet, with no symbols, the holds still end
	CHECK(r[0].e.rx.late_hold != 0 && r[0].e.rx.inv_hold != 0 && r[0].e.own_recent, "holds after a transmission: %u %u",
	      r[0].e.rx.late_hold, r[0].e.rx.inv_hold);
	CHECK(r[1].e.rx.late_hold == 0 && r[1].e.rx.inv_hold == 0, "no hold at the receiver");
	{
		static const uint8_t quiet[4];

		// a chunk whose symbols were received before the transmission was cleared (a provider hands them on late)
		prov[0].now_us -= 50000u;
		deliver(&prov[0], quiet, 16);
		CHECK(r[0].e.rx.late_hold != 0 && r[0].e.rx.inv_hold != 0 && r[0].e.own_recent, "holds after an early chunk");
		prov[0].now_us += 2050000u;
		deliver(&prov[0], quiet, 16);
	}
	CHECK(r[0].e.rx.late_hold == 0 && r[0].e.rx.inv_hold == 0 && !r[0].e.own_recent, "holds 2 s later: %u %u",
	      r[0].e.rx.late_hold, r[0].e.rx.inv_hold);
	radios_end();
}

static void test_hold_clock_round(void)
{
	static const uint8_t quiet[4];

	printf("the holds after a transmission, on a channel quiet for more than half the clock's period\n");
	radios(0, NULL);
	CHECK(key(), "key");
	dstar_engine_tx_stop(&r[0].e);
	for (uint16_t i = 0; i < 100 && dstar_engine_tx_state(&r[0].e) != AIR_TX_DONE; i++)
		run(1);
	dstar_engine_tx_clear(&r[0].e);
	CHECK(r[0].e.rx.late_hold != 0 && r[0].e.rx.inv_hold != 0 && r[0].e.own_recent, "holds after a transmission");
	// No symbols for 40 minutes (a squelched channel): the 32-bit microsecond clock is past half its 71.6 minutes, and
	// the first chunk's time reads as before the transmission's end
	prov[0].now_us += 2400000000u;
	deliver(&prov[0], quiet, 16);
	CHECK(r[0].e.rx.late_hold == 0 && r[0].e.rx.inv_hold == 0 && !r[0].e.own_recent, "holds 40 minutes later: %u %u",
	      r[0].e.rx.late_hold, r[0].e.rx.inv_hold);
	radios_end();
}

static void test_gap(void)
{
	printf("a hole in the symbols\n");
	radios(0, NULL);
	enc_on = true;
	enc_acc = 0;
	CHECK(key(), "key");
	run(40);
	CHECK(r[1].starts == 1 && r[1].ends == 0, "in a transmission");
	link_gap = true;
	run(1);
	CHECK(r[1].ends == 1 && r[1].e.gaps == 1, "the hole ends it (%u, %u gaps)", r[1].ends, (unsigned)r[1].e.gaps);
	run(60);		// picked up again at the next resync pattern, confirmed at the one after
	CHECK(r[1].starts == 2, "entered again late (%u)", r[1].starts);
	finish();
	CHECK(r[1].ends == 2, "and ended");
	radios_end();
}

static void test_data(void)
{
	dstar_engine_view_t v;

	printf("a data transmission\n");
	radios(DSTAR_FLAG1_DATA, NULL);
	enc_on = true;
	enc_acc = 0;
	CHECK(key(), "key");
	run(30);
	dstar_engine_view(&r[1].e, &v);
	CHECK(v.rx_active && !v.rx_played && v.rx.has_header, "shown, not played");
	CHECK(r[1].starts == 0 && r[1].nvoice == 0, "no voice handed on");
	finish();
	dstar_engine_view(&r[1].e, &v);
	CHECK(!v.rx_active && r[1].ends == 0, "ended without an end hook (it never started for the sink)");
	radios_end();
}

static void test_refusals(void)
{
	dstar_engine_cfg_t c;

	printf("refusals and an abort\n");
	radios(0, NULL);
	cfg_of(&c, 0, NULL);
	c.tx_inhibit = true;
	dstar_engine_set(&r[0].e, &c);
	CHECK(!dstar_engine_tx_prepare(&r[0].e), "no callsign: refused");
	c.tx_inhibit = false;
	dstar_engine_set(&r[0].e, &c);
	enc_on = true;
	CHECK(key(), "key");
	run(30);
	dstar_engine_tx_abort(&r[0].e);
	CHECK(dstar_engine_tx_state(&r[0].e) == AIR_TX_DONE, "aborted at once");
	dstar_engine_tx_clear(&r[0].e);
	enc_on = false;
	run(80);		// no end pattern: lost after three resync patterns stayed away... noise comes instead
	CHECK(r[1].starts == 1 && r[1].ends == 1, "the far end loses it: %u %u", r[1].starts, r[1].ends);
	radios_end();
	CHECK(dstar_engine_fit(NULL) == 0, "no provider: no fit");
}

// ── Through the soft modem: symbols -> samples (Gaussian pulse) -> a discriminator tap with noise -> symbols ──
static double gauss(void)
{
	double u1 = (rng() + 1.0) / 4294967297.0, u2 = rng() / 4294967296.0;

	return sqrt(-2 * log(u1)) * cos(2 * M_PI * u2);
}

static bool bb_start(void) { return true; }
static uint16_t bb_write(const int16_t *b, uint16_t n) { (void)b; return n; }
static void bb_stop(void) { }
static uint16_t bb_read(int16_t *b, uint16_t max) { (void)b; (void)max; return 0; }
#define TAP_HZ		24000u
#define TAP_CPK		4000u
static const hal_baseband_t bb = {
	.rx_rate_hz = TAP_HZ, .rx_channels = 1, .rx_lo_hz = 20, .rx_hi_hz = 3000, .rx_counts_per_khz = 0,
	.rx_start = bb_start, .rx_read = bb_read, .rx_stop = bb_stop,
	.tx_rate_hz = TAP_HZ, .tx_lo_hz = 20, .tx_hi_hz = 3000, .tx_counts_per_khz = TAP_CPK,
	.tx_start = bb_start, .tx_write = bb_write, .tx_stop = bb_stop,
};

static air_session_t *sm_session;
static void sm_out(const air_chunk_t *c, void *ctx)
{
	(void)ctx;
	air_framer_rx(&sm_session->fr, c);
}

static void test_softmodem(void)
{
	static uint8_t syms[40000];
	static int16_t pcm[40000 * 5 + TAP_HZ * 2];
	static const double sigmas[] = { 0, 400, 800, 1200, 1600, 2000 };
	air_softmodem_tx_t txm;
	uint16_t filler, ok;
	uint32_t nsyms, n;

	printf("through the soft modem (Gaussian BT 0.5 out, a %u Hz tap with noise in)\n", TAP_HZ);
	CHECK(air_softmodem_tx_fit(&dstar_air_mode.profile, &bb) == AIR_FIT_TX, "the transmitter has D-STAR's pulse");
	CHECK(air_softmodem_rx_fit(&dstar_air_mode.profile, &bb) == (AIR_FIT_RX | AIR_FIT_SOFT), "the receiver takes two levels");
	// One transmission's symbols, as the provider got them
	radios(DSTAR_FLAG1_REPEATER, "Soft modem");
	tap_syms = syms;
	tap_n = 0;
	tap_max = sizeof syms;
	link_deaf = true;
	enc_on = true;
	enc_acc = 0;
	CHECK(key(), "key");
	run(100);
	finish();
	tap_syms = NULL;
	nsyms = tap_n;
	radios_end();
	CHECK(nsyms > 14000, "3 s of symbols (%u)", (unsigned)nsyms);

	for (unsigned si = 0; si < sizeof sigmas / sizeof sigmas[0]; si++) {
		air_softmodem_t m;
		dstar_engine_cfg_t c;
		double peak = 0;

		// Noise, the transmission at +-1.2 kHz with an offset, noise
		n = 0;
		for (uint32_t j = 0; j < TAP_HZ; j++)
			pcm[n++] = (int16_t)lround(300 + 5000 * gauss());
		CHECK(air_softmodem_tx_open(&txm, &dstar_air_mode.profile, &bb), "tx open");
		for (uint32_t k = 0; k < nsyms + air_softmodem_tx_tail(&txm); k++) {
			int16_t out[10];
			uint8_t sps = air_softmodem_tx_sym(&txm, k < nsyms ? syms[k] : AIR_SOFTMODEM_TX_NONE, out);

			for (uint8_t j = 0; j < sps; j++) {
				if (fabs((double)out[j]) > peak)
					peak = fabs((double)out[j]);
				pcm[n++] = (int16_t)lround(out[j] + 300 + sigmas[si] * gauss());
			}
		}
		for (uint32_t j = 0; j < TAP_HZ / 2; j++)
			pcm[n++] = (int16_t)lround(300 + 5000 * gauss());
		if (si == 0) {
			// A long run of one value sits at the deviation: 1.2 kHz, TAP_CPK counts a kHz
			CHECK(peak > TAP_CPK * 1.2 * 0.95 && peak < TAP_CPK * 1.2 * 1.1, "peak deviation %.0f counts", peak);
		}

		memset(r, 0, sizeof r);
		cfg_of(&c, 0, NULL);
		CHECK(dstar_engine_begin(&r[1].e, &air1, &c, &hooks, &r[1]), "begin");
		sm_session = &r[1].e.av.session;
		CHECK(air_softmodem_rx_open(&m, &dstar_air_mode.profile, TAP_HZ, 0, 0, sm_out, NULL), "rx open");
		for (uint32_t from = 0; from < n; from += 256)
			air_softmodem_rx(&m, pcm + from, (uint16_t)(n - from < 256 ? n - from : 256), from * (1000000u / TAP_HZ));
		ok = voice_in_order(&r[1], 0, &filler);
		printf("    noise %4.0f counts (signal %u): header %s%s, corrected %u, voice %u frames in order of %u heard, "
		       "ends %u, resyncs %u missed %u\n", sigmas[si], (unsigned)(TAP_CPK * 12 / 10),
		       r[1].call.has_header ? "yes" : "no", r[1].call.from_slow ? " (slow data)" : "",
		       r[1].e.rx.last_corrected, ok, r[1].nvoice, r[1].ends, (unsigned)r[1].e.rx.syncs,
		       (unsigned)r[1].e.rx.sync_misses);
		if (sigmas[si] <= 400) {
			// Clean, and at 20 dB: the coded header, every frame bit for bit, the end pattern
			CHECK(r[1].starts == 1 && r[1].ends == 1 && r[1].call.has_header && !r[1].call.from_slow,
			      "noise %.0f: heard whole", sigmas[si]);
			CHECK(field_is(r[1].call.h.my, "Q0TST", 8) && r[1].call.has_msg &&
			      field_is(r[1].call.msg, "Soft modem", DSTAR_MSG_LEN), "noise %.0f: header and message", sigmas[si]);
			CHECK(ok + filler == r[1].nvoice && ok > 130, "noise %.0f: voice bit for bit (%u of %u)", sigmas[si], ok,
			      r[1].nvoice);
			CHECK(r[1].e.rx.ends == 1 && r[1].e.rx.losts == 0, "noise %.0f: ended by its end pattern", sigmas[si]);
		} else if (sigmas[si] <= 1200) {
			// Down to 12 dB: the header's code holds and the transmission is followed to its end
			CHECK(r[1].starts >= 1 && r[1].call.has_header, "noise %.0f: header", sigmas[si]);
			CHECK(r[1].nvoice > 120, "noise %.0f: followed (%u frames)", sigmas[si], r[1].nvoice);
		}
		dstar_engine_end(&r[1].e);
	}
}

int main(void)
{
	test_call();
	test_stall();
	test_late();
	test_invert();
	test_kerchunk();
	test_hold_clock_round();
	test_gap();
	test_data();
	test_refusals();
	test_softmodem();
	printf("%d checks, %d failures\n", checks, failures);
	return failures ? 1 : 0;
}
