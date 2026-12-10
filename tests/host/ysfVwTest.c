// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// YSF's VW voice (core/fec/voice_fr.c, core/ysf with CONFIG_YSF_VW): the full-rate frame and CSD3 against the vectors of
// docs/spec/ysf-air.md 12, a call through the framer into the call layer, the frame order when a FICH is lost, late
// entry, and the engine's choice of what it plays.
#include <stdio.h>
#include <string.h>

#include "air/air_syms.h"
#include "ysf/ysf_engine.h"

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void hex(const char *s, uint8_t *out, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		unsigned v;

		sscanf(s + 2 * i, "%2x", &v);
		out[i] = (uint8_t)v;
	}
}

// 15 spaces and "ABCDE"
static const char *csd3_ref =
	"df2363cd11607f1c859da85aba435f1014be7c5ff77fb821fbf2c63dc0ab84251e4439641373c273fbd5891330";

static void testFrame(void)
{
	static const char *const in[2] = { "101112131415161718191a", "5a3c96f00f69c3a5817e42" };
	static const char *const air[2] = { "4e60b648e04434367ee14e3a7f97bbdd8ce9", "0b8114f8cc43667db22fb6de15e4818b147d" };
	uint8_t v[FEC_VOICE_FR_BYTES], a[FEC_VOICE_FR_AIR_BYTES], got[FEC_VOICE_FR_AIR_BYTES], out[FEC_VOICE_FR_BYTES];

	for (int k = 0; k < 2; k++) {
		hex(in[k], v, sizeof v);
		hex(air[k], a, sizeof a);
		fec_voice_fr_put(got, v);
		CHECK(!memcmp(got, a, sizeof a), "voice %d coded as the vector", k);
		CHECK(fec_voice_fr_get(a, out) == 0 && !memcmp(out, v, sizeof v), "voice %d read back", k);
		// Any one bit on air wrong: corrected, but for the last word's seven, which have no code
		int bare = 0, bad = 0;

		for (int i = 0; i < 144; i++) {
			memcpy(got, a, sizeof got);
			got[i >> 3] ^= (uint8_t)(0x80 >> (i & 7));
			int errs = fec_voice_fr_get(got, out);

			if (!memcmp(out, v, sizeof v))
				bad += (errs & 15) != 1;
			else
				bare++;
		}
		CHECK(bare == 7 && bad == 0, "voice %d, one bit wrong: %d kept, %d counted wrong", k, bare, bad);
	}
}

// ── A call ──
typedef struct {
	int starts, updates, ends, half;
	ysf_call_t call;
	uint8_t v[64][FEC_VOICE_FR_BYTES], errs[64];
	int n;
} sink_t;

static void s_start(const ysf_call_t *c, void *ctx) { sink_t *x = ctx; x->starts++; x->call = *c; }
static void s_update(const ysf_call_t *c, void *ctx) { sink_t *x = ctx; x->updates++; x->call = *c; }
static void s_voice(const uint8_t v[YSF_VOICE_BYTES], void *ctx) { (void)v; ((sink_t *)ctx)->half++; }
static void s_end(void *ctx) { ((sink_t *)ctx)->ends++; }
static void s_fr(const uint8_t v[FEC_VOICE_FR_BYTES], uint8_t errs, void *ctx)
{
	sink_t *x = ctx;

	if (x->n < 64) {
		memcpy(x->v[x->n], v, FEC_VOICE_FR_BYTES);
		x->errs[x->n++] = errs;
	}
}
static const ysf_call_sink_t sink = {
	.start = s_start, .update = s_update, .voice = s_voice, .end = s_end, .voice_fr = s_fr,
};

static const ysf_tx_id_t id = { .callsign = "N0CALL", .radio_id = "K7Q2Z" };

// The n-th voice frame of the test call
static void voice(int n, uint8_t v[FEC_VOICE_FR_BYTES])
{
	for (int i = 0; i < FEC_VOICE_FR_BYTES; i++)
		v[i] = (uint8_t)(37 * n + 11 * i + (n ^ i));
}

// Frame k of the call: 0 the header, 1 CSD3 and voice 0-1, 2 voice 2-6, 3 voice 7-11 ...; last: the terminator
static void build(uint8_t *frame, int k, bool last)
{
	ysf_fich_t f = { .fi = last ? YSF_FI_TERM : k ? YSF_FI_COMMS : YSF_FI_HEADER, .cs = 2, .dt = YSF_DT_VW };
	uint8_t c1[YSF_CSD_BYTES], c2[YSF_CSD_BYTES], v[FEC_VOICE_FR_BYTES];

	memset(frame, 0, YSF_FRAME_BYTES);
	ysf_frame_begin(frame);
	if (!last && (k == 1 || k == 2)) {
		f.ft = 1;
		f.fn = (uint8_t)(k - 1);
	}
	ysf_fich_put(frame, &f);
	if (last || k == 0) {
		ysf_head_csd(&id, c1, c2);
		ysf_csd_put(frame, c1, c2);
		return;
	}
	if (k == 1)
		hex(csd3_ref, frame + YSF_BLOCK_SYM(0) / 4, 45);
	for (int n = k == 1 ? 3 : 0; n < 5; n++) {
		voice(k == 1 ? n - 3 : 2 + 5 * (k - 2) + n, v);
		fec_voice_fr_put(frame + YSF_BLOCK_SYM(n) / 4, v);
	}
}

static ysf_call_rx_t rx;

// Frames from..to of a call of `to` frames and the terminator through the framer; lose: that frame's FICH is garbage
static void run(sink_t *s, int from, int to, int lose)
{
	static air_framer_t fr;
	static uint8_t fbuf[YSF_FRAME_BYTES];
	uint8_t frame[YSF_FRAME_BYTES];

	memset(s, 0, sizeof *s);
	ysf_call_rx_init(&rx, &sink, s);
	air_framer_init(&fr, &ysf_air_mode, &rx.rx, fbuf, NULL, YSF_FRAME_SYMS);
	for (int k = from; k <= to; k++) {
		build(frame, k, k == to);
		if (k == lose)
			for (int i = 5; i < 30; i++)
				frame[i] = (uint8_t)(i * 151 + 7);
		for (uint16_t at = 0; at < YSF_FRAME_SYMS; at += 96) {
			air_chunk_t c = { .sync_at = -1, .nsyms = 96, .hard = frame + at / 4 };

			air_framer_rx(&fr, &c);
		}
	}
}

static int in_order(const sink_t *s, int first)
{
	uint8_t v[FEC_VOICE_FR_BYTES];

	for (int i = 0; i < s->n; i++) {
		voice(first + i, v);
		if (s->errs[i] || memcmp(v, s->v[i], sizeof v))
			return i;
	}
	return s->n;
}

static void testCall(void)
{
	static sink_t s;

	run(&s, 0, 6, -1);
	CHECK(s.starts == 1 && s.ends == 1 && s.half == 0 && !s.call.late, "one call: %d starts, %d ends", s.starts, s.ends);
	CHECK(s.call.dt == YSF_DT_VW && !strcmp(s.call.src, "N0CALL"), "VW from '%s'", s.call.src);
	CHECK(!strcmp(s.call.src_id, "ABCDE"), "the radio ID from CSD3: '%s'", s.call.src_id);
	CHECK(s.n == 2 + 4 * 5 && in_order(&s, 0) == s.n, "voice: %d frames, %d in order", s.n, in_order(&s, 0));
	CHECK(rx.stats.voice_fr == 22 && rx.stats.vfr_fixed == 0 && rx.stats.csd_fail == 0 && rx.stats.voice_held == 0,
	      "the counters");

	// A FICH lost: the frame is placed by VW's own order. Frame 1 still carries CSD3, every later one five voice frames
	for (int lose = 1; lose <= 5; lose++) {
		run(&s, 0, 6, lose);
		CHECK(s.starts == 1 && s.ends == 1 && s.n == 22 && in_order(&s, 0) == 22 && !strcmp(s.call.src_id, "ABCDE"),
		      "FICH %d lost: %d frames, %d in order, '%s'", lose, s.n, in_order(&s, 0), s.call.src_id);
	}

	// Joined late: the voice from there on, the callsign from the terminator
	run(&s, 3, 6, -1);
	CHECK(s.starts == 1 && s.ends == 1 && s.call.late && s.n == 15 && in_order(&s, 7) == 15, "late entry: %d frames", s.n);
	CHECK(s.updates == 1 && !strcmp(s.call.src, "N0CALL"), "late entry: '%s' from the terminator", s.call.src);
	// Joined at the frame after the header's: the radio ID from CSD3 (an update), the rest from the terminator (another)
	run(&s, 1, 6, -1);
	CHECK(s.call.late && s.n == 22 && in_order(&s, 0) == 22 && s.updates == 2 && !strcmp(s.call.src, "N0CALL"), "entry at CSD3: late %d, %d frames, %d in order, '%s'", s.call.late, s.n,
	      in_order(&s, 0), s.call.src_id);
}

int main(void)
{
	testFrame();
	testCall();
	CHECK(ysf_engine_plays(YSF_DT_VD2) && ysf_engine_plays(YSF_DT_VW) && !ysf_engine_plays(YSF_DT_VD1) &&
	      !ysf_engine_plays(YSF_DT_DATA), "what the engine plays");
	printf("%s: %d checks, %d failures\n", failures ? "FAIL" : "ok", checks, failures);
	return failures != 0;
}
