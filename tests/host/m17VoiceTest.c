// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// M17 voice receive (core/m17/m17Voice.c) with a fake decoder. Two layouts, then the queue rules:
// four codec frames and one silent block before samples, a count of 12 versus 13, a counted gap,
// signature frame numbers, TYPE filtering, a failed decode, end of transmission, and a restart.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c2fx.h"
#include "app/watchdog.h"
#include "air/air_framer.h"
#include "air/air_syms.h"
#include "debuglink/debuglink_view_m17_rx.h"
#include "hal_crash.h"
#include "hal_watchdog.h"
#include "m17/m17Voice.h"
#include "m17/m17_rx.h"
#if CONFIG_M17_STATIC_CODEC
#include "dsp/miclimit.h"
#include "m17/m17_engine.h"
#include "radio/mic_gain.h"
#endif

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static bool running, spk_on;
static int starts, stops;
#if CONFIG_M17_STATIC_CODEC
static bool start_fails, in_callback;
static audio_block_cb_t pcm_cb;
static void *pcm_ctx;
#endif

static bool fake_start(audio_block_cb_t cb, void *ctx)
{
	(void)cb;
	(void)ctx;
#if CONFIG_M17_STATIC_CODEC
	if (start_fails)
		return false;
	pcm_cb = cb;
	pcm_ctx = ctx;
#endif
	running = true;
	starts++;
	return true;
}
static void fake_stop(void)
{
	running = false;
	stops++;
#if CONFIG_M17_STATIC_CODEC
	pcm_cb = NULL;
#endif
}
static void fake_speaker(bool on) { spk_on = on; }
static uint32_t reprimes;	// the board's speaker re-primes (hal_audio_t.spk_reprimes)
static uint32_t fake_reprimes(void) { return reprimes; }
static const hal_audio_t audio = { .start = fake_start, .stop = fake_stop, .speaker_pcm = fake_speaker,
				   .spk_reprimes = fake_reprimes };

static int inits, decodes, nulls, null_run, nplayed;
static uint8_t played[64];

void c2fx_dec_init(c2fx_dec_t *d)
{
	(void)d;
	inits++;
	null_run = 0;
}

// A lost frame fades 40, 20, then 0. A real frame copies its first byte into every sample
void c2fx_decode(c2fx_dec_t *d, const uint8_t *bits, int16_t pcm[C2FX_FRAME_LEN], c2fx_scratch_t *scratch)
{
	int16_t level;

	(void)d;
	(void)scratch;
	decodes++;
	if (bits == NULL) {
		nulls++;
		level = null_run == 0 ? 40 : null_run == 1 ? 20 : 0;
		null_run++;
	} else {
		null_run = 0;
		level = bits[0] == 0 ? 1 : (int16_t)bits[0];
		if (nplayed < (int)sizeof played)
			played[nplayed++] = bits[0];
	}
	for (int i = 0; i < C2FX_FRAME_LEN; i++)
		pcm[i] = level;
}

// The tail: FLUSH_TAIL for the first half, then zeros
#define FLUSH_TAIL	77
static int flushes;

void c2fx_dec_flush(c2fx_dec_t *d, int16_t pcm[C2FX_FRAME_LEN])
{
	(void)d;
	flushes++;
	null_run = 0;
	for (int i = 0; i < C2FX_FRAME_LEN; i++)
		pcm[i] = i < C2FX_FRAME_LEN / 2 ? FLUSH_TAIL : 0;
}

// The clock and the platform under the real watchdog (core/app/watchdog.c), which the shedding reads
static uint32_t clock_ms = 5000;
static int feeds, hangs;
uint32_t hal_millis(void) { return clock_ms; }
void hal_watchdog_feed(void) { feeds++; }
uint32_t hal_watchdog_timeout_ms(void) { return 4000; }
void crash_alive(uint32_t ms) { (void)ms; }
void hal_crash_hang(uint8_t kind, uint32_t ms) { (void)kind; (void)ms; hangs++; }

static m17_rx_t rx;
static const m17_engine_hooks_t *hk;
static int16_t spk[AUDIO_BLOCK_SAMPLES];

static void set_type(uint16_t type)
{
	rx.type_known = true;
	rx.lsf[M17_LSF_TYPE_OFFSET] = (uint8_t)(type >> 8);
	rx.lsf[M17_LSF_TYPE_OFFSET + 1] = (uint8_t)type;
}

static m17_voice_counts_t session_base;

static void begin_at(void *scratch, void *state, void *queues)
{
	m17VoiceEnd();
	running = false;
	spk_on = false;
	starts = stops = 0;
	nplayed = decodes = nulls = 0;
	set_type(M17_TYPE_STREAM | M17_TYPE_VOICE);
	m17VoiceBegin(scratch, state, queues, &rx);
	m17VoiceGetCounts(&session_base);
}

// The receive counters since boot, less those at the last begin_at: the tests below count from their session's start
static void session_counts(m17_voice_counts_t *c)
{
	m17VoiceGetCounts(c);
	c->rx_frames -= session_base.rx_frames;
	c->rx_lost -= session_base.rx_lost;
	c->rx_underruns -= session_base.rx_underruns;
	c->rx_dropped -= session_base.rx_dropped;
	c->rx_discarded -= session_base.rx_discarded;
	c->rx_shed -= session_base.rx_shed;
}

static bool block(void)
{
	int16_t mic[AUDIO_BLOCK_SAMPLES] = { 0 };
	bool any = false;

	memset(spk, 0, sizeof spk);
	m17VoiceAudioBlock(mic, spk, NULL);
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++)
		if (spk[i] != 0)
			any = true;
	return any;
}

static void feed(uint16_t fn, int errs, uint8_t a, uint8_t b)
{
	uint8_t voice[16];

	memset(voice, 0, sizeof voice);
	voice[0] = a;
	voice[8] = b;
	if (errs < 0)
		hk->rx_voice_fec(NULL, 0, errs, false, NULL);
	else
		hk->rx_voice_fec(voice, fn, errs, false, NULL);
}

static void feed_lich_bad(uint16_t fn, int errs, uint8_t a, uint8_t b)
{
	uint8_t voice[16];

	memset(voice, 0, sizeof voice);
	voice[0] = a;
	voice[8] = b;
	hk->rx_voice_fec(voice, fn, errs, true, NULL);
}

// Two stream frames, the silent lead block, then the first sample. Returns the played byte
static int play_one(uint8_t a, uint8_t b, uint8_t c, uint8_t d)
{
	int before = nplayed;

	hk->rx_start(&rx, NULL);
	feed(1, 0, a, b);
	feed(2, 0, c, d);
	m17VoicePoll();
	CHECK(running && starts == 1, "stream did not start once frames were queued");
	CHECK(!block() && spk_on, "the lead block was not silent with the speaker on");
	CHECK(block() && spk[0] == (int16_t)a && spk[AUDIO_BLOCK_SAMPLES - 1] == (int16_t)a,
		"first codec frame did not fill the block");
	CHECK(nplayed == before + 1 && played[before] == a, "played %u", played[before]);
	return before;
}

static void test_playback(void *scratch, void *state, void *queues, const char *layout)
{
	int base;

	begin_at(scratch, state, queues);
	m17VoicePoll();
	CHECK(!running && starts == 0, "%s: stream started with an empty queue", layout);
	base = play_one(0x11, 0x22, 0x33, 0x44);
	CHECK(block() && played[base + 1] == 0x22, "%s: second codec frame", layout);
	CHECK(block() && played[base + 2] == 0x33, "%s: third", layout);
	CHECK(block() && played[base + 3] == 0x44, "%s: fourth", layout);

	m17VoiceEnd();
	CHECK(!running && stops == 1 && !spk_on, "%s: end left the stream running", layout);
	memset(queues, 0xa5, sizeof(m17_voice_queue_t));
	{
		int d = decodes;
		CHECK(!block() && decodes == d, "%s: a block after end used the returned memory", layout);
	}
	begin_at(scratch, state, queues);
	base = play_one(0x51, 0x52, 0x53, 0x54);
	CHECK(played[base] == 0x51, "%s: the restarted call played the old queue", layout);
	m17VoiceEnd();
}

static void drain(int n)
{
	for (int i = 0; i < n; i++)
		block();
}

static void test_rules(void *scratch, void *state, void *queues)
{
	m17_voice_counts_t c;
	int nulls_before, decodes_before;

	begin_at(scratch, state, queues);
	CHECK(hk->rx_packet == NULL, "voice hooks carry a packet callback");
	play_one(0x11, 0x12, 0x13, 0x14);
	drain(3);
	session_counts(&c);
	CHECK(c.rx_frames == 4 && c.rx_lost == 0, "frames %u lost %u", (unsigned)c.rx_frames, (unsigned)c.rx_lost);

	feed(3, 12, 0x21, 0x22);
	CHECK(block() && played[nplayed - 1] == 0x21 && nulls == 0, "a count of 12 was treated as lost");
	CHECK(block() && played[nplayed - 1] == 0x22, "the second half of a count of 12");

	nulls_before = nulls;
	feed(4, 13, 0x31, 0x32);
	CHECK(block() && spk[0] == 40 && spk[AUDIO_BLOCK_SAMPLES - 1] == 40, "count 13 was not a NULL decode");
	CHECK(block() && spk[0] == 20, "the codec fade was rewritten");
	session_counts(&c);
	CHECK(nulls == nulls_before + 2 && c.rx_lost == 2, "lost %d counts %u", nulls - nulls_before,
		(unsigned)c.rx_lost);

	nulls_before = nulls;
	hk->rx_lost(NULL);
	block();
	block();
	session_counts(&c);
	CHECK(nulls == nulls_before + 2 && c.rx_lost == 4, "gap nulls %d lost %u", nulls - nulls_before,
		(unsigned)c.rx_lost);

	nulls_before = nulls;
	decodes_before = decodes;
	block();
	CHECK(nulls == nulls_before + 1, "an empty queue during a call was not a lost frame");
	session_counts(&c);
	CHECK(c.rx_underruns == 1, "underruns %u", (unsigned)c.rx_underruns);
	CHECK(decodes == decodes_before + 1, "the underrun did not call the decoder");

	hk->rx_end(NULL);
	nulls_before = nulls;
	CHECK(block() && spk[0] == FLUSH_TAIL && spk_on, "the ended call did not play the decoder's tail");
	CHECK(!block() && nulls == nulls_before && !spk_on, "the ended call kept concealing");
	m17VoiceEnd();

	// Signature frame numbers are skipped on a signed stream only (review 111 finding 12)
	begin_at(scratch, state, queues);
	set_type((uint16_t)((M17_TYPE_STREAM | M17_TYPE_VOICE) | M17_TYPE_SIGNED_MASK));
	feed(0x7ffb, 0, 0xab, 0xcd);
	feed(0xffff, 0, 0xab, 0xcd);
	feed(0x7fff, 0, 0xab, 0xcd);
	m17VoicePoll();
	CHECK(starts == 0 && decodes == 0, "a signature frame was queued");
	play_one(0x61, 0x62, 0x63, 0x64);
	m17VoiceEnd();

	begin_at(scratch, state, queues);	// unsigned: the counter wraps through 0x7FFB-0x7FFF and they are voice
	hk->rx_start(&rx, NULL);
	feed(0x7ffc, 0, 0x65, 0x66);
	feed(0x7ffd, 0, 0x67, 0x68);
	m17VoicePoll();
	CHECK(starts == 1 && !block() && block() && played[nplayed - 1] == 0x65,
	      "an unsigned stream's frame 0x7FFC was taken as a signature");
	// 0x8001 keeps bit 15 and is still a voice frame
	m17VoiceEnd();

	begin_at(scratch, state, queues);
	hk->rx_start(&rx, NULL);
	feed(0x8001, 0, 0x71, 0x72);
	feed(0x8002, 0, 0x73, 0x74);
	m17VoicePoll();
	CHECK(!block() && spk_on, "a final-frame flag suppressed the lead");
	CHECK(block() && played[nplayed - 1] == 0x71, "bit 15 alone was treated as a signature");
	m17VoiceEnd();

	begin_at(scratch, state, queues);
	decodes_before = decodes;
	feed(0x1234, -1, 0, 0);
	m17VoicePoll();
	CHECK(starts == 0 && decodes == decodes_before, "a failed decode was queued");
	m17VoiceEnd();

	begin_at(scratch, state, queues);
	set_type((uint16_t)((M17_TYPE_STREAM | M17_TYPE_VOICE) | (1u << M17_TYPE_ENC_SHIFT)));
	feed(1, 0, 0x81, 0x82);
	feed(2, 0, 0x83, 0x84);
	m17VoicePoll();
	CHECK(starts == 0, "an encrypted TYPE was queued");
	set_type(M17_TYPE_STREAM | M17_TYPE_DATA);
	feed(1, 0, 0x81, 0x82);
	feed(2, 0, 0x83, 0x84);
	m17VoicePoll();
	CHECK(starts == 0, "a data-only TYPE was queued");
	set_type(M17_TYPE_STREAM | M17_TYPE_VOICE_DATA);
	feed(1, 0, 0x81, 0x82);
	feed(2, 0, 0x83, 0x84);
	m17VoicePoll();
	CHECK(starts == 0, "a voice-and-data TYPE was queued");
	set_type((uint16_t)((M17_TYPE_STREAM | M17_TYPE_VOICE) | M17_TYPE_SIGNED_MASK));
	play_one(0x91, 0x92, 0x93, 0x94);
	m17VoiceEnd();

	begin_at(scratch, state, queues);
	hk->rx_start(&rx, NULL);
	feed(1, 0, 0xa1, 0xa2);
	hk->rx_end(NULL);
	decodes_before = decodes;
	CHECK(!block() && decodes == decodes_before && !spk_on, "a call shorter than four frames played");
	m17VoiceEnd();

	begin_at(NULL, NULL, NULL);
	feed(1, 0, 0xb1, 0xb2);
	feed(2, 0, 0xb3, 0xb4);
	m17VoicePoll();
	CHECK(starts == 0 && !block(), "voice memory of 0 started the stream");
}

static void test_rollover(void *scratch, void *state, void *queues)
{
	uint8_t n = 1;

	begin_at(scratch, state, queues);
	hk->rx_start(&rx, NULL);
	for (int i = 0; i < 8; i++, n = (uint8_t)(n + 2))
		feed((uint16_t)(i + 1), 0, n, (uint8_t)(n + 1));
	m17VoicePoll();
	CHECK(!block(), "lead");
	for (int i = 0; i < 8; i++)
		CHECK(block() && played[nplayed - 1] == (uint8_t)(i + 1), "early %d", i);
	for (int i = 0; i < 4; i++, n = (uint8_t)(n + 2))
		feed((uint16_t)(i + 9), 0, n, (uint8_t)(n + 1));
	for (int i = 9; i <= 24; i++)
		CHECK(block() && played[nplayed - 1] == (uint8_t)i, "wrapped %d played %u", i,
			(unsigned)played[nplayed - 1]);
	m17VoiceEnd();
}

// The rest of a call played by play_one, its end, the flushed tail and the close; the stream stops
static void end_call(const char *what)
{
	int f = flushes;

	drain(3);
	hk->rx_end(NULL);
	CHECK(block() && spk[0] == FLUSH_TAIL && spk[AUDIO_BLOCK_SAMPLES / 2] == 0 && spk_on && flushes == f + 1,
	      "%s: the end did not play the flushed tail (flushes %d)", what, flushes - f);
	CHECK(!block() && !spk_on && flushes == f + 1, "%s: the call did not close after its tail", what);
	m17VoicePoll();
	CHECK(!running, "%s: the stream outlived the call", what);
	starts = 0;
}

// The decoder lives across calls (c2fx keeps the channel's background level): initialized at a session's first call,
// after a retarget and after the bench, never per call; each call's end plays its 10 ms tail (c2fx_dec_flush)
static void test_decoder_lifetime(void *scratch, void *state, void *queues)
{
	int i0, f0;

	begin_at(scratch, state, queues);
	i0 = inits;
	play_one(0x11, 0x12, 0x13, 0x14);
	CHECK(inits == i0 + 1, "a session's first call did not initialize the decoder (%d)", inits - i0);
	end_call("first call");

	f0 = flushes;
	play_one(0x21, 0x22, 0x23, 0x24);
	CHECK(inits == i0 + 1 && flushes == f0, "a new call on the same channel reset the decoder (inits %d flushes %d)",
	      inits - i0, flushes - f0);
	end_call("second call");

	// A call cut off by a retune: its tail is flushed and not played, and the decoder is not initialized again
	play_one(0x31, 0x32, 0x33, 0x34);
	m17VoiceHalt();
	f0 = flushes;
	CHECK(!block() && !spk_on && flushes == f0 + 1, "a halted call: played its tail, or kept it (flushes %d)",
	      flushes - f0);
	play_one(0x41, 0x42, 0x43, 0x44);
	CHECK(inits == i0 + 1 && flushes == f0 + 1, "the call after a cut-off one: inits %d flushes %d", inits - i0,
	      flushes - f0);
	end_call("after a halt");

	m17VoiceRetarget();
	play_one(0x51, 0x52, 0x53, 0x54);
	CHECK(inits == i0 + 2, "a new talk group did not initialize the decoder");
	end_call("after a retarget");

	CHECK(m17VoiceBenchEnter(), "the bench could not enter between calls");
	m17VoiceBenchLeave();
	play_one(0x61, 0x62, 0x63, 0x64);
	CHECK(inits == i0 + 3, "the call after the bench used its decoder state");
	end_call("after the bench");

	begin_at(scratch, state, queues);	// a new session: a new channel
	play_one(0x71, 0x72, 0x73, 0x74);
	CHECK(inits == i0 + 4, "a new session did not initialize the decoder");
	m17VoiceEnd();
}

static void test_retune(void *scratch, void *state, void *queues)
{
	int base;

	begin_at(scratch, state, queues);
	base = play_one(0x31, 0x32, 0x33, 0x34);
	m17VoiceHalt();
	CHECK(!block() && !spk_on, "a retune played the old channel");
	(void)base;
	play_one(0x41, 0x42, 0x43, 0x44);
	CHECK(played[nplayed - 1] == 0x41, "the new channel did not start clean");
	m17VoiceEnd();
}

static void test_transitions(void *scratch, void *state, void *queues)
{
	begin_at(scratch, state, queues);
	play_one(0x31, 0x32, 0x33, 0x34);
	hk->rx_end(NULL);
	set_type(M17_TYPE_STREAM | M17_TYPE_DATA);
	hk->rx_start(&rx, NULL);
	CHECK(!block() && !spk_on, "a non-voice call left the previous voice speaker route enabled");
	m17VoiceEnd();

	begin_at(scratch, state, queues);
	play_one(0x31, 0x32, 0x33, 0x34);
	m17VoiceHalt();
	hk->rx_start(&rx, NULL);
	feed(1, 0, 0x41, 0x42);
	feed(2, 0, 0x43, 0x44);
	CHECK(!block(), "the retuned call did not prime silently");
	CHECK(block() && played[nplayed - 1] == 0x41, "retune discarded the new call's already queued frames");
	m17VoiceEnd();
}

// The receive counters show drops (review 111 finding 7): a full queue, and frames queued and never played
static void test_rx_counters(void *scratch, void *state, void *queues)
{
	m17_voice_counts_t c;

	begin_at(scratch, state, queues);
	hk->rx_start(&rx, NULL);
	for (int i = 0; i < 10; i++)	// 20 codec frames into a queue of 16, with no callback
		feed((uint16_t)(i + 1), 0, (uint8_t)(2 * i + 1), (uint8_t)(2 * i + 2));
	session_counts(&c);
	CHECK(c.rx_dropped == 4 && c.rx_discarded == 0 && c.rx_frames == 0, "full queue: dropped %u discarded %u",
	      (unsigned)c.rx_dropped, (unsigned)c.rx_discarded);
	m17VoicePoll();
	CHECK(!block() && block() && played[nplayed - 1] == 1, "the queued call did not play");
	drain(7);
	hk->rx_end(NULL);
	hk->rx_start(&rx, NULL);	// a new call: the old call's 8 frames still queued are discarded
	feed(1, 0, 0x71, 0x72);
	feed(2, 0, 0x73, 0x74);
	CHECK(!block() && block() && played[nplayed - 1] == 0x71, "the new call did not play");
	session_counts(&c);
	CHECK(c.rx_dropped == 4 && c.rx_discarded == 8 && c.rx_frames == 9, "old call: dropped %u discarded %u frames %u",
	      (unsigned)c.rx_dropped, (unsigned)c.rx_discarded, (unsigned)c.rx_frames);
	m17VoiceEnd();

	begin_at(scratch, state, queues);
	hk->rx_start(&rx, NULL);
	feed(1, 0, 0x81, 0x82);	// a call of one stream frame: under the four that start playback
	hk->rx_end(NULL);
	m17VoicePoll();
	block();
	session_counts(&c);
	CHECK(c.rx_discarded == 2 && c.rx_frames == 0, "a call ended before playback: discarded %u",
	      (unsigned)c.rx_discarded);
	m17VoiceEnd();
}

// The receive counters outlive the call's memory (the view is read after the call): End releases the queue, and the
// totals and the latest call's share still read. A new session adds to them
static void test_rx_counts_survive(void *scratch, void *state, void *queues)
{
	m17_voice_counts_t a, b;

	begin_at(scratch, state, queues);
	m17VoiceGetCounts(&a);
	play_one(0x11, 0x12, 0x13, 0x14);
	reprimes += 2;	// the board's speaker queue ran out twice during the call
	drain(3);
	block();	// an underrun
	hk->rx_end(NULL);
	drain(2);
	m17VoiceEnd();
	memset(queues, 0xa5, sizeof(m17_voice_queue_t));	// the memory goes to another use
	m17VoiceGetCounts(&b);
	CHECK(b.rx_frames == a.rx_frames + 4 && b.rx_underruns == a.rx_underruns + 1 && b.rx_lost == a.rx_lost &&
	      b.rx_discarded == a.rx_discarded && b.rx_dropped == a.rx_dropped,
	      "released memory: frames +%u underruns +%u lost +%u", (unsigned)(b.rx_frames - a.rx_frames),
	      (unsigned)(b.rx_underruns - a.rx_underruns), (unsigned)(b.rx_lost - a.rx_lost));
	CHECK(b.last.frames == 4 && b.last.underruns == 1 && b.last.lost == 0 && b.last.spk_reprimes == 2 &&
	      b.spk_reprimes == reprimes, "the last call after release: frames %u underruns %u reprimes %u",
	      (unsigned)b.last.frames, (unsigned)b.last.underruns, (unsigned)b.last.spk_reprimes);
	CHECK(b.tx_encoded == 0 && b.tx_mic_peak == 0, "no session: the transmit figures are zero");

	begin_at(scratch, state, queues);
	play_one(0x21, 0x22, 0x23, 0x24);
	m17VoiceGetCounts(&a);
	CHECK(a.rx_frames == b.rx_frames + 1 && a.last.frames == 1 && a.last.underruns == 0 && a.last.spk_reprimes == 0,
	      "the next session adds on, and last_ is its call's: frames +%u last %u",
	      (unsigned)(a.rx_frames - b.rx_frames), (unsigned)a.last.frames);
	m17VoiceBegin(scratch, state, queues, &rx);	// memory replaced without End: the counts stay
	m17VoiceGetCounts(&b);
	CHECK(b.rx_frames == a.rx_frames, "begin without end lost the counts (%u -> %u)", (unsigned)a.rx_frames,
	      (unsigned)b.rx_frames);
	m17VoiceEnd();
}

#define OWN_ADDR	0x0000123456789abcull
#define OTHER_ADDR	0x00000badc0ffee01ull

static void set_src(uint64_t a)
{
	for (int i = M17_ADDR_BYTES - 1; i >= 0; i--, a >>= 8)
		rx.lsf[M17_ADDR_BYTES + i] = (uint8_t)a;
}

// Joined late (no LSF), the source from LICH chunks 1 and 2 when src_in
static void late_call(uint64_t src, bool src_in)
{
	rx.late = true;
	rx.crc_ok = false;
	memset(rx.have, 0, sizeof rx.have);
	rx.have[1] = rx.have[2] = src_in;
	set_src(src);
	hk->rx_start(&rx, NULL);
}

// One call's two stream frames; true when the stream started and the call played
static bool call_plays(uint8_t a)
{
	feed(1, 0, a, a);
	feed(2, 0, a, a);
	m17VoicePoll();
	bool on = running && !block() && spk_on && block() && spk[0] == a;

	hk->rx_end(NULL);
	drain(5);	// three frames, the flushed tail, the close
	m17VoicePoll();
	return on;
}

// Our own over repeated back by a hotspot after unkey (report 126): a late-joined call from our callsign during the
// hold-off is never played, not even once the hold-off ends; another source, a call heard from its LSF (an ECHO
// reply), and our callsign after the hold-off play
static void test_own_echo(void *scratch, void *state, void *queues)
{
	m17_voice_counts_t a, b;

	begin_at(scratch, state, queues);
	m17VoiceOwnEcho(OWN_ADDR, true, 10000);	// transmitting
	m17VoiceOwnEcho(OWN_ADDR, false, 10020);	// unkeyed
	m17VoiceGetCounts(&a);
	late_call(OWN_ADDR, true);
	feed(1, 0, 0x61, 0x62);
	feed(2, 0, 0x63, 0x64);
	m17VoicePoll();
	CHECK(!running && starts == 0 && !spk_on, "our own tail started the stream");
	m17VoiceOwnEcho(OWN_ADDR, false, 10000 + M17_VOICE_OWN_ECHO_MS + 1);	// the hold-off is over: the call is still ours
	feed(3, 0, 0x65, 0x66);
	m17VoicePoll();
	CHECK(!running && !spk_on, "our own tail played once the hold-off ended");
	hk->rx_end(NULL);
	m17VoiceGetCounts(&b);
	CHECK(b.rx_own == a.rx_own + 6 && b.rx_frames == a.rx_frames, "own frames %u (want 6)",
	      (unsigned)(b.rx_own - a.rx_own));

	m17VoiceOwnEcho(OWN_ADDR, true, 20000);
	m17VoiceOwnEcho(OWN_ADDR, false, 20040);
	late_call(OTHER_ADDR, true);
	CHECK(call_plays(0x71), "another station right after unkey was muted");

	m17VoiceOwnEcho(OWN_ADDR, true, 30000);
	m17VoiceOwnEcho(OWN_ADDR, false, 30040);
	set_src(OWN_ADDR);
	rx.late = false;	// a new stream heard from its LSF: an ECHO reply
	rx.crc_ok = true;
	hk->rx_start(&rx, NULL);
	starts = 0;
	CHECK(call_plays(0x72), "an ECHO reply (our callsign, its own LSF) inside the hold-off was muted");

	m17VoiceOwnEcho(OWN_ADDR, true, 40000);
	m17VoiceOwnEcho(OWN_ADDR, false, 40040 + M17_VOICE_OWN_ECHO_MS);
	late_call(OWN_ADDR, true);
	starts = 0;
	CHECK(call_plays(0x73), "our callsign after the hold-off (a parrot) was muted");

	// Late, the source not in yet during the hold-off: its first frames wait, then another station's call plays
	m17VoiceOwnEcho(OWN_ADDR, true, 50000);
	m17VoiceOwnEcho(OWN_ADDR, false, 50040);
	late_call(OTHER_ADDR, false);
	m17VoiceGetCounts(&a);
	feed(1, 0, 0x7e, 0x7e);
	m17VoicePoll();
	CHECK(!running && !spk_on, "a late call with no source yet was played during the hold-off");
	rx.have[1] = rx.have[2] = true;
	starts = 0;
	CHECK(call_plays(0x74), "the late call did not play once its source was another station's");
	m17VoiceGetCounts(&b);
	CHECK(b.rx_own == a.rx_own + 2, "frames held for the source %u (want 2)", (unsigned)(b.rx_own - a.rx_own));

	m17VoiceOwnEcho(0, false, 60000);
	rx.late = rx.crc_ok = false;
	memset(rx.have, 0, sizeof rx.have);
	memset(rx.lsf, 0, M17_LSF_TYPE_OFFSET);
	m17VoiceEnd();
}

static bool mixer_on;
static bool test_mixer(int16_t *out)
{
	(void)out;
	return mixer_on;
}

// After a received call has played out, the PCM stream stops (the mic interrupt and the audio task rest) until the next
// call; not while a beep sounds in it (review 111 finding 10)
static void test_rx_idle_stop(void *scratch, void *state, void *queues)
{
	begin_at(scratch, state, queues);
	play_one(0x31, 0x32, 0x33, 0x34);
	m17VoicePoll();
	CHECK(running && stops == 0, "a live call's stream stopped");
	hk->rx_end(NULL);
	m17VoicePoll();
	CHECK(running && stops == 0, "the stream stopped with the call's frames still queued");
	drain(3);
	m17VoicePoll();
	CHECK(running && stops == 0, "the stream stopped before the callback saw the end");
	m17VoiceSetMixer(test_mixer);
	mixer_on = true;
	drain(1);
	m17VoicePoll();
	CHECK(running && stops == 0, "the stream stopped under a sounding beep");
	mixer_on = false;
	drain(1);
	m17VoicePoll();
	CHECK(!running && stops == 1 && !m17VoiceStreaming() && !spk_on, "the ended call left the stream running");
	m17VoiceSetMixer(NULL);
	m17VoicePoll();
	CHECK(stops == 1 && starts == 1, "an idle poll touched the stopped stream");
	starts = 0;
	play_one(0x41, 0x42, 0x43, 0x44);	// the next call starts it again
	m17VoiceEnd();

	// A retune ends the call too
	begin_at(scratch, state, queues);
	play_one(0x51, 0x52, 0x53, 0x54);
	m17VoiceHalt();
	drain(1);
	m17VoicePoll();
	CHECK(!running && stops == 1, "a retune left the stream running");
	m17VoiceEnd();
}

// The block at `out` ms since the idle task last ran
static bool block_at(uint32_t idle_ms, uint32_t out)
{
	clock_ms = idle_ms + out;
	return block();
}

// The idle task runs now
static uint32_t idle_runs(void)
{
	watchdog_idle(clock_ms);
	return clock_ms;
}

// Received voice against the hang check (M17_VOICE_SHED_MS): with the idle task out for 1,000 ms the frames go
// undecoded, one a block, until it has run
static void test_shed(void *scratch, void *state, void *queues)
{
	m17_voice_counts_t c;
	uint32_t t0;
	int d, f, n;

	m17VoiceSetIdleOut(watchdog_idle_out_ms);
	t0 = idle_runs();
	begin_at(scratch, state, queues);
	play_one(0x11, 0x12, 0x13, 0x14);
	CHECK(block_at(t0, 999) && played[nplayed - 1] == 0x12, "a block at 999 ms was not decoded");
	d = decodes;
	f = flushes;
	n = nplayed;
	block_at(t0, 1000);
	CHECK(decodes == d, "a block at 1,000 ms was decoded");
	// The first skipped block ends the voice with the decoder's own tail; the rest are silent
	CHECK(flushes == f + 1 && spk[0] == FLUSH_TAIL && spk[AUDIO_BLOCK_SAMPLES - 1] == 0 && spk_on,
	      "the first skipped block did not play the decoder's tail (flushes %d)", flushes - f);
	CHECK(!block_at(t0, 1020) && flushes == f + 1 && spk_on, "the second skipped block was not silent");
	feed(3, 0, 0x21, 0x22);
	CHECK(!block_at(t0, 1040) && decodes == d, "the skipping stopped before the idle task ran");
	t0 = idle_runs();
	CHECK(block_at(t0, 0) && decodes == d + 1 && nplayed == n + 1 && played[n] == 0x22 && spk[0] == 0x22,
	      "after the idle task ran: %d decodes, frame %02x", decodes - d, played[nplayed - 1]);
	session_counts(&c);
	CHECK(c.rx_shed == 3 && c.last.shed == 3 && c.rx_frames == 3 && c.rx_lost == 0 && c.rx_underruns == 0 &&
	      c.rx_discarded == 0, "shed %u (last %u) frames %u lost %u underruns %u", (unsigned)c.rx_shed,
	      (unsigned)c.last.shed, (unsigned)c.rx_frames, (unsigned)c.rx_lost, (unsigned)c.rx_underruns);

	// Concealment costs a decode too: an empty queue, then a lost frame
	d = decodes;
	block_at(t0, 1000);
	session_counts(&c);
	CHECK(decodes == d && c.rx_underruns == 1 && c.rx_shed == 4, "an underrun was concealed: %d decodes, shed %u",
	      decodes - d, (unsigned)c.rx_shed);
	hk->rx_lost(NULL);
	block_at(t0, 1020);
	block_at(t0, 1040);
	session_counts(&c);
	CHECK(decodes == d && c.rx_lost == 0 && c.rx_shed == 6, "a lost frame was concealed: %d decodes, shed %u",
	      decodes - d, (unsigned)c.rx_shed);

	// The call ends while its frames are skipped: the queue empties at its own pace, then the call closes, with no
	// second tail
	f = flushes;
	feed(4, 0, 0x31, 0x32);
	hk->rx_end(NULL);
	CHECK(!block_at(t0, 1060) && !block_at(t0, 1080) && spk_on, "the ended call closed with frames queued");
	CHECK(!block_at(t0, 1100) && !spk_on && flushes == f && decodes == d, "the ended call did not close");
	m17VoicePoll();
	CHECK(!running, "the stream outlived a call that ended while skipping");
	session_counts(&c);
	CHECK(c.rx_shed == 8, "shed %u at the end", (unsigned)c.rx_shed);

	// Still starved, the next call: its frames alone, and last_ is its share
	starts = 0;
	hk->rx_start(&rx, NULL);
	feed(1, 0, 0x41, 0x42);
	feed(2, 0, 0x43, 0x44);
	m17VoicePoll();
	CHECK(!block() && !block() && decodes == d, "a call that starts starved decoded");
	hk->rx_start(&rx, NULL);	// ... and a newer one over it: the generation still discards the old frames
	feed(1, 0, 0x51, 0x52);
	feed(2, 0, 0x53, 0x54);
	t0 = idle_runs();
	CHECK(!block() && block() && spk[0] == 0x51, "the newer call did not play after the skip");
	session_counts(&c);
	CHECK(c.rx_shed == 9 && c.last.shed == 0 && c.rx_discarded == 3, "newer call: shed %u last %u discarded %u",
	      (unsigned)c.rx_shed, (unsigned)c.last.shed, (unsigned)c.rx_discarded);

	// The call's end just as the skipping would start: the tail is a flush, not a decode, and plays
	drain(3);
	hk->rx_end(NULL);
	d = decodes;
	CHECK(block_at(t0, 1000) && spk[0] == FLUSH_TAIL && decodes == d, "a starved end lost the call's tail");
	CHECK(!block_at(t0, 1020) && !spk_on, "a starved end did not close");
	m17VoiceEnd();
	m17VoiceGetCounts(&c);
	CHECK(c.rx_shed == session_base.rx_shed + 9, "the count went with the call's memory");
	m17VoiceSetIdleOut(NULL);
}

// The skipping feeds nothing: if the idle task never runs, the hang check still fires at its own time. The queue keeps
// up meanwhile. Without the accessor nothing is skipped
static void test_shed_never_feeds(void *scratch, void *state, void *queues)
{
	m17_voice_counts_t c;
	uint32_t t0, out;
	int d, fed;

	m17VoiceSetIdleOut(watchdog_idle_out_ms);
	t0 = idle_runs();
	begin_at(scratch, state, queues);
	play_one(0x11, 0x12, 0x13, 0x14);
	fed = feeds;
	hangs = 0;
	for (out = 20; out < 3000; out += 20) {
		if (out % 40 == 0)
			feed((uint16_t)(out / 40), 0, 0x61, 0x62);
		block_at(t0, out);
		watchdog_tick();
	}
	CHECK(feeds == fed && hangs == 0, "skipping fed the watchdog %d times (%d hangs)", feeds - fed, hangs);
	clock_ms = t0 + 3000;
	block();
	watchdog_tick();
	CHECK(feeds == fed && hangs == 1, "a stuck radio was not caught at 3 s: %d feeds, %d hangs", feeds - fed, hangs);
	session_counts(&c);
	CHECK(c.rx_shed == 101 && c.rx_dropped == 0, "shed %u dropped %u", (unsigned)c.rx_shed, (unsigned)c.rx_dropped);

	m17VoiceSetIdleOut(NULL);
	d = decodes;
	feed(200, 0, 0x71, 0x72);
	block();
	CHECK(decodes == d + 1, "a board without the hang check skipped a decode");
	idle_runs();
	m17VoiceEnd();
}

static void test_bench(void *scratch, void *state, void *queues)
{
	int i;

	m17VoiceEnd();
	CHECK(m17VoiceBenchEnter(), "bench could not take a free decoder");
	i = inits;
	m17VoiceBegin(scratch, state, queues, &rx);
	CHECK(inits == i, "begin initialized the decoder the bench was using");
	set_type(M17_TYPE_STREAM | M17_TYPE_VOICE);
	hk->rx_start(&rx, NULL);
	feed(1, 0, 0x11, 0x12);
	feed(2, 0, 0x13, 0x14);
	m17VoicePoll();
	CHECK(!block(), "a block ran while the bench held the decoder");
	CHECK(!spk_on, "the speaker came on without the decoder");
	m17VoiceBenchLeave();
	CHECK(!block() && spk_on, "the lead did not run once the bench released");
	CHECK(block() && played[nplayed - 1] == 0x11, "samples after the bench");
	CHECK(!m17VoiceBenchEnter(), "the bench took the decoder from a live call");
	m17VoiceEnd();
	CHECK(m17VoiceBenchEnter(), "end did not release the decoder");
	m17VoiceBenchLeave();
}

#if CONFIG_M17_STATIC_CODEC
static c2fx_enc_t encoder;
static hal_radio_t mock_radio;
const board_t board = { .radio = &mock_radio };

static int8_t board_gain;
static int encoder_inits, encodes;
static bool enc_quick;	// a long sweep: the block's number only, without the signal checks
static uint8_t encoder_block;
static double encoded_rms;	// the RMS of the last block the encoder got
static int encoded_peak;	// the largest sample (absolute) the encoder got since the test cleared it

// The mic test signal: a 1 kHz sine (8 samples a cycle), which the TX high-pass (120 Hz) passes at |H| = 0.993 and
// which, unlike a constant block, it does not remove. A block is 20 whole cycles, so its RMS is amplitude / sqrt 2
#define TX_HPF_1K	0.993
static int16_t sine_1k(int16_t amplitude, int i)
{
	static const double s8[8] = { 0, 0.70710678, 1, 0.70710678, 0, -0.70710678, -1, -0.70710678 };

	return (int16_t)lround(amplitude * s8[i & 7]);
}

// The encoder got the 1 kHz sine of this amplitude times this gain (and the high-pass's 0.993): within 1 %, which is
// tighter than 3 % and covers the filter's start (0.6 % on the first block) and the rounding
// A gain as the encoder gets it: raised by Codec 2's input gain (m17Voice.h)
static double codec(double gain)
{
	return gain * miclimit_db_q8(M17_VOICE_CODEC_DB) / 256.0;
}

static bool got_gain(int16_t amplitude, double gain)
{
	double want = amplitude / sqrt(2.0) * gain * TX_HPF_1K;

	return fabs(encoded_rms - want) <= 0.01 * want;
}

static void fake_mic_gain(int8_t db)
{
	board_gain = db;
}

void ambeVoiceSetMicGainQ8(uint16_t q8)
{
	(void)q8;
}

void c2fx_enc_init(c2fx_enc_t *enc)
{
	CHECK(in_callback && enc == &encoder, "encoder initialized outside its audio callback");
	encoder_inits++;
	encoder_block = 0;
}

void c2fx_encode(c2fx_enc_t *enc, const int16_t pcm[C2FX_FRAME_LEN], uint8_t bits[C2FX_BITS_BYTES],
		 c2fx_scratch_t *scratch)
{
	double sum = 0, lo = 1e9, hi = 0;

	(void)scratch;
	CHECK(in_callback && enc == &encoder, "encoder ran outside its audio callback");
	encodes++;
	encoder_block++;
	if (enc_quick) {
		for (unsigned i = 0; i < C2FX_BITS_BYTES; i++)
			bits[i] = (uint8_t)(encoder_block + i);
		return;
	}
	// One gain for the block: each quarter (5 cycles of the sine) has the same RMS, within 1 %
	for (int q = 0; q < 4; q++) {
		double qs = 0;

		for (int i = q * C2FX_FRAME_LEN / 4; i < (q + 1) * C2FX_FRAME_LEN / 4; i++)
			qs += (double)pcm[i] * pcm[i];
		sum += qs;
		qs = sqrt(qs / (C2FX_FRAME_LEN / 4));
		lo = qs < lo ? qs : lo;
		hi = qs > hi ? qs : hi;
	}
	encoded_rms = sqrt(sum / C2FX_FRAME_LEN);
	for (int i = 0; i < C2FX_FRAME_LEN; i++)
		encoded_peak = abs(pcm[i]) > encoded_peak ? abs(pcm[i]) : encoded_peak;
	CHECK(hi <= lo * 1.01, "gain varies across a constant-level PCM block: %.1f..%.1f", lo, hi);
	for (unsigned i = 0; i < C2FX_BITS_BYTES; i++)
		bits[i] = (uint8_t)(encoder_block + i);
}

static void tx_block(int16_t amplitude)
{
	int16_t mic[AUDIO_BLOCK_SAMPLES];
	bool muted = true;

	CHECK(running && pcm_cb != NULL, "TX has no registered audio callback");
	if (pcm_cb == NULL)
		return;
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		mic[i] = sine_1k(amplitude, i);
		spk[i] = 123;
	}
	in_callback = true;
	pcm_cb(mic, spk, pcm_ctx);
	in_callback = false;
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++)
		muted &= spk[i] == 0;
	CHECK(muted && !spk_on, "TX returned speaker audio");
}

// The board keyed: the mic is held silent for MICLIMIT_KEYUP_BLOCKS blocks, then goes live
static void key_up(int16_t amplitude)
{
	m17VoiceTxKeyed();
	for (unsigned i = 0; i < MICLIMIT_KEYUP_BLOCKS; i++)
		tx_block(amplitude);
	CHECK(encoded_rms == 0, "the mic reached the encoder before the route settled: %.1f", encoded_rms);
}

static void expect_pair(uint8_t first, uint8_t second)
{
	uint8_t bits[2][8];

	CHECK(hk->tx_voice(bits, NULL), "a queued pair was unavailable");
	for (unsigned i = 0; i < sizeof bits[0]; i++)
		CHECK(bits[0][i] == (uint8_t)(first + i) && bits[1][i] == (uint8_t)(second + i),
		      "packed byte %u of the pair %u/%u was out of order", i, first, second);
}

static void expect_underfill(void)
{
	uint8_t bits[2][8];
	uint8_t unchanged[sizeof bits];

	memset(bits, 0xa5, sizeof bits);
	memset(unchanged, 0xa5, sizeof unchanged);
	CHECK(!hk->tx_voice(bits, NULL), "an incomplete pair was returned");
	CHECK(memcmp(bits, unchanged, sizeof bits) == 0, "underfill changed the engine's fallback buffer");
}

static void test_tx_queue(void *scratch, void *state, void *queues)
{
	m17_voice_counts_t counts;

	begin_at(scratch, state, queues);
	CHECK(hk->tx_voice != NULL, "encoder build has no TX hook");
	if (hk->tx_voice == NULL)
		return;
	CHECK(m17VoiceTxStart(&encoder) && starts == 1, "TX did not start PCM");
	CHECK(encoder_inits == 0 && encodes == 0, "radio task ran the encoder");
	expect_underfill();
	key_up(100);	// 1-3, held silent
	expect_underfill();
	for (int i = 0; i < 6; i++)
		tx_block(100);	// 4-9: the queue fills at 8, 9 is dropped
	CHECK(encoder_inits == 1 && encodes == 9, "encoder missed a block or reinitialized mid-call");
	expect_pair(3, 4);	// the silent pair 1, 2 gave way
	expect_pair(5, 6);
	expect_pair(7, 8);
	expect_underfill();
	tx_block(100);
	tx_block(100);
	expect_pair(10, 11);
	session_counts(&counts);
	// The two underfills before the first pair are the priming (review 111 finding 8): one underrun, after it
	CHECK(counts.tx_encoded == 11 && counts.tx_dropped == 1 && counts.tx_underruns == 1,
	      "TX counters encoded=%u dropped=%u underfills=%u", counts.tx_encoded, counts.tx_dropped,
	      counts.tx_underruns);
	m17VoiceTxStop();
	m17VoiceTxStop();
	CHECK(!running && stops == 1, "TX stop did not quiesce the callback exactly once");
	expect_underfill();
	session_counts(&counts);
	CHECK(counts.tx_underruns == 1, "an inactive TX recorded a pair underfill");
	m17VoiceEnd();
}

static void test_tx_transitions(void *scratch, void *state, void *queues)
{
	int before;

	begin_at(scratch, state, queues);
	play_one(0x31, 0x32, 0x33, 0x34);
	CHECK(spk_on && starts == 1, "precondition: RX speaker and stream active");
	CHECK(m17VoiceTxStart(&encoder) && starts == 1, "TX did not take over the current PCM stream");
	tx_block(100);
	CHECK(!m17VoiceBenchEnter(), "bench entered during TX");
	m17VoiceTxStop();
	CHECK(m17VoiceBenchEnter(), "TX stop did not release the codec");
	CHECK(m17VoiceTxStart(&encoder), "immediate rekey failed");
	expect_underfill();
	before = encoder_inits;
	tx_block(100);
	CHECK(encoder_inits == before, "TX initialized the codec while the bench held it");
	expect_underfill();
	m17VoiceBenchLeave();
	tx_block(100);
	expect_underfill();
	key_up(100);
	tx_block(100);
	expect_pair(1, 2);
	CHECK(encoder_inits == before + 1, "rekey did not reset encoder history");

	tx_block(100);
	tx_block(100);
	m17VoiceHalt();
	CHECK(!running, "retune left TX's PCM stream running");
	expect_underfill();
	CHECK(m17VoiceTxStart(&encoder), "TX could not restart after retune");
	expect_underfill();
	tx_block(100);
	key_up(100);
	tx_block(100);
	expect_pair(1, 2);
	m17VoiceTxStop();
	hk->rx_start(&rx, NULL);
	feed(1, 0, 0x41, 0x42);
	feed(2, 0, 0x43, 0x44);
	m17VoicePoll();
	CHECK(running && !block() && spk_on, "RX did not prime after TX");
	CHECK(block() && played[nplayed - 1] == 0x41, "RX did not recover cleanly from TX");
	m17VoiceEnd();

	begin_at(scratch, state, queues);
	start_fails = true;
	CHECK(!m17VoiceTxStart(&encoder) && !running, "failed PCM start left TX selected");
	expect_underfill();
	CHECK(m17VoiceBenchEnter(), "failed PCM start left the codec locked");
	m17VoiceBenchLeave();
	start_fails = false;
	CHECK(m17VoiceTxStart(&encoder), "TX did not recover from a failed PCM start");
	tx_block(100);
	expect_underfill();
	m17VoiceEnd();
	CHECK(!running && m17VoiceBenchEnter(), "session end did not release TX's callback and codec");
	m17VoiceBenchLeave();
}

static void test_tx_gain(void *scratch, void *state, void *queues)
{
	begin_at(scratch, state, queues);
	radio_set_mic_gain(8);
	CHECK(m17VoiceTxStart(&encoder), "TX could not start for software gain");
	key_up(1000);
	tx_block(1000);
	CHECK(got_gain(1000, codec(1996 / 1000.0)), "software gain was not applied once: %.1f", encoded_rms);
	m17VoiceTxStop();

	mock_radio.mic_gain = fake_mic_gain;
	radio_set_mic_gain(8);
	CHECK(m17VoiceTxStart(&encoder), "TX could not start for hardware gain");
	key_up(1000);
	tx_block(1000);
	CHECK(board_gain == 6 && got_gain(1000, codec(1.0)), "hardware gain was also applied to PCM: %.1f", encoded_rms);
	m17VoiceTxStop();

	mock_radio.mic_pcm_db = 4;
	CHECK(m17VoiceTxStart(&encoder), "TX could not start for the board PCM trim");
	key_up(1000);
	tx_block(1000);
	CHECK(got_gain(1000, codec(1585 / 1000.0)), "the board PCM trim was not applied once: %.1f", encoded_rms);
	m17VoiceEnd();
}

static bool gate_on;
static unsigned gate_starts;

static bool test_gate(bool tx_start)
{
	gate_starts += tx_start;
	return gate_on;
}

// The mic gate (m17VoiceSetMicGate, a beep's echo on the radio): a live block while it is on goes to the encoder as
// silence and is counted; the next live block gets the full gain, the high-pass and limiter untouched by the silence.
// The key-up's held blocks are silent anyway and aren't counted
static void test_tx_mic_gate(void *scratch, void *state, void *queues)
{
	m17_voice_counts_t c;

	begin_at(scratch, state, queues);
	m17VoiceSetMicGate(test_gate);
	gate_starts = 0;
	radio_set_mic_gain(8);
	CHECK(m17VoiceTxStart(&encoder), "TX could not start for the mic gate");
	gate_on = true;
	key_up(1000);
	gate_on = false;
	tx_block(1000);
	CHECK(got_gain(1000, codec(1996 / 1000.0)), "before the gate: %.1f", encoded_rms);
	gate_on = true;
	for (int i = 0; i < 3; i++) {
		tx_block(1000);
		CHECK(encoded_rms == 0, "gated block %d reached the encoder: %.1f", i, encoded_rms);
	}
	gate_on = false;
	tx_block(1000);
	CHECK(got_gain(1000, codec(1996 / 1000.0)), "after the gate: %.1f", encoded_rms);
	session_counts(&c);
	CHECK(c.tx_mic_muted == 3 && c.tx_mic_held == MICLIMIT_KEYUP_BLOCKS && miclimit_q8_db(c.tx_mic_low_q8) == 6 + M17_VOICE_CODEC_DB,
	      "muted %u held %u low %u", c.tx_mic_muted, c.tx_mic_held, c.tx_mic_low_q8);
	CHECK(gate_starts == 1, "tx_start %u times in one transmission", gate_starts);	// it lifts the last one's mute
	m17VoiceSetMicGate(NULL);
	m17VoiceEnd();
	radio_set_mic_gain(MIC_GAIN_UNITY);
}

// The high-pass sits before the limiter, so a quiet, clean mic still gets the whole +12 dB, and the m17_cal figures
// show it: raw peak, the encoder's peak, and a lowest gain of +12 dB and Codec 2's input gain (no limiting)
static void test_tx_quiet_gain(void *scratch, void *state, void *queues)
{
	m17_voice_counts_t c;

	begin_at(scratch, state, queues);
	mock_radio.mic_gain = NULL;
	mock_radio.mic_pcm_db = 12;
	radio_set_mic_gain(MIC_GAIN_UNITY);
	CHECK(m17VoiceTxStart(&encoder), "TX could not start for +12 dB");
	m17VoiceTxKeyed();
	for (int i = 0; i < 30; i++)
		tx_block(500);
	CHECK(got_gain(500, codec(1019 / 256.0)), "a quiet mic did not get +12 dB: %.1f", encoded_rms);
	session_counts(&c);
	double enc = 500 * codec(1019 / 256.0);	// the filter's start on a sine adds about 5 % to the peak
	CHECK(c.tx_mic_peak == 500 && miclimit_q8_db(c.tx_mic_low_q8) == 12 + M17_VOICE_CODEC_DB &&
	      c.tx_enc_peak > 0.95 * enc && c.tx_enc_peak < 1.08 * enc, "mic figures peak %u enc %u low %u", c.tx_mic_peak, c.tx_enc_peak, c.tx_mic_low_q8);
	m17VoiceEnd();
	mock_radio.mic_pcm_db = 0;
}

// One mic block: the route's offset from sample `from` on (the switch moving mid-block), with a 1 kHz sine on it
static void tx_route_block(int from, int16_t offset, int16_t amplitude)
{
	int16_t mic[AUDIO_BLOCK_SAMPLES];

	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
		mic[i] = (int16_t)(i >= from ? offset + sine_1k(amplitude, i) : 0);
		spk[i] = 123;
	}
	in_callback = true;
	pcm_cb(mic, spk, pcm_ctx);
	in_callback = false;
}

// Key-up as the radio does it: the stream starts in transmit preparation on the dead route (0), the board's tx()
// moves the mic switch, a step of 20k on this radio's ADC, and the radio task then says the board keyed. The step
// lands in the block the callback first sees the flag in, or (the switch moved after that block's interrupt) the
// next. At +18 dB, as one radio runs (mic_pcm_db 12 and step 8), it would cut the limiter to about +3 dB and come out
// of the high-pass as a click. Held, the encoder sees silence, then the speech at the full gain from its first
// block: no burst, and the limiter never leaves its set gain (so its recovery time is nil)
static void test_tx_keyup_step(void *scratch, void *state, void *queues)
{
	const uint16_t set = miclimit_db_q8(18), enc_set = miclimit_add_db(set, M17_VOICE_CODEC_DB);
	m17_voice_counts_t c;

	for (int late = 0; late < 2; late++) {
		begin_at(scratch, state, queues);
		mock_radio.mic_gain = NULL;
		mock_radio.mic_pcm_db = 12;
		radio_set_mic_gain(8);
		CHECK(radio_mic_pcm_q8() == set, "the gain is %u, not +18 dB", radio_mic_pcm_q8());
		CHECK(m17VoiceTxStart(&encoder), "TX could not start");
		encoded_peak = 0;
		for (int i = 0; i < 4; i++)
			tx_route_block(AUDIO_BLOCK_SAMPLES, 0, 0);	// before tx(): the dead route, held however long
		m17VoiceTxKeyed();
		if (late)
			tx_route_block(AUDIO_BLOCK_SAMPLES, 0, 0);	// the switch moved after this block's interrupt
		tx_route_block(97, 20000, 300);			// the step, mid-block
		for (int i = late + 1; i < (int)MICLIMIT_KEYUP_BLOCKS; i++)
			tx_route_block(0, 20000, 300);
		CHECK(encoded_peak == 0, "late %d: the key-up reached the encoder: peak %d", late, encoded_peak);
		tx_route_block(0, 20000, 300);			// the first live block
		CHECK(got_gain(300, enc_set / 256.0), "late %d: the first live block got %.1f, not the full +18 dB", late,
		      encoded_rms);
		for (int i = 0; i < 49; i++)
			tx_route_block(0, 20000, 300);
		session_counts(&c);
		// Within 10 % of the sine's own peak at the full gain: the filter's start on a sine adds about 5 %
		CHECK(encoded_peak <= (int)(300 * enc_set / 256.0 * 1.1), "late %d: a burst at the encoder: peak %d", late,
		      encoded_peak);
		CHECK(c.tx_mic_low_q8 == enc_set, "late %d: the limiter left its set gain: lowest %u", late, c.tx_mic_low_q8);
		CHECK(c.tx_mic_held == 4u + MICLIMIT_KEYUP_BLOCKS && c.tx_mic_hold_peak == 20300,
		      "late %d: held %u blocks, their peak %u", late, c.tx_mic_held, c.tx_mic_hold_peak);
		CHECK(c.tx_mic_peak == 20300 && c.tx_mic_dc == 20000, "late %d: live peak %u, offset %d", late,
		      c.tx_mic_peak, c.tx_mic_dc);
		// AC only: the sine's 212 RMS, -43.8 dBFS, without the offset (300, not 600: at +18 dB and M17's codec gain
		// a 600 sine on the step's decaying offset would reach the limiter)
		CHECK(c.tx_mic_windows == 10 && c.tx_mic_rms_db >= -45 && c.tx_mic_rms_db <= -43,
		      "late %d: %u windows at %d dBFS", late, c.tx_mic_windows, c.tx_mic_rms_db);
		m17VoiceEnd();
	}
	radio_set_mic_gain(MIC_GAIN_UNITY);
	mock_radio.mic_pcm_db = 0;
}

// The 2026-11-29 over's figures (cable out): a standing offset of 2749, a full-scale step in the held blocks
// (hold_peak 32768) and speech a few hundred LSB on the offset, which read tx_mic_low_db 12 with tx_enc_peak 955. The
// high-pass is seeded on the first live sample, so the offset makes no step at release, and the held step never
// reaches the limiter: at both set gains the lowest gain is the set one. A cut needs a block the limiter takes to its
// ceiling (28000), which tx_enc_peak would show, so 12 with a peak of 955 is a set gain of +12 dB, not a cut from +18.
// (That build had no codec input gain: here both gains, and so the encoder's peak, carry M17_VOICE_CODEC_DB on top)
static void test_tx_offset_keyup(void *scratch, void *state, void *queues)
{
	static const uint8_t steps[2] = { 8, MIC_GAIN_UNITY };	// +18 dB and +12 dB with mic_pcm_db 12
	m17_voice_counts_t c;

	for (int k = 0; k < 2; k++) {
		const uint16_t set = miclimit_db_q8(k == 0 ? 18 : 12);
		const int16_t amp = k == 0 ? 120 : 240;	// both give the radio's encoder peak of about 955

		begin_at(scratch, state, queues);
		mock_radio.mic_gain = NULL;
		mock_radio.mic_pcm_db = 12;
		radio_set_mic_gain(steps[k]);
		CHECK(radio_mic_pcm_q8() == set, "step %u: the gain is %u", steps[k], radio_mic_pcm_q8());
		CHECK(m17VoiceTxStart(&encoder), "TX could not start");
		encoded_peak = 0;
		tx_route_block(AUDIO_BLOCK_SAMPLES, 0, 0);	// before tx()
		m17VoiceTxKeyed();
		tx_route_block(40, -32000, 700);		// the step to full scale, mid-block
		tx_route_block(0, -20000, 700);			// still settling
		tx_route_block(0, 2749, amp);			// settled, still held
		CHECK(encoded_peak == 0, "set %u: the key-up reached the encoder: peak %d", set, encoded_peak);
		for (int i = 0; i < 100; i++)
			tx_route_block(0, 2749, amp);
		session_counts(&c);
		CHECK(c.tx_mic_low_q8 == miclimit_add_db(set, M17_VOICE_CODEC_DB), "set %u: the limiter cut to %d dB", set,
		      miclimit_q8_db(c.tx_mic_low_q8));
		CHECK(c.tx_enc_peak <= (unsigned)(amp * codec(set / 256.0) * 1.1) && c.tx_enc_peak > codec(900) &&
		      c.tx_enc_peak < codec(1010),
		      "set %u: encoder peak %u", set, c.tx_enc_peak);
		CHECK(c.tx_mic_hold_peak == 32700 && c.tx_mic_peak == (uint16_t)(2749 + amp) && c.tx_mic_dc == 2749,
		      "set %u: hold peak %u, live peak %u, offset %d", set, c.tx_mic_hold_peak, c.tx_mic_peak, c.tx_mic_dc);
		m17VoiceEnd();
	}
	radio_set_mic_gain(MIC_GAIN_UNITY);
	mock_radio.mic_pcm_db = 0;
}

// A key-up's first stream frames are built before the first mic block: the priming, not underruns (review 111
// finding 8). The first unfilled pair after a pair has been queued is one
static void test_tx_priming(void *scratch, void *state, void *queues)
{
	m17_voice_counts_t c;

	begin_at(scratch, state, queues);
	CHECK(m17VoiceTxStart(&encoder), "TX could not start");
	expect_underfill();	// prime: no block yet
	tx_block(100);
	expect_underfill();	// one codec frame, no pair yet
	tx_block(100);
	tx_block(100);
	expect_underfill();	// three: not yet the lead
	session_counts(&c);
	CHECK(c.tx_underruns == 0, "the priming counted %u underruns", (unsigned)c.tx_underruns);
	key_up(100);		// 4-6, not queued
	tx_block(100);		// 7
	expect_pair(1, 2);
	tx_block(100);
	expect_pair(3, 7);
	expect_underfill();
	session_counts(&c);
	CHECK(c.tx_underruns == 1, "an underfill after the first pair counted %u", (unsigned)c.tx_underruns);
	m17VoiceEnd();
}

// The engine's next frame as a stream frame: its number and its two codec frames' first bytes
static void next_stream(m17_engine_t *e, uint16_t *fn, uint8_t *a, uint8_t *b)
{
	uint8_t frame[M17_FRAME_SYMS / 4], lich, chunk[5], pl[16];
	m17_fec_work_t w;
	int errs = -1;

	CHECK(m17_engine_tx_read(e, frame, sizeof frame) == sizeof frame, "the engine had no frame");
	CHECK(m17_stream_decode(frame + 2, &w, &lich, chunk, fn, pl, &errs) >= 0, "a stream frame did not decode");
	*a = pl[0];
	*b = pl[8];
}

// PTT release, in the radio's order (radio_m17.c m17_tx_stop): the voice path is released, then the engine is
// stopped. The speech queued at release, and the encoder's delayed block, go out before the end of transmission:
// the last of it carries the end bit (review 111 finding 6, report 109's scenario). Before, the queue and the delayed
// block were dropped and the end frame was the zero-input frame 000009439ce42108 twice
static void test_tx_release(void *scratch, void *state, void *queues)
{
	static const uint8_t silence_frame[8] = { 0x00, 0x00, 0x09, 0x43, 0x9c, 0xe4, 0x21, 0x08 };
	m17_engine_cfg_t cfg = { .tx_kind = M17_TX_VOICE, .silence = silence_frame, .own = 1, .dst = 2 };
	m17_engine_t e;
	m17_voice_counts_t c;
	uint8_t buf[2 * (M17_FRAME_SYMS / 4)], a, b;
	uint16_t fn;

	begin_at(scratch, state, queues);
	m17_engine_init(&e, &cfg, hk, NULL);
	CHECK(m17VoiceTxStart(&encoder) && m17_engine_tx_start(&e, 0, NULL, 0), "TX could not start");
	CHECK(m17_engine_tx_read(&e, buf, sizeof buf) == sizeof buf, "preamble and link setup");
	key_up(1000);					// blocks 1-3 (held silent: frames still flow)
	tx_block(1000);					// 4: the lead is in
	next_stream(&e, &fn, &a, &b);
	CHECK(fn == 0 && a == 1 && b == 2, "frame 0: %04x %u/%u", fn, a, b);
	tx_block(1000);					// 5: 3, 4, 5 queued
	m17VoiceTxRelease();
	m17_engine_tx_stop(&e);
	next_stream(&e, &fn, &a, &b);
	CHECK(fn == 1 && a == 3 && b == 4, "the frame after release: %04x %u/%u", fn, a, b);
	tx_block(1000);					// the release block: the flush (6) makes 5, 6
	m17VoicePoll();
	CHECK(!running && stops == 1, "the drained voice path left the mic running");
	next_stream(&e, &fn, &a, &b);
	CHECK(fn == 0x8002 && a == 5 && b == 6, "the last frame: %04x %u/%u, not the speech queued at release", fn, a,
	      b);
	CHECK(m17_engine_tx_read(&e, buf, sizeof buf) == M17_FRAME_SYMS / 4 && buf[0] == 0x55 && buf[1] == 0x5D,
	      "no end of transmission after the speech");
	session_counts(&c);
	CHECK(c.tx_encoded == 6 && c.tx_dropped == 0 && c.tx_underruns == 0, "encoded %u dropped %u underruns %u",
	      (unsigned)c.tx_encoded, (unsigned)c.tx_dropped, (unsigned)c.tx_underruns);
	m17VoiceTxStop();				// the transmission's end (m17_tx_clear)
	CHECK(stops == 1 && !m17VoiceStreaming() && m17VoiceBenchEnter(), "the end did not release the voice path");
	m17VoiceBenchLeave();

	// An even queue at release takes a pad block after the flush; a full one waits for the engine
	begin_at(scratch, state, queues);
	m17_engine_init(&e, &cfg, hk, NULL);
	CHECK(m17VoiceTxStart(&encoder) && m17_engine_tx_start(&e, 0, NULL, 0), "TX could not restart");
	CHECK(m17_engine_tx_read(&e, buf, sizeof buf) == sizeof buf, "preamble and link setup");
	key_up(1000);					// 1-3
	for (int i = 0; i < 5; i++)
		tx_block(1000);				// 4-8: the queue is full
	m17VoiceTxRelease();
	m17_engine_tx_stop(&e);
	tx_block(1000);					// full: waits
	next_stream(&e, &fn, &a, &b);			// the silent pair 1, 2 gives way
	CHECK(fn == 0 && a == 3 && b == 4, "first after release: %04x %u/%u", fn, a, b);
	tx_block(1000);					// the flush, 9
	tx_block(1000);					// the pad, 10
	tx_block(1000);					// drained: nothing more
	for (int i = 1; i < 4; i++) {
		next_stream(&e, &fn, &a, &b);
		CHECK(fn == (i == 3 ? 0x8000 | i : i) && a == 3 + 2 * i && b == 4 + 2 * i,
		      "after release, frame %d: %04x %u/%u", i, fn, a, b);
	}
	session_counts(&c);
	CHECK(c.tx_encoded == 10 && c.tx_dropped == 0, "encoded %u dropped %u", (unsigned)c.tx_encoded,
	      (unsigned)c.tx_dropped);
	m17VoiceEnd();

	// Released before any mic block: nothing to flush, and the end goes out at once
	begin_at(scratch, state, queues);
	m17_engine_init(&e, &cfg, hk, NULL);
	CHECK(m17VoiceTxStart(&encoder) && m17_engine_tx_start(&e, 0, NULL, 0), "TX could not restart");
	CHECK(m17_engine_tx_read(&e, buf, sizeof buf) == sizeof buf, "preamble and link setup");
	m17VoiceTxRelease();
	m17_engine_tx_stop(&e);
	tx_block(1000);
	next_stream(&e, &fn, &a, &b);
	CHECK(fn == 0x8000, "an empty release did not end at once: %04x", fn);
	session_counts(&c);
	CHECK(c.tx_encoded == 0, "an empty release encoded %u blocks", (unsigned)c.tx_encoded);
	// A key-up before that transmission's end starts afresh
	CHECK(m17VoiceTxStart(&encoder), "a key-up after a release did not start");
	tx_block(1000);
	key_up(1000);
	tx_block(1000);
	expect_pair(1, 2);
	m17VoiceEnd();
}

// One over against the clock, in ms from keying. The audio task takes a mic block every 20 ms, from pre ms before
// keying; the engine pulls a pair at first, then 30, 30 and 60 ms apart (a 192-symbol frame in 144-symbol chunks,
// from any point of that cycle) or every 40 ms (the soft modem), each pull up to jitter ms late
typedef struct {
	int pre, phase, first, cycle, jitter;	// cycle: 0-2 the chunk cycle's starting point, 3 the soft modem
	int stall_at, stall_ms;			// the pulls due in stall_ms from stall_at wait for its end, then come at once
	int end;				// ms, the over's end
} over_t;

typedef struct {
	int blocks, first_live;			// mic blocks taken, and the first that was the mic
	int sent_live;				// the newest block sent
	int gaps;				// live blocks left out of what was sent
	int silent;				// pulls that got nothing, after the first pair
	int delay_max;				// ms from a live block to the pull that sent it
	long delay_sum, delay_n;		// ... and of those taken after the first second
} over_res_t;

static over_res_t run_over(void *scratch, void *state, void *queues, const over_t *o)
{
	static const int cycle[4][3] = { { 30, 30, 60 }, { 30, 60, 30 }, { 60, 30, 30 }, { 40, 40, 40 } };
	int at[256] = { 0 };
	over_res_t r = { 0 };
	bool keyed = false, sent = false;
	int held = 0, pulls = 0, due = o->first, pull_at = o->first;
	uint32_t seed = (uint32_t)(o->first * 7 + o->pre * 3 + o->phase + 1);

	begin_at(scratch, state, queues);
	CHECK(m17VoiceTxStart(&encoder), "TX could not start");
	for (int t = -o->pre; t < o->end; t++) {
		if (t >= 0 && !keyed) {
			m17VoiceTxKeyed();
			keyed = true;
		}
		if ((t + o->pre) % 20 == o->phase) {
			at[++r.blocks] = t;
			tx_block(1000);
			if (keyed && held < (int)MICLIMIT_KEYUP_BLOCKS)
				held++;
			else if (keyed && r.first_live == 0)
				r.first_live = r.blocks;
		}
		while (t >= pull_at) {
			uint8_t bits[2][8];

			if (hk->tx_voice(bits, NULL)) {
				for (int k = 0; k < 2; k++) {
					int n = bits[k][0];

					if (r.first_live == 0 || n < r.first_live)
						continue;
					r.gaps += r.sent_live == 0 ? n - r.first_live : n - r.sent_live - 1;
					r.sent_live = n;
					r.delay_max = t - at[n] > r.delay_max ? t - at[n] : r.delay_max;
					if (at[n] > 1000) {
						r.delay_sum += t - at[n];
						r.delay_n++;
					}
				}
				sent = true;
			} else if (sent) {
				r.silent++;
			}
			due += cycle[o->cycle][pulls++ % 3];
			seed = seed * 1103515245u + 12345u;
			pull_at = due + (o->jitter != 0 ? (int)((seed >> 16) % (unsigned)(o->jitter + 1)) : 0);
			if (due >= o->stall_at && due < o->stall_at + o->stall_ms && pull_at < o->stall_at + o->stall_ms)
				pull_at = o->stall_at + o->stall_ms;	// no pull is later than stall_ms (jitter under it)
		}
	}
	return r;
}

static over_res_t check_over(void *scratch, void *state, void *queues, const over_t *o, const char *what)
{
	over_res_t r = run_over(scratch, state, queues, o);
	m17_voice_counts_t c;

	session_counts(&c);
	// The newest live block sent is at most the queue behind the newest taken, so nothing stopped going out
	bool ok = r.gaps == 0 && r.silent == 0 && c.tx_dropped == 0 && c.tx_underruns == 0 &&
		  r.blocks - r.sent_live <= 8;
	CHECK(ok, "%s: pre %d phase %d first %d cycle %d jitter %d stall %d: %d live lost, %d silent, dropped %u, underruns %u, "
	      "sent to %d of %d", what, o->pre, o->phase, o->first, o->cycle, o->jitter, o->stall_ms, r.gaps, r.silent,
	      (unsigned)c.tx_dropped, (unsigned)c.tx_underruns, r.sent_live, r.blocks);
	m17VoiceEnd();
	return r;
}

// The report that found the fault (2026-12-30): one block before keying, the three held ones and two live ones before
// the first pull. The live blocks (5 and 6) go out
static void test_tx_keyup_live(void *scratch, void *state, void *queues)
{
	bool got[16] = { false };
	uint8_t bits[2][8];

	begin_at(scratch, state, queues);
	CHECK(m17VoiceTxStart(&encoder), "TX could not start");
	tx_block(100);
	key_up(100);
	tx_block(100);	// 5
	tx_block(100);	// 6
	for (int p = 0; p < 4; p++) {
		if (hk->tx_voice(bits, NULL))
			for (int k = 0; k < 2; k++)
				got[bits[k][0] & 15] = true;
		tx_block(100);
		tx_block(100);
	}
	CHECK(got[5] && got[6], "the first live blocks were not sent: 5 %d, 6 %d", got[5], got[6]);
	m17VoiceEnd();
}

// Any first pull from 0 to 150 ms after keying, on both pull patterns: no live block lost and, once a first pair has
// gone out, no silent stream frame
static void test_tx_keyup_pulls(void *scratch, void *state, void *queues)
{
	static const int pre[] = { 0, 20, 40, 100, 300 }, phase[] = { 0, 7, 13, 19 };
	int delay = 0;
	long sum = 0, n = 0;	// a pull that needed no wait: the delay after the first second

	for (int first = 0; first <= 150; first += 5)
		for (unsigned i = 0; i < sizeof pre / sizeof pre[0]; i++)
			for (unsigned j = 0; j < sizeof phase / sizeof phase[0]; j++)
				for (int cy = 0; cy < 4; cy++)
					for (int jitter = 0; jitter <= 15; jitter += 5) {
						over_t o = { pre[i], phase[j], first, cy, jitter, 0, 0, 1500 };
						over_res_t r = check_over(scratch, state, queues, &o, "key-up");

						delay = r.delay_max > delay ? r.delay_max : delay;
						if (first >= 75 && first <= 120) {
							sum += r.delay_sum;
							n += r.delay_n;
						}
					}
	// The first live block waits for the first pull (150 ms less its own 60), and the queue it left drains no later
	CHECK(delay <= 145, "a live block waited %d ms", delay);
	// As long as with the four-block queue, which got there by dropping speech: 42 to 55 ms
	CHECK(n > 0 && sum / n <= 58, "a live block waited %ld ms on average", n > 0 ? sum / n : 0);
}

// Late in an over the modem task is held up and then takes what it owes. The limits of docs/spec/m17.md 9.3, at every
// audio phase: nothing is dropped with pulls up to 50 ms late after a first pull up to 120 ms after keying, or up to
// 25 ms late after a later first pull, which leaves more queued
static void test_tx_late_pulls(void *scratch, void *state, void *queues)
{
	static const int late[] = { 10, 20, 25, 30, 40, 45, 50 };
	int before = failures;

	enc_quick = true;
	for (int first = 0; first <= 150; first += 5)
		for (unsigned i = 0; i < sizeof late / sizeof late[0]; i++) {
			if (first > 120 && late[i] > 25)
				break;
			// the hold-up from every part of the 120 ms pull cycle; stop at the first few failures
			for (int phase = 0; phase < 20; phase++)
				for (int cy = 0; cy < 4; cy++)
					for (int at = 400; at < 520 && failures < before + 8; at += 10) {
						over_t o = { 40, phase, first, cy, 8, at, late[i], at + late[i] + 200 };

						check_over(scratch, state, queues, &o, "late pull");
					}
		}
	enc_quick = false;
}

// The first pair waits for four queued blocks, or three with speech among them. Silent pairs leave the tail while three
// stay, or four after a pull that had to wait. The held silence beyond three blocks is not queued and is no drop, and a
// PTT release sends what there is
static void test_tx_lead(void *scratch, void *state, void *queues)
{
	m17_voice_counts_t c;

	begin_at(scratch, state, queues);
	CHECK(m17VoiceTxStart(&encoder), "TX could not start");
	for (int i = 0; i < 12; i++)
		tx_block(100);	// 1-12, all held: 1-3 queued
	expect_underfill();	// three, all silent
	tx_block(100);
	expect_underfill();
	session_counts(&c);
	CHECK(c.tx_encoded == 13 && c.tx_dropped == 0 && c.tx_underruns == 0, "held: encoded %u dropped %u underruns %u",
	      (unsigned)c.tx_encoded, (unsigned)c.tx_dropped, (unsigned)c.tx_underruns);
	key_up(100);		// 14-16, not queued
	tx_block(100);		// 17, live: four queued
	expect_pair(1, 2);
	m17VoiceEnd();

	// Three queued, one of them live: they go without waiting
	begin_at(scratch, state, queues);
	CHECK(m17VoiceTxStart(&encoder), "TX could not restart");
	tx_block(100);
	tx_block(100);		// 1, 2 held
	m17VoiceTxKeyed();
	for (int i = 0; i < 3; i++)
		tx_block(100);	// 3 held and queued, 4 and 5 held and not
	expect_underfill();	// three, all silent
	m17VoiceEnd();
	begin_at(scratch, state, queues);
	CHECK(m17VoiceTxStart(&encoder), "TX could not restart");
	m17VoiceTxKeyed();
	tx_block(100);
	tx_block(100);		// 1, 2 held and queued
	tx_block(100);		// 3 the same
	tx_block(100);		// 4 live
	tx_block(100);		// 5 live: 1, 2, 3, 4, 5
	expect_pair(3, 4);	// the first pull: three stay behind the skip
	m17VoiceEnd();

	// A pull that finds the queue empty (the priming, at key-up) has not waited for a block: three still do
	begin_at(scratch, state, queues);
	CHECK(m17VoiceTxStart(&encoder), "TX could not restart");
	expect_underfill();
	m17VoiceTxKeyed();
	for (int i = 0; i < 5; i++)
		tx_block(100);	// 1-3 held, 4 and 5 live
	expect_pair(3, 4);
	m17VoiceEnd();

	// The same five after a pull that waited: skipping would leave three, so the held pair goes out
	begin_at(scratch, state, queues);
	CHECK(m17VoiceTxStart(&encoder), "TX could not restart");
	m17VoiceTxKeyed();
	tx_block(100);
	expect_underfill();
	for (int i = 0; i < 4; i++)
		tx_block(100);	// 2-5
	expect_pair(1, 2);
	m17VoiceEnd();

	// After the wait, four stay: six queued skip one pair
	begin_at(scratch, state, queues);
	CHECK(m17VoiceTxStart(&encoder), "TX could not restart");
	tx_block(100);
	expect_underfill();
	key_up(100);		// 2, 3 queued, 4 not
	for (int i = 0; i < 3; i++)
		tx_block(100);	// 5-7
	expect_pair(3, 5);
	m17VoiceEnd();

	// Released with two queued: they go, and the release block's flush after them
	begin_at(scratch, state, queues);
	CHECK(m17VoiceTxStart(&encoder), "TX could not restart");
	tx_block(100);
	tx_block(100);
	expect_underfill();
	m17VoiceTxRelease();
	expect_pair(1, 2);
	m17VoiceEnd();
}

// A release with the queue at its fullest: all of it, the flush and the pad go out, the end bit on the last pair
static void test_tx_release_full(void *scratch, void *state, void *queues)
{
	static const uint8_t silence_frame[8] = { 0x00, 0x00, 0x09, 0x43, 0x9c, 0xe4, 0x21, 0x08 };
	m17_engine_cfg_t cfg = { .tx_kind = M17_TX_VOICE, .silence = silence_frame, .own = 1, .dst = 2 };
	m17_engine_t e;
	m17_voice_counts_t c;
	uint8_t buf[2 * (M17_FRAME_SYMS / 4)], a, b;
	uint16_t fn;

	// odd: the release finds the queue full, or one short and the flush fills it
	for (int odd = 0; odd < 2; odd++) {
		begin_at(scratch, state, queues);
		m17_engine_init(&e, &cfg, hk, NULL);
		CHECK(m17VoiceTxStart(&encoder) && m17_engine_tx_start(&e, 0, NULL, 0), "TX could not start");
		CHECK(m17_engine_tx_read(&e, buf, sizeof buf) == sizeof buf, "preamble and link setup");
		key_up(1000);			// 1-3
		tx_block(1000);			// 4
		next_stream(&e, &fn, &a, &b);
		CHECK(a == 1 && b == 2, "odd %d: first pair %u/%u", odd, a, b);
		for (int i = 0; i < 6 - odd; i++)
			tx_block(1000);		// to 10, or to 9: the modem task is held up
		m17VoiceTxRelease();
		m17_engine_tx_stop(&e);
		int frames = 0, next = 3;

		do {
			tx_block(1000);		// the release blocks, as the queue has room
			next_stream(&e, &fn, &a, &b);
			CHECK(a == next && b == next + 1, "odd %d frame %d: blocks %u/%u", odd, frames, a, b);
			next += 2;
			frames++;
		} while ((fn & 0x8000u) == 0 && frames < 12);
		// Full: 4 pairs, then the flush and the pad. One short: the flush fills the queue, and no pad. Either way within
		// the engine's limit
		CHECK(frames == 5 - odd && (fn & 0x8000u) != 0 && frames - 1 <= M17_TX_DRAIN_FRAMES,
		      "odd %d: %d frames to the end bit", odd, frames);
		session_counts(&c);
		CHECK(c.tx_dropped == 0, "odd %d: dropped %u", odd, (unsigned)c.tx_dropped);
		m17VoiceEnd();
	}
}

// A long over with a backlog at the tail: the block numbers wrap, and every block still goes out, in order
static void test_tx_long_over(void *scratch, void *state, void *queues)
{
	uint8_t bits[2][8];
	uint8_t next = 3;
	int bad = 0;

	begin_at(scratch, state, queues);
	CHECK(m17VoiceTxStart(&encoder), "TX could not start");
	key_up(100);		// 1-3 queued
	tx_block(100);		// 4
	tx_block(100);		// 5
	tx_block(100);		// 6: the first pull skips 1 and 2
	tx_block(100);		// 7
	tx_block(100);		// 8
	for (int i = 0; i < 400; i++) {
		if (!hk->tx_voice(bits, NULL) || bits[0][0] != next || bits[1][0] != (uint8_t)(next + 1))
			bad++;
		next = (uint8_t)(next + 2);
		tx_block(100);
		tx_block(100);
	}
	CHECK(bad == 0, "%d of 400 pairs were not the next two blocks", bad);
	m17VoiceEnd();
}

// The modem task is held up over a release: it takes the full queue in one go, before the audio task has had a block
// to flush the encoder in. The flush still goes out with the end bit, after five stop frames that say more follows
static void test_tx_release_stalled(void *scratch, void *state, void *queues)
{
	static const uint8_t silence_frame[8] = { 0x00, 0x00, 0x09, 0x43, 0x9c, 0xe4, 0x21, 0x08 };
	m17_engine_cfg_t cfg = { .tx_kind = M17_TX_VOICE, .silence = silence_frame, .own = 1, .dst = 2 };
	m17_engine_t e;
	uint8_t buf[2 * (M17_FRAME_SYMS / 4)], a, b;
	uint16_t fn;

	begin_at(scratch, state, queues);
	m17_engine_init(&e, &cfg, hk, NULL);
	CHECK(m17VoiceTxStart(&encoder) && m17_engine_tx_start(&e, 0, NULL, 0), "TX could not start");
	CHECK(m17_engine_tx_read(&e, buf, sizeof buf) == sizeof buf, "preamble and link setup");
	key_up(1000);			// 1-3
	tx_block(1000);			// 4
	next_stream(&e, &fn, &a, &b);
	CHECK(a == 1 && b == 2, "first pair %u/%u", a, b);
	for (int i = 0; i < 6; i++)
		tx_block(1000);		// 5-10: the queue is full
	m17VoiceTxRelease();
	m17_engine_tx_stop(&e);
	for (int i = 0; i < 4; i++) {
		next_stream(&e, &fn, &a, &b);
		CHECK((fn & 0x8000u) == 0 && a == 3 + 2 * i && b == 4 + 2 * i, "owed frame %d: %04x %u/%u", i, fn, a, b);
	}
	next_stream(&e, &fn, &a, &b);	// nothing queued, the flush still to come: silence
	CHECK((fn & 0x8000u) == 0 && a == silence_frame[0] && b == silence_frame[0], "waiting for the flush: %04x %u/%u",
	      fn, a, b);
	tx_block(1000);			// the flush, 11
	tx_block(1000);			// the pad, 12
	next_stream(&e, &fn, &a, &b);
	CHECK((fn & 0x8000u) != 0 && a == 11 && b == 12, "the flushed block: %04x %u/%u", fn, a, b);
	m17VoiceEnd();
}

// The level figure on the off-air measure: the loudest 30 % of the 100 ms windows. Seven quiet windows and three
// loud ones read as the loud ones
static void test_tx_mic_level(void *scratch, void *state, void *queues)
{
	m17_voice_counts_t c;

	begin_at(scratch, state, queues);
	CHECK(m17VoiceTxStart(&encoder), "TX could not start");
	key_up(0);
	session_counts(&c);	// the previous transmission's figures go with this one's first block
	CHECK(c.tx_mic_windows == 0 && c.tx_mic_rms_db == INT16_MIN, "a level before a window: %d", c.tx_mic_rms_db);
	for (int w = 0; w < 10; w++)
		for (int i = 0; i < 5; i++)
			tx_route_block(0, -300, w < 7 ? 300 : 3000);	// 3000: 2121 RMS, -23.8 dBFS
	session_counts(&c);
	CHECK(c.tx_mic_windows == 10 && c.tx_mic_rms_db >= -25 && c.tx_mic_rms_db <= -23 && c.tx_mic_dc == -300,
	      "%u windows at %d dBFS, offset %d", c.tx_mic_windows, c.tx_mic_rms_db, c.tx_mic_dc);
	m17VoiceEnd();
}
#endif

// The receive FEC figures (m17v.fec_*): sum, peak, the histogram's edges, frames over the limit, a LICH failure
// played or not, and the LSF; a new call zeroes the call's and keeps the totals, a BERT lock keeps both
static void test_fec_counters(void *scratch, void *state, void *queues)
{
	m17_voice_fec_t call, tot, tot0;
	static const int errs[] = { 0, 1, 2, 3, 5, 6, 11, 12, 13 };

	begin_at(scratch, state, queues);
	m17VoiceFecReset();
	m17VoiceGetFec(&call, &tot);
	CHECK(call.frames == 0 && tot.frames == 0 && tot.lsf == 0, "reset left frames %u", (unsigned)tot.frames);
	rx.link = true;
	hk->rx_start(&rx, NULL);
	hk->rx_lsf_fec(7, NULL);
	for (unsigned i = 0; i < sizeof errs / sizeof errs[0]; i++)
		feed((uint16_t)(i + 1), errs[i], 1, 2);
	feed_lich_bad(20, 4, 3, 4);
	feed_lich_bad(21, 30, 5, 6);
	feed(22, -1, 0, 0);	// a failed decode: nothing to count
	m17VoiceGetFec(&call, &tot);
	CHECK(call.frames == 11 && call.sum == 0 + 1 + 2 + 3 + 5 + 6 + 11 + 12 + 13 + 4 + 30 && call.peak == 30,
	      "frames %u sum %u peak %u", (unsigned)call.frames, (unsigned)call.sum, (unsigned)call.peak);
	CHECK(call.hist[0] == 1 && call.hist[1] == 2 && call.hist[2] == 3 && call.hist[3] == 2 && call.hist[4] == 3,
	      "hist %u,%u,%u,%u,%u", (unsigned)call.hist[0], (unsigned)call.hist[1], (unsigned)call.hist[2],
	      (unsigned)call.hist[3], (unsigned)call.hist[4]);
	CHECK(call.over == 2 && call.lich_bad == 2 && call.lich_played == 1, "over %u lich %u played %u",
	      (unsigned)call.over, (unsigned)call.lich_bad, (unsigned)call.lich_played);
	CHECK(call.lsf == 1 && call.lsf_sum == 7 && call.lsf_peak == 7, "lsf %u", (unsigned)call.lsf);
	CHECK(memcmp(&call, &tot, sizeof call) == 0, "the totals differ from the only call's");
	tot0 = tot;

	rx.link = false;	// a BERT lock: not a call of ours
	hk->rx_start(&rx, NULL);
	m17VoiceGetFec(&call, &tot);
	CHECK(call.frames == 11, "a BERT lock cleared the call's figures");
	rx.link = true;
	hk->rx_start(&rx, NULL);
	feed(30, 9, 7, 8);
	m17VoiceGetFec(&call, &tot);
	CHECK(call.frames == 1 && call.sum == 9 && call.peak == 9 && call.hist[3] == 1 && call.lsf == 0,
	      "new call: frames %u sum %u", (unsigned)call.frames, (unsigned)call.sum);
	CHECK(tot.frames == tot0.frames + 1 && tot.sum == tot0.sum + 9 && tot.peak == 30 && tot.lsf == 1,
	      "totals: frames %u sum %u peak %u", (unsigned)tot.frames, (unsigned)tot.sum, (unsigned)tot.peak);
	m17VoiceFecReset();
	m17VoiceGetFec(&call, &tot);
	CHECK(call.frames == 0 && tot.frames == 0 && tot.peak == 0 && tot.hist[3] == 0, "reset");
	m17VoiceEnd();
}

// The m17_rx view at its widest values fits a debug link reply with the truncation mark's room to spare
static void test_fec_view_size(void)
{
	m17_voice_fec_t wide;
	char buf[1024];
	dl_text_t t;

	memset(&wide, 0xff, sizeof wide);
	dl_text_init(&t, buf, 1024 - 6 - 16);	// a reply's payload less its header and the truncation mark (debuglink.c)
	dl_text(&t, "section=m17_rx\n");
	debuglink_m17_fec_text(&t, &wide, &wide);
	CHECK(!t.full, "the m17_rx view at its widest values was cut at %u bytes", (unsigned)t.len);
	CHECK(strstr(buf, "m17v.last_fec_hist=4294967295,4294967295,4294967295,4294967295,4294967295\n") != NULL &&
	      strstr(buf, "\nm17v.lsf_peak=4294967295\n") != NULL && strstr(buf, "m17v.fec_limit=12\n") != NULL,
	      "keys:\n%s", buf);
	printf("# m17_rx view at its widest: %u bytes\n", (unsigned)t.len);
}

// One stream call on air through the framer, the M17 mode and the voice path: a frame whose LICH fails (three
// bits in one Golay word, which the head hook refuses, and four in another, which the decoder can't correct) still
// plays from its own payload, and the call goes on (report 134, fix 4)
static const air_sync_t *sync_of(uint8_t id)
{
	for (uint8_t i = 0; i < m17_air_mode.profile.nsyncs; i++)
		if (m17_air_mode.profile.sync[i].id == id)
			return &m17_air_mode.profile.sync[i];
	return NULL;
}

static uint8_t air_syms[8 * M17_FRAME_SYMS + M17_PREAMBLE_SYMS];
static uint32_t air_n;

static void emit_dibits(const uint8_t *bytes, uint16_t from, uint16_t n)
{
	for (uint16_t i = 0; i < n; i++)
		air_syms[air_n++] = air_sym_get(bytes, (uint16_t)(from + i));
}

static void emit_air(uint8_t id, const uint8_t pay[M17_PAYLOAD_BYTES])
{
	const air_sync_t *s = sync_of(id);

	if (s->flags & AIR_SYNC_START_ONLY) {
		uint8_t pre = s->syms[0];

		for (uint16_t i = 0; i < M17_PREAMBLE_SYMS - s->frame_at; i++)
			air_syms[air_n++] = air_sym_get(&pre, (uint16_t)(i & 3));
	}
	emit_dibits(s->syms, 0, s->nsyms);
	emit_dibits(pay, 0, M17_PAYLOAD_BITS / 2);
}

// Plain bit p sits at air bit qpp(p) after the interleaver; the randomizer does not move it
static void flip_plain(uint8_t pay[M17_PAYLOAD_BYTES], uint16_t plain)
{
	uint16_t a = m17_interleave_qpp(plain);

	pay[a >> 3] ^= (uint8_t)(0x80u >> (a & 7));
}

static void air_feed(air_framer_t *fr)
{
	uint32_t t_us = 1000000;

	for (uint32_t at = 0; at < air_n;) {
		uint8_t hard[48 / 4];
		int8_t soft[48];
		uint16_t n = (uint16_t)(air_n - at > 48 ? 48 : air_n - at);
		air_chunk_t c;

		memset(hard, 0, sizeof hard);
		memset(&c, 0, sizeof c);
		c.t_us = t_us;
		c.nsyms = n;
		c.sync_at = -1;
		c.hard = hard;
		c.soft = soft;
		for (uint16_t i = 0; i < n; i++) {
			air_sym_put(hard, i, air_syms[at + i]);
			soft[i] = (int8_t)(air_sym_level(air_syms[at + i]) * 32);
		}
		air_framer_rx(fr, &c);
		t_us += n * 208u;
		at += n;
	}
	air_n = 0;
}

static void test_lich_bad_plays(void *scratch, void *state, void *queues)
{
	static uint8_t fbuf[M17_FRAME_SYMS / 4];
	static int8_t fsoft[M17_FRAME_SYMS];
	static air_framer_t fr;
	uint8_t lsf[M17_LSF_BYTES], pay[M17_PAYLOAD_BYTES], pl[16];
	uint16_t type = M17_TYPE_STREAM | M17_TYPE_VOICE;
	m17_voice_fec_t call;
	int inits0;
	enum { FRAMES = 6 };

	begin_at(scratch, state, queues);
	m17_rx_init(&rx, hk, NULL);
	air_framer_init(&fr, &m17_air_mode, &rx, fbuf, fsoft, M17_FRAME_SYMS);
	memset(lsf, 0, sizeof lsf);
	memset(lsf, 0xff, M17_ADDR_BYTES);
	CHECK(m17_addr_encode("AB1CD", lsf + M17_ADDR_BYTES), "address");
	lsf[M17_LSF_TYPE_OFFSET] = (uint8_t)(type >> 8);
	lsf[M17_LSF_TYPE_OFFSET + 1] = (uint8_t)type;
	m17_lsf_encode(lsf, pay);
	emit_air(M17_SYNC_ID_LSF, pay);
	for (uint8_t k = 0; k < FRAMES; k++) {
		memset(pl, 0, sizeof pl);
		pl[0] = (uint8_t)(0x10 + 2 * k);
		pl[8] = (uint8_t)(0x11 + 2 * k);
		m17_stream_encode(lsf, k, k, pl, pay);
		if (k == 2) {
			for (uint16_t b = 0; b < 3; b++)	// LICH word 0: three bits, beyond the head hook's two
				flip_plain(pay, b);
		} else if (k == 3) {
			for (uint16_t b = 24; b < 28; b++)	// LICH word 1: four bits, beyond the code's three
				flip_plain(pay, b);
		}
		if (k == 3) {
			m17_fec_work_t w;
			uint8_t cnt, chunk[5], out[16];
			uint16_t fn;
			int lich_errs;
			int e = m17_stream_decode(pay, &w, &cnt, chunk, &fn, out, &lich_errs);

			CHECK(lich_errs < 0 && e == 0 && fn == 3 && memcmp(out, pl, sizeof pl) == 0,
			      "a frame with a failed LICH: lich %d errs %d frame %u", lich_errs, e, fn);
		}
		emit_air(M17_SYNC_ID_STREAM, pay);
	}
	inits0 = inits;
	air_feed(&fr);
	CHECK(rx.in_call && fr.stats.rejects == 0, "the call was not kept: in call %d rejects %u", rx.in_call,
	      (unsigned)fr.stats.rejects);
	m17VoicePoll();
	for (int i = 0; i < 2 * FRAMES + 1; i++)
		block();
	CHECK(inits == inits0 + 1, "the call restarted: %d decoder inits", inits - inits0);
	CHECK(nplayed == 2 * FRAMES, "played %d codec frames of %d", nplayed, 2 * FRAMES);
	for (int i = 0; i < nplayed && i < 2 * FRAMES; i++)
		CHECK(played[i] == 0x10 + i, "codec frame %d played %02x", i, played[i]);
	m17VoiceGetFec(&call, NULL);
	CHECK(call.frames == FRAMES && call.sum == 0 && call.lich_bad == 2 && call.lich_played == 2 && call.lsf == 1,
	      "fec: frames %u lich %u played %u lsf %u", (unsigned)call.frames, (unsigned)call.lich_bad,
	      (unsigned)call.lich_played, (unsigned)call.lsf);
	m17VoiceEnd();
}

int main(void)
{
	static uint64_t scratch[8];
	static uint64_t state[8];
	static uint64_t queues[(sizeof(m17_voice_queue_t) + 7) / 8];
	static uint64_t region[40];
	void *lent_q = (uint8_t *)region + 16;

	m17VoiceInit(&audio);
	hk = m17VoiceHooks();
	CHECK(hk->rx_voice_fec != NULL && hk->rx_packet == NULL, "hooks");

	test_playback(scratch, state, queues, "static");
	test_playback(region, region, lent_q, "lend");
	test_rules(scratch, state, queues);
	test_rollover(scratch, state, queues);
	test_retune(scratch, state, queues);
	test_decoder_lifetime(scratch, state, queues);
	test_bench(scratch, state, queues);
	test_rx_idle_stop(scratch, state, queues);
	test_rx_counters(scratch, state, queues);
	test_shed(scratch, state, queues);
	test_shed_never_feeds(scratch, state, queues);
	test_rx_counts_survive(scratch, state, queues);
	test_own_echo(scratch, state, queues);
	test_transitions(scratch, state, queues);
	test_fec_counters(scratch, state, queues);
	test_fec_view_size();
	test_lich_bad_plays(scratch, state, queues);
#if CONFIG_M17_STATIC_CODEC
	test_tx_queue(scratch, state, queues);
	test_tx_transitions(scratch, state, queues);
	test_tx_gain(scratch, state, queues);
	test_tx_quiet_gain(scratch, state, queues);
	test_tx_keyup_step(scratch, state, queues);
	test_tx_mic_gate(scratch, state, queues);
	test_tx_offset_keyup(scratch, state, queues);
	test_tx_mic_level(scratch, state, queues);
	test_tx_priming(scratch, state, queues);
	test_tx_release(scratch, state, queues);
	test_tx_release_full(scratch, state, queues);
	test_tx_release_stalled(scratch, state, queues);
	test_tx_keyup_live(scratch, state, queues);
	test_tx_lead(scratch, state, queues);
	test_tx_late_pulls(scratch, state, queues);
	test_tx_keyup_pulls(scratch, state, queues);
	test_tx_long_over(scratch, state, queues);
#else
	CHECK(hk->tx_voice == NULL && !m17VoiceTxStart(state), "decoder-only voice exposed an encoder");
#endif

	printf("# %s: %d checks, %s\n", CONFIG_M17_STATIC_CODEC ? "m17VoiceTxTest" : "m17VoiceTest",
	       checks, failures ? "FAILED" : "PASSED");
	return failures ? 1 : 0;
}
