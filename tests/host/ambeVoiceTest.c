// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DMR voice glue (core/dmr/ambe/ambeVoice.c) against a fake audio driver and a fake vocoder
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "voiceLevel.h"
#include "dsp/miclimit.h"

#include "dmr/ambe/ambeVoice.h"
#include "dmr/ambe/ambeFec.h"
#include "vocoder/ambe2_flags.h"

static int failures, checks;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// --- fakes ---
static audio_block_cb_t cb;
static int starts, stops, speaker_on, speaker_calls;
static bool fake_start(audio_block_cb_t c, void *ctx) { (void)ctx; cb = c; starts++; return true; }
// The tone is asked for, playing, or its frames are not yet pulled by the call stack (the source's busy: the over is
// held open for it after PTT)
static bool ambeVoiceTxToneBusy(void)
{
	const dmr_voice_source_t *s = ambeVoiceSource();
	return s->busy != NULL && s->busy(s->ctx);
}

static void fake_stop(void) { stops++; cb = NULL; }
static void fake_speaker(bool on) { speaker_on = on; speaker_calls++; }
static const hal_audio_t audio = { .start = fake_start, .stop = fake_stop, .speaker_pcm = fake_speaker };

// Vocoder: encode copies the low bit of the first 49 samples; decode writes the bits into samples 0..48 and a frame
// marker into sample 159
static int resets, decodes;
static bool fake_present(void) { return true; }
static void fake_reset(void) { resets++; }
static int enc_peak;	// the largest sample the encoder was given (after the mic gain)
static void fake_encode(const int16_t pcm[VOCODER_FRAME_SAMPLES], uint8_t bits[VOCODER_BITS])
{
	for (int i = 0; i < VOCODER_FRAME_SAMPLES; i++)
		enc_peak = pcm[i] > enc_peak ? pcm[i] : -pcm[i] > enc_peak ? -pcm[i] : enc_peak;
	for (int i = 0; i < VOCODER_BITS; i++)
		bits[i] = (uint8_t)(pcm[i] & 1);
}
static void fake_decode(const uint8_t bits[VOCODER_BITS], int16_t pcm[VOCODER_FRAME_SAMPLES])
{
	decodes++;
	memset(pcm, 0, VOCODER_FRAME_SAMPLES * sizeof(int16_t));
	for (int i = 0; i < VOCODER_BITS; i++)
		pcm[i] = bits[i];
	pcm[159] = 1000;
}
static const hal_vocoder_t vocoder = { fake_present, fake_reset, fake_encode, fake_decode, NULL, NULL, NULL, NULL, NULL };

// A vocoder with encode options, built as the AMBE+2 hosts are: set_options keeps the flags word, and each frame is
// two codec calls (two halves) that both pass it. Every call's flags are recorded
static uint32_t opt_flags = 0xDEADBEEFu;	// "never set" until set_options
static uint32_t opt_sets, opt_last_set;
static uint32_t calls_flags[64];
static int ncalls;
static uint32_t opt_options(void) { return AMBE2_OPTIONS; }
static void opt_set(uint32_t opts) { opt_sets++; opt_last_set = opts; opt_flags = ambe2_enc_flags(opts); }
static uint32_t opt_encode_flags(void) { return opt_flags; }
static void opt_encode(const int16_t pcm[VOCODER_FRAME_SAMPLES], uint8_t bits[VOCODER_BITS])
{
	const uint32_t flags = opt_flags;
	for (int h = 0; h < 2; h++)
		if (ncalls < 64)
			calls_flags[ncalls++] = flags;
	fake_encode(pcm, bits);
}
static const hal_vocoder_t opt_vocoder = {
	.present = fake_present, .reset = fake_reset, .encode = opt_encode, .decode = fake_decode,
	.options = opt_options, .set_options = opt_set, .encode_flags = opt_encode_flags,
};

static void makeFrame(int n, uint8_t bits[49], uint8_t frame[9])
{
	for (int i = 0; i < 49; i++)
		bits[i] = (uint8_t)(((n * 7 + i * 3) >> 2) & 1);
	bits[0] = (uint8_t)(n & 1);
	bits[1] = (uint8_t)((n >> 1) & 1);
	bits[2] = (uint8_t)((n >> 2) & 1);
	ambeFecEncode(bits, frame);
}

static int16_t mic[160], spk[160];

static void block(void)
{
	memset(spk, 0x55, sizeof spk);
	cb(mic, spk, NULL);
}

// A transmission's key-up (MICLIMIT_KEYUP_BLOCKS): blocks the encoder takes as silence while the board's mic route
// settles. Their frames are pulled and dropped
static void keyup(void)
{
	const dmr_voice_source_t *src = ambeVoiceSource();
	uint8_t f[9];
	for (unsigned n = 0; n < MICLIMIT_KEYUP_BLOCKS; n++) {
		block();
		while (src->next(f, src->ctx))
			;
	}
}

static bool spkIs(const uint8_t bits[49])
{
	if (spk[159] != 1000)
		return false;
	for (int i = 0; i < 49; i++)
		if (spk[i] != bits[i])
			return false;
	return true;
}

static bool spkSilent(void)
{
	for (int i = 0; i < 160; i++)
		if (spk[i] != 0)
			return false;
	return true;
}

static void testRx(void)
{
	const dmr_voice_sink_t *s = ambeVoiceSink();
	uint8_t bits[8][49], frame[9];

	s->begin(NULL, s->ctx);
	CHECK(starts == 1 && cb != NULL, "audio started on the first begin");
	block();
	CHECK(spkSilent() && resets == 1 && !speaker_on, "new call: reset, silent while priming");

	for (int n = 0; n < 2; n++) {
		makeFrame(n, bits[n], frame);
		s->frame(frame, s->ctx);
	}
	block();
	CHECK(spkSilent() && !speaker_on, "2 frames: still priming");
	makeFrame(2, bits[2], frame);
	frame[0] ^= 0x80;	// one corrected error
	s->frame(frame, s->ctx);
	block();
	CHECK(speaker_on && spkIs(bits[0]), "primed: speaker on, frame 0 plays");
	block();
	CHECK(spkIs(bits[1]), "frame 1");
	block();
	CHECK(spkIs(bits[2]), "frame 2 (with a corrected bit error)");

	// Underrun: repeat the last good frame up to 3 times, then silence
	block();
	CHECK(spkIs(bits[2]), "underrun 1 repeats");
	block();
	block();
	CHECK(spkIs(bits[2]), "underrun 3 repeats");
	block();
	CHECK(spkSilent(), "underrun 4 silent");

	// A frame with 4 errors in C0 and a lost frame are concealed
	makeFrame(3, bits[3], frame);
	s->frame(frame, s->ctx);
	makeFrame(4, bits[4], frame);
	for (int k = 0; k < 4; k++) {
		uint8_t a = ambeAirBitOfSeq((uint8_t)k);
		frame[a >> 3] ^= (uint8_t)(0x80 >> (a & 7));
	}
	s->frame(frame, s->ctx);
	s->lost(s->ctx);
	makeFrame(5, bits[5], frame);
	s->frame(frame, s->ctx);
	block();
	CHECK(spkIs(bits[3]), "frame 3");
	block();
	CHECK(spkIs(bits[3]), "bad frame 4 concealed with 3");
	block();
	CHECK(spkIs(bits[3]), "lost frame concealed with 3");
	block();
	CHECK(spkIs(bits[5]), "frame 5");

	ambe_voice_stats_t st;
	ambeVoiceGetStats(&st);
	CHECK(st.rx_underrun_at == 3, "underruns after the call's 3rd frame: %u", st.rx_underrun_at);
	CHECK(st.rx_peak == 1000, "decoded peak: the fake decoder's frame marker: %u", st.rx_peak);
	CHECK(st.rx_bad == 1 && st.rx_lost == 1 && st.rx_frames == 5 && st.rx_bit_errors == 1 && st.rx_underruns == 4,
	      "stats bad %u lost %u frames %u biterr %u underruns %u", st.rx_bad, st.rx_lost, st.rx_frames,
	      st.rx_bit_errors, st.rx_underruns);
	// Frames 0-2 fill a burst, frame 3 starts the next: the bad frame 4 is a burst's second
	CHECK(st.rx_bad_at[0] == 0 && st.rx_bad_at[1] == 1 && st.rx_bad_at[2] == 0, "bad by place %u,%u,%u",
	      st.rx_bad_at[0], st.rx_bad_at[1], st.rx_bad_at[2]);

	// End: drain what's queued, then speaker off
	makeFrame(6, bits[6], frame);
	s->frame(frame, s->ctx);
	s->end(s->ctx);
	block();
	CHECK(spkIs(bits[6]) && speaker_on, "drains after end");
	block();
	CHECK(spkSilent() && !speaker_on, "speaker off once drained");

	// Frames left from an old call are dropped when a new call starts
	int r0 = resets;
	makeFrame(7, bits[7], frame);
	s->begin(NULL, s->ctx);
	s->frame(frame, s->ctx);
	s->end(s->ctx);
	block();
	CHECK(resets == r0 + 1 && spkIs(bits[7]), "short call plays once ended, with a reset");
	block();
	CHECK(!speaker_on, "and ends");
}

static void testTx(void)
{
	const dmr_voice_source_t *src = ambeVoiceSource();
	uint8_t frame[9], bits[49];
	int r0 = resets;
	CHECK(!src->next(frame, src->ctx), "nothing before begin");
	block();
	CHECK(!src->next(frame, src->ctx), "no encoding while idle");

	src->begin(src->ctx);
	keyup();
	for (int n = 0; n < 3; n++) {
		for (int i = 0; i < 160; i++)
			mic[i] = (int16_t)((i * 5 + n) & 1 ? 301 : 300);
		block();
	}
	CHECK(resets == r0 + 1, "encoder reset at the start of a transmission");
	for (int n = 0; n < 3; n++) {
		CHECK(src->next(frame, src->ctx), "frame %d ready", n);
		int e = ambeFecDecode(frame, bits, NULL);
		int ok = e == 0;
		for (int i = 0; i < 49; i++)
			if (bits[i] != (((i * 5 + n) & 1) ? 1 : 0))
				ok = 0;
		CHECK(ok, "TX frame %d carries the encoded mic block", n);
	}
	CHECK(!src->next(frame, src->ctx), "queue empty");

	// Overflow when the stack doesn't pull
	for (int n = 0; n < AMBE_VOICE_QUEUE + 2; n++)
		block();
	ambe_voice_stats_t st;
	ambeVoiceGetStats(&st);
	CHECK(st.tx_overflows == 2, "tx overflows %u", st.tx_overflows);
	src->end(src->ctx);
	block();
	ambeVoiceGetStats(&st);
	uint32_t f = st.tx_frames;
	block();
	ambeVoiceGetStats(&st);
	CHECK(st.tx_frames == f, "no encoding after end");

	// Stale frames of the previous transmission are dropped at the next one
	src->begin(src->ctx);
	block();
	int got = 0;
	while (src->next(frame, src->ctx))
		got++;
	CHECK(got == 1, "only the new transmission's frame (%d)", got);
	src->end(src->ctx);
}

// Simplex: a transmission started while a call plays decodes nothing (a platform may keep both codec states in one
// block, hal_vocoder_t); the call goes on as silence, and the decoder starts fresh once the transmission is over. A call
// that begins during a transmission doesn't reset the codec then (that would reset the encoder too)
static void testSimplex(void)
{
	const dmr_voice_sink_t *s = ambeVoiceSink();
	const dmr_voice_source_t *src = ambeVoiceSource();
	uint8_t bits[8][49], frame[9];

	s->begin(NULL, s->ctx);
	for (int n = 0; n < 6; n++) {
		makeFrame(n, bits[n], frame);
		s->frame(frame, s->ctx);
	}
	block();
	CHECK(spkIs(bits[0]), "simplex: the call plays");
	int d0 = decodes, r0 = resets;
	src->begin(src->ctx);
	block();
	CHECK(spkSilent() && decodes == d0, "no decode while transmitting");
	CHECK(resets == r0 + 1, "the transmission's own reset only");
	block();
	CHECK(spkSilent() && decodes == d0, "still none");
	s->begin(NULL, s->ctx);	// a new call meanwhile
	for (int n = 6; n < 8; n++) {
		makeFrame(n, bits[n], frame);
		s->frame(frame, s->ctx);
	}
	block();
	CHECK(spkSilent() && decodes == d0 && resets == r0 + 1, "a call beginning during a transmission: no reset");
	src->end(src->ctx);
	makeFrame(5, bits[5], frame);	// a third frame: the new call primes
	s->frame(frame, s->ctx);
	s->end(s->ctx);
	block();
	CHECK(decodes == d0 + 1 && resets == r0 + 2 && spkIs(bits[6]), "after the transmission: fresh decoder, plays");
	while (src->next(frame, src->ctx))
		;
	for (int n = 0; n < 4; n++)
		block();
	CHECK(!speaker_on, "and ends");
}

// One transmission of n blocks from gen(sample index), then its mic statistics
static ambe_voice_stats_t micOver(int n, int16_t (*gen)(int))
{
	const dmr_voice_source_t *src = ambeVoiceSource();
	uint8_t out[9];
	src->begin(src->ctx);
	for (int b = 0; b < n; b++) {
		for (int i = 0; i < 160; i++)
			mic[i] = gen(b * 160 + i);
		block();
		while (src->next(out, src->ctx))
			;
	}
	ambe_voice_stats_t st;
	ambeVoiceGetStats(&st);
	src->end(src->ctx);
	block();
	return st;
}

static uint32_t lcg = 1;
static int16_t genFloor(int i)	// a cut mic: the ADC's own floor, white, a couple of LSB
{
	(void)i;
	lcg = lcg * 1103515245u + 12345u;
	return (int16_t)((int)((lcg >> 16) % 5u) - 2);
}
static int16_t genTri(int i, int period, int amp)
{
	int p = i % period, h = period / 2;
	return (int16_t)((p < h ? p * 4 * amp / period - amp : (period - p) * 4 * amp / period - amp));
}
static int16_t genHum(int i)	// a connected mic in a quiet room: mains hum, steady and loud next to the floor
{
	return genTri(i, 160, 60);
}
static int16_t genTone(int i)	// a tone burst every 200 ms (UART-injected test pattern) on top of the hum
{
	return (int16_t)(genHum(i) + ((i / 800) % 2 == 0 ? genTri(i, 7, 30) : 0));
}
static int16_t genSpeech(int i)	// syllables: 400 Hz, 150 ms loud, 100 ms quiet, a 600 ms pause each second
{
	int ms = (i / 8) % 1000;
	int amp = ms >= 400 ? 3 : (ms % 250) < 150 ? 6000 : 300;
	return genTri(i, 20, amp);
}

// The mic statistics tell speech from a cut mic and from a steady hum, which the peak can't (a click is a peak)
static void testMicStats(void)
{
	ambeVoiceResetStats();
	ambe_voice_stats_t st = micOver(200, genFloor);
	CHECK(st.tx_mic_blocks == 200, "blocks %u", st.tx_mic_blocks);
	CHECK(st.tx_mic_level_db <= 6 && st.tx_mic_spread_db <= 3 && st.tx_mic_zc >= 60,
	      "cut mic: level %u spread %u zc %u (<= 6, <= 3, >= 60)", st.tx_mic_level_db, st.tx_mic_spread_db,
	      st.tx_mic_zc);
	st = micOver(200, genHum);
	CHECK(st.tx_mic_blocks == 200, "a new transmission counts from 0: %u", st.tx_mic_blocks);
	CHECK(st.tx_mic_level_db <= 6 && st.tx_mic_spread_db <= 3 && st.tx_mic_zc <= 8,
	      "hum: level %u spread %u zc %u (<= 6: the high pass, <= 3, <= 8)", st.tx_mic_level_db, st.tx_mic_spread_db,
	      st.tx_mic_zc);
	st = micOver(200, genTone);
	CHECK(st.tx_mic_level_db >= 21 && st.tx_mic_spread_db >= 18,
	      "small tone bursts over a louder hum: level %u spread %u (>= 21, >= 18)", st.tx_mic_level_db,
	      st.tx_mic_spread_db);
	st = micOver(250, genSpeech);
	CHECK(st.tx_mic_level_db >= 60 && st.tx_mic_spread_db >= 30 && st.tx_mic_zc >= 12 && st.tx_mic_zc <= 20,
	      "speech: level %u spread %u zc %u (>= 60, >= 30, 12-20)", st.tx_mic_level_db, st.tx_mic_spread_db,
	      st.tx_mic_zc);
	ambeVoiceResetStats();
	ambeVoiceGetStats(&st);
	CHECK(st.tx_mic_blocks == 0 && st.tx_mic_spread_db == 0, "reset");
}

// The option -> flags word mapping of the AMBE+2 hosts (drivers/vocoder/ambe2_flags.h)
static void testFlagsMap(void)
{
	CHECK(ambe2_enc_flags(0) == 0x0800u, "no options: noise gate only (%#x)", (unsigned)ambe2_enc_flags(0));
	CHECK(ambe2_enc_flags(VOCODER_OPT_NOISE_REDUCTION) == 0x0840u, "noise reduction");
	CHECK(ambe2_enc_flags(VOCODER_OPT_TONE_FRAMES) == 0x1800u, "tone frames");
	CHECK(ambe2_enc_flags(VOCODER_OPT_DEFAULT) == 0x1840u, "the defaults are the full pattern");
	CHECK(AMBE2_ENC_DEFAULT == ambe2_enc_flags(VOCODER_OPT_DEFAULT), "the hosts' initial word");
	CHECK(ambe2_enc_flags(VOCODER_OPT_AGC) == 0x2800u, "AGC");
	CHECK(ambe2_enc_flags(VOCODER_OPT_DEFAULT | VOCODER_OPT_AGC) == 0x3840u, "all three");
	// Nothing ever sets the DC filter off or test mode bits, whatever is asked for
	CHECK((ambe2_enc_flags(0xFFFFFFFFu) & 0x4100u) == 0, "never 0x100, 0x4000");
	CHECK(ambe2_enc_flags(0xFFFFFFFFu) == 0x3840u, "all options");
	CHECK(AMBE2_OPTIONS == (VOCODER_OPT_NOISE_REDUCTION | VOCODER_OPT_TONE_FRAMES | VOCODER_OPT_AGC), "offered");
}

// The checks a frame counter can't make: the same stale voice bytes every burst (the HR_C7000 voice-access flag on the
// wrong slot, 2026-10-22), a stuck encoder, a silent mic. Each counter starts over with a call / transmission
static void testRepeats(void)
{
	const dmr_voice_sink_t *s = ambeVoiceSink();
	uint8_t bits[49], frame[9], other[9];

	ambeVoiceResetStats();
	s->begin(NULL, s->ctx);
	makeFrame(1, bits, frame);
	for (int n = 0; n < 6; n++)
		s->frame(frame, s->ctx);	// one frame six times: the stale RAM signature
	makeFrame(2, bits, other);
	s->frame(other, s->ctx);
	s->frame(frame, s->ctx);
	s->end(s->ctx);
	ambe_voice_stats_t st;
	ambeVoiceGetStats(&st);
	CHECK(st.rx_in == 8 && st.rx_repeats == 5, "rx repeats %u of %u (5 of 8)", st.rx_repeats, st.rx_in);
	s->begin(NULL, s->ctx);
	s->frame(frame, s->ctx);	// the first frame of a new call repeats nothing
	s->end(s->ctx);
	ambeVoiceGetStats(&st);
	CHECK(st.rx_repeats == 5, "a new call starts the comparison over: %u", st.rx_repeats);
	for (int n = 0; n < 12; n++)
		block();	// play it all out

	const dmr_voice_source_t *src = ambeVoiceSource();
	uint8_t out[9];
	ambeVoiceResetStats();
	src->begin(src->ctx);
	for (int i = 0; i < 160; i++)
		mic[i] = (int16_t)(i == 7 ? -1234 : 0);
	for (int n = 0; n < 4; n++)
		block();	// the same mic block four times: three repeats
	ambeVoiceGetStats(&st);
	CHECK(st.tx_frames == 4 && st.tx_repeats == 3, "tx repeats %u of %u (3 of 4)", st.tx_repeats, st.tx_frames);
	CHECK(st.tx_mic_peak == 1234, "mic peak %u", st.tx_mic_peak);
	while (src->next(out, src->ctx))
		;
	src->end(src->ctx);

	// The test signal replaces the mic: frames differ block after block, and the mic peak still shows the mic
	CHECK(!ambeVoiceTestSignal(), "test signal off by default");
	ambeVoiceSetTestSignal(true);
	CHECK(ambeVoiceTestSignal(), "test signal on");
	ambeVoiceResetStats();
	src->begin(src->ctx);
	memset(mic, 0, sizeof mic);
	bool differs = true;
	uint8_t prev[49] = { 0 };
	for (int n = 0; n < 7; n++) {
		block();
		CHECK(src->next(out, src->ctx), "test frame %d", n);
		CHECK(ambeFecDecode(out, bits, NULL) == 0, "test frame %d decodes", n);
		if (n > 0 && memcmp(bits, prev, sizeof bits) == 0)
			differs = false;
		memcpy(prev, bits, sizeof prev);
	}
	ambeVoiceGetStats(&st);
	CHECK(differs && st.tx_repeats == 0, "the test signal's frames all differ (repeats %u)", st.tx_repeats);
	CHECK(st.tx_mic_peak == 0, "a silent mic shows as 0 with the test signal on: %u", st.tx_mic_peak);
	src->end(src->ctx);
	ambeVoiceSetTestSignal(false);

	// The new transmission starts the mic peak over
	src->begin(src->ctx);
	mic[3] = 50;
	block();
	ambeVoiceGetStats(&st);
	CHECK(st.tx_mic_peak == 50, "mic peak of the latest transmission: %u", st.tx_mic_peak);
	while (src->next(out, src->ctx))
		;
	src->end(src->ctx);
	block();
}

// core -> hal: the options reach the vocoder before the first frame and between frames, and every codec call of a
// transmission passes the same flags (also the first call after the reset at the start)
static void testEncodeOptions(void)
{
	const dmr_voice_source_t *src = ambeVoiceSource();
	uint8_t frame[AMBE_FRAME_BYTES];

	// The vocoder without options: nothing in force, nothing supported
	CHECK(ambeVoiceEncodeOptionsSupported() == 0 && ambeVoiceEncodeOptions() == 0, "no options without hooks");

	ambeVoiceInit(&audio, &opt_vocoder);
	CHECK(ambeVoiceEncodeOptionsSupported() == AMBE2_OPTIONS, "supported");
	CHECK(ambeVoiceEncodeOptions() == VOCODER_OPT_DEFAULT, "defaults in force (%#x)", (unsigned)ambeVoiceEncodeOptions());
	opt_sets = 0;
	ncalls = 0;
	int r0 = resets;
	src->begin(src->ctx);
	for (int i = 0; i < 5; i++)
		block();
	CHECK(resets == r0 + 1, "reset at the start of the transmission");
	CHECK(opt_sets == 1 && opt_last_set == VOCODER_OPT_DEFAULT, "options given once (%u)", (unsigned)opt_sets);
	CHECK(ncalls == 10, "two calls per frame (%d)", ncalls);
	for (int i = 0; i < ncalls; i++)
		CHECK(calls_flags[i] == 0x1840u, "call %d flags %#x", i, (unsigned)calls_flags[i]);
	CHECK(opt_encode_flags() == 0x1840u, "the debug word");

	// Noise reduction off mid-transmission: from the next frame on, both halves
	ambeVoiceSetEncodeOptions(VOCODER_OPT_TONE_FRAMES);
	CHECK(opt_sets == 1, "not applied outside the audio callback");
	ncalls = 0;
	block();
	block();
	CHECK(opt_sets == 2 && opt_last_set == VOCODER_OPT_TONE_FRAMES, "applied before the next frame");
	CHECK(ncalls == 4, "calls %d", ncalls);
	for (int i = 0; i < ncalls; i++)
		CHECK(calls_flags[i] == 0x1800u, "call %d flags %#x", i, (unsigned)calls_flags[i]);
	CHECK(ambeVoiceEncodeOptions() == VOCODER_OPT_TONE_FRAMES, "in force");
	src->end(src->ctx);
	while (src->next(frame, src->ctx))
		;

	// A new transmission (vocoder reset) keeps them, and the same value isn't given again
	ncalls = 0;
	src->begin(src->ctx);
	block();
	CHECK(opt_sets == 2 && ncalls == 2 && calls_flags[0] == 0x1800u && calls_flags[1] == 0x1800u,
	      "kept across the reset (%u, %#x)", (unsigned)opt_sets, (unsigned)calls_flags[0]);
	src->end(src->ctx);
	while (src->next(frame, src->ctx))
		;

	// AGC on: in force, both halves
	ambeVoiceSetEncodeOptions(VOCODER_OPT_DEFAULT | VOCODER_OPT_AGC);
	CHECK(ambeVoiceEncodeOptions() == (VOCODER_OPT_DEFAULT | VOCODER_OPT_AGC), "AGC in force");
	ncalls = 0;
	src->begin(src->ctx);
	block();
	CHECK(ncalls == 2 && calls_flags[0] == 0x3840u && calls_flags[1] == 0x3840u, "AGC flags (%#x)",
	      (unsigned)calls_flags[0]);
	src->end(src->ctx);
	while (src->next(frame, src->ctx))
		;
	// An option the vocoder doesn't take is not in force
	ambeVoiceSetEncodeOptions(VOCODER_OPT_DEFAULT | 0x80u);
	CHECK(ambeVoiceEncodeOptions() == VOCODER_OPT_DEFAULT, "unknown option not in force");
	ncalls = 0;
	src->begin(src->ctx);
	block();
	CHECK(ncalls == 2 && calls_flags[0] == 0x1840u, "unknown option dropped (%#x)", (unsigned)calls_flags[0]);
	src->end(src->ctx);
	while (src->next(frame, src->ctx))
		;
	ambeVoiceSetEncodeOptions(VOCODER_OPT_DEFAULT);
	ambeVoiceInit(&audio, &vocoder);
}

#if CONFIG_VOICE_CAPTURE
// The capture keeps the frames as received, before the FEC, lost ones marked, up to the number armed
static void testCapture(void)
{
	const dmr_voice_sink_t *s = ambeVoiceSink();
	const ambe_cap_entry_t *e;
	uint8_t want, bits[49], frame[9], sent[3][9];
	CHECK(ambeVoiceCapture(&e, &want) == 0 && want == 0, "not armed: nothing");
	s->begin(NULL, s->ctx);
	makeFrame(1, bits, frame);
	s->frame(frame, s->ctx);
	CHECK(ambeVoiceCapture(&e, &want) == 0, "nothing before arming");
	ambeVoiceCaptureArm(3);
	makeFrame(2, bits, sent[0]);
	sent[0][4] ^= 0x10;	// an error: kept as received
	s->frame(sent[0], s->ctx);
	s->lost(s->ctx);
	makeFrame(3, bits, sent[2]);
	s->frame(sent[2], s->ctx);
	s->frame(frame, s->ctx);	// past the three asked for
	uint8_t n = ambeVoiceCapture(&e, &want);
	CHECK(n == 3 && want == 3, "three captured of three: %u of %u", n, want);
	CHECK(!e[0].lost && memcmp(e[0].frame, sent[0], 9) == 0, "the first as received, error and all");
	CHECK(e[1].lost, "a lost frame is marked");
	CHECK(!e[2].lost && memcmp(e[2].frame, sent[2], 9) == 0, "the third");
	ambeVoiceCaptureArm(200);
	CHECK(ambeVoiceCapture(&e, &want) == 0 && want == AMBE_VOICE_CAP, "armed again: cleared, capped at %u", want);
	for (unsigned i = 0; i < AMBE_VOICE_CAP + 5; i++) {
		s->frame(frame, s->ctx);
	}
	CHECK(ambeVoiceCapture(&e, &want) == AMBE_VOICE_CAP, "full");
	ambeVoiceCaptureArm(0);
	s->frame(frame, s->ctx);
	CHECK(ambeVoiceCapture(&e, &want) == 0 && want == 0, "0 stops");
	s->end(s->ctx);
}
#endif

// A vocoder that keeps the PCM it was handed and the options in force for each encode
static int16_t cap_pcm[64][160];
static uint32_t cap_opts[64];
static int ncap;
static void cap_encode(const int16_t pcm[VOCODER_FRAME_SAMPLES], uint8_t bits[VOCODER_BITS])
{
	if (ncap < 64) {
		memcpy(cap_pcm[ncap], pcm, sizeof cap_pcm[0]);
		cap_opts[ncap] = opt_last_set;
	}
	ncap++;
	fake_encode(pcm, bits);
}
static const hal_vocoder_t cap_vocoder = {
	.present = fake_present, .reset = fake_reset, .encode = cap_encode, .decode = fake_decode,
	.options = opt_options, .set_options = opt_set, .encode_flags = opt_encode_flags,
};

static int zeroCrossings(const int16_t *p, int n)
{
	int c = 0;
	for (int i = 1; i < n; i++)
		c += (p[i - 1] < 0) != (p[i] < 0);
	return c;
}

static bool isMic(const int16_t *p)
{
	for (int i = 0; i < 160; i++)
		if (p[i] != 5000)
			return false;
	return true;
}

// The mic gate's answer (a beep on the speaker, which the mic hears): testHostAudio, testMicGate
static bool gate;
static int gateStarts;
static bool gateOn(bool tx_start)
{
	gateStarts += tx_start;
	return gate;
}

// Transmit audio from a host (ambeVoiceHostAudio): encoded as delivered, without the mic gain, with no encoder
// options and past the mic gate (a beep isn't in the host's audio); the microphone's gain and options are back for the
// next transmission
static void testHostAudio(void)
{
	ambeVoiceInit(&audio, &cap_vocoder);
	ambeVoiceSetEncodeOptions(VOCODER_OPT_DEFAULT);
	ambeVoiceSetMicGainQ8(4u * MICLIMIT_UNITY);	// +12 dB
	const dmr_voice_source_t *src = ambeVoiceSource();
	uint8_t frame[9];
	for (int i = 0; i < 160; i++)
		mic[i] = (int16_t)((i & 1) ? 1000 : -1000);
	ambeVoiceHostAudio(true);
	ambeVoiceSetMicGate(gateOn);
	gate = true;
	ncap = 0;
	src->begin(src->ctx);
	block();
	block();
	gate = false;
	ambeVoiceSetMicGate(NULL);
	CHECK(ncap == 2, "two blocks encoded (%d)", ncap);
	CHECK(cap_pcm[0][10] == -1000 && cap_pcm[0][11] == 1000 && cap_pcm[1][11] == 1000, "host audio as delivered (%d)",
	      cap_pcm[0][11]);
	CHECK(cap_opts[0] == 0 && cap_opts[1] == 0, "no encoder options (%#x)", (unsigned)cap_opts[0]);
	src->end(src->ctx);
	while (src->next(frame, src->ctx))
		;
	ambeVoiceHostAudio(false);
	src->begin(src->ctx);
	for (unsigned i = 0; i < MICLIMIT_KEYUP_BLOCKS; i++)
		block();	// the mic's key-up blocks go out as silence
	ncap = 0;
	block();
	CHECK(ncap == 1 && cap_pcm[0][11] > 1000, "the mic's gain again (%d)", cap_pcm[0][11]);
	CHECK(cap_opts[0] == VOCODER_OPT_DEFAULT, "the mic's options again (%#x)", (unsigned)cap_opts[0]);
	src->end(src->ctx);
	while (src->next(frame, src->ctx))
		;
	ambeVoiceSetMicGainQ8(MICLIMIT_UNITY);
	ambeVoiceInit(&audio, &vocoder);
}

// A tone sequence in place of the mic (ambeVoiceTxTone): from the first block, as a tone frame with the noise reduction
// off, then the mic again; paced by the queue; final mutes the rest; busy until the call stack has the frames; a
// cancelled or unused request does not leak into the next transmission
static void testTxTone(void)
{
	ambeVoiceInit(&audio, &cap_vocoder);
	ambeVoiceSetEncodeOptions(VOCODER_OPT_DEFAULT);
	const dmr_voice_source_t *src = ambeVoiceSource();
	uint8_t frame[9];
	for (int i = 0; i < 160; i++)
		mic[i] = 5000;
	// the request comes before the transmission: it is for the first blocks
	beep_seg_t one[] = { { 1000, 40 } };
	ncap = 0;
	ambeVoiceTxTone(one, 1, false);
	CHECK(!ambeVoiceTxToneBusy(), "no transmission: nothing to wait for");
	src->begin(src->ctx);
	CHECK(ambeVoiceTxToneBusy(), "asked for: busy");
	for (int n = 0; n < 5; n++)
		block();
	CHECK(ncap == 5, "five blocks encoded (%d)", ncap);
	int c = zeroCrossings(cap_pcm[0] + 16, 128);
	CHECK(!isMic(cap_pcm[0]) && c >= 2 * 1000 * 128 / 8000 - 2 && c <= 2 * 1000 * 128 / 8000 + 2, "block 0 is the 1 kHz tone (%d)", c);
	CHECK(!isMic(cap_pcm[1]), "block 1 is the tone's second half");
	bool keyup_silent = true;	// the key-up's third block: the tone took the first two
	for (int i = 0; i < 160; i++)
		keyup_silent = keyup_silent && cap_pcm[2][i] == 0;
	CHECK(keyup_silent && isMic(cap_pcm[3]) && isMic(cap_pcm[4]), "the mic again after the tone and the key-up");
	CHECK((cap_opts[0] & VOCODER_OPT_TONE_FRAMES) && !(cap_opts[0] & VOCODER_OPT_NOISE_REDUCTION), "tone frame, no noise reduction (%#x)", (unsigned)cap_opts[0]);
	CHECK(cap_opts[2] == VOCODER_OPT_DEFAULT, "the options back after it (%#x)", (unsigned)cap_opts[2]);
	CHECK(ambeVoiceTxToneBusy(), "frames not pulled: busy");
	int got = 0;
	while (src->next(frame, src->ctx))
		got++;
	CHECK(got == 5 && !ambeVoiceTxToneBusy(), "all pulled: not busy (%d)", got);
	src->end(src->ctx);
	block();

	// paced: 200 ms is ten frames and the queue holds eight; none is lost to an overflow
	ambeVoiceResetStats();
	beep_seg_t ten[] = { { 1500, 200 } };
	ncap = 0;
	ambeVoiceTxTone(ten, 1, false);
	src->begin(src->ctx);
	for (int n = 0; n < 14; n++)
		block();
	ambe_voice_stats_t st;
	ambeVoiceGetStats(&st);
	CHECK(ncap == AMBE_VOICE_QUEUE && st.tx_overflows == 0, "waits for room: %d encoded, %u overflows", ncap, st.tx_overflows);
	got = 0;
	for (int n = 0; n < 6; n++) {
		while (src->next(frame, src->ctx))
			got++;
		block();
		block();
		block();
	}
	CHECK(got >= 10, "the whole tone comes out (%d)", got);
	bool allTone = true;
	for (int n = 0; n < 10; n++)
		allTone = allTone && !isMic(cap_pcm[n]);
	CHECK(allTone && ncap >= 10, "ten blocks of tone");
	src->end(src->ctx);
	block();

	// final: the mic is muted after the tone until the transmission ends
	src->begin(src->ctx);
	keyup();
	ncap = 0;
	block();
	ambeVoiceTxTone(one, 1, true);
	for (int n = 0; n < 4; n++)
		block();
	CHECK(isMic(cap_pcm[0]) && !isMic(cap_pcm[1]) && !isMic(cap_pcm[2]), "mic, then the tone");
	bool muted = true;
	for (int i = 0; i < 160; i++)
		muted = muted && cap_pcm[3][i] == 0 && cap_pcm[4][i] == 0;
	CHECK(muted, "muted after a final tone");
	while (src->next(frame, src->ctx))
		;
	CHECK(!ambeVoiceTxToneBusy(), "pulled: not busy");
	src->end(src->ctx);
	block();

	// a request for a transmission that never started does not play in the next one
	ambeVoiceTxTone(ten, 1, false);
	src->begin(src->ctx);
	src->end(src->ctx);		// the stack's end of the over cancels it
	src->begin(src->ctx);
	keyup();
	ncap = 0;
	block();
	block();
	CHECK(ncap == 2 && isMic(cap_pcm[0]) && isMic(cap_pcm[1]) && !ambeVoiceTxToneBusy(), "no stale tone");
	// cancelled while it plays
	ambeVoiceTxTone(ten, 1, false);
	block();
	ambeVoiceTxToneCancel();
	block();
	CHECK(!isMic(cap_pcm[2]) && isMic(cap_pcm[3]), "the tone stops when cancelled");
	while (src->next(frame, src->ctx))
		;
	src->end(src->ctx);
	block();
	ambeVoiceInit(&audio, &vocoder);
}

// A beep's own stream left the speaker route on, and DMR voice took the running stream over (the first key-up after
// power-on or an FM channel, #705): the voice stream's first block gives the route back, though its own state says off
static void testRouteTakeover(void)
{
	ambeVoiceStop();
	fake_speaker(true);	// the beep's callback routed the speaker
	int calls = speaker_calls;
	ambeVoiceStart();
	block();
	CHECK(!speaker_on && speaker_calls == calls + 1, "the beep's route left on after the takeover (%d, %d calls)",
	      speaker_on, speaker_calls - calls);
	block();
	CHECK(speaker_calls == calls + 1, "the route sent again with nothing changed");
	ambeVoiceStop();
	ambeVoiceStart();
	block();
	CHECK(!speaker_on, "a restart with the route off");
	ambeVoiceStop();
	starts = stops = 0;
}

// A 1 kHz sine (8 samples a cycle) of peak amp on an offset: the gain path's 120 Hz high-pass passes it at 0.993 and
// takes the offset off (a square wave's edges would come out of it with overshoot)
static void sineBlock(int16_t offset, int16_t amp)
{
	static const double s8[8] = { 0, 0.70710678, 1, 0.70710678, 0, -0.70710678, -1, -0.70710678 };
	for (int i = 0; i < 160; i++)
		mic[i] = (int16_t)(offset + lround(amp * s8[i & 7]));
}

// The encoder's peak for a sine of peak amp at a Q8 gain, through the high-pass: from 1 % under to 7 % over (the
// filter's start on a sine adds about 6 % to the first cycles)
static bool peakIs(int p, int16_t amp, uint16_t q8)
{
	double want = amp * 0.993 * q8 / 256.0;
	return p >= 0.99 * want && p <= 1.07 * want;
}

// One transmission of `blocks` mic blocks, a 1 kHz sine of peak amp on an offset: the largest sample the encoder got
static int gainOverAt(int16_t offset, int16_t amp, int blocks, ambe_voice_stats_t *st)
{
	const dmr_voice_source_t *src = ambeVoiceSource();
	uint8_t out[9];
	src->begin(src->ctx);
	sineBlock(offset, amp);
	keyup();
	enc_peak = 0;
	for (int n = 0; n < blocks; n++) {
		sineBlock(offset, amp);
		block();
		while (src->next(out, src->ctx))
			;
	}
	ambeVoiceGetStats(st);
	src->end(src->ctx);
	block();
	return enc_peak;
}

static int gainOver(int16_t amp, int blocks, ambe_voice_stats_t *st)
{
	return gainOverAt(0, amp, blocks, st);
}

// The mic gain (radio/mic_gain.h pushes it as Q8): a quiet mic lifted 12 dB (one radio's digital voice came out 13 dB
// faint without it), a shout held under the limiter's ceiling where the old scaling clipped at full scale, unity
// passing the samples as delivered
static void testMicGain(void)
{
	ambe_voice_stats_t st;
	int p = gainOver(1000, 3, &st);
	CHECK(p == 1000 && st.tx_enc_peak == 1000 && st.tx_mic_low_q8 == MICLIMIT_UNITY, "unity: %d %u %u", p,
	      st.tx_enc_peak, st.tx_mic_low_q8);

	ambeVoiceSetMicGainQ8(miclimit_db_q8(12));
	p = gainOver(1000, 3, &st);
	CHECK(peakIs(p, 1000, 1019) && st.tx_enc_peak == (uint32_t)p && st.tx_mic_peak == 1000, "+12 dB: %d", p);
	CHECK(st.tx_mic_low_q8 == miclimit_db_q8(12), "the limiter idle: lowest %u", st.tx_mic_low_q8);

	p = gainOver(20000, 3, &st);
	CHECK(p <= MICLIMIT_CEILING && p > MICLIMIT_CEILING - 300, "a shout under the ceiling: %d", p);
	// 28000 / 20000 is +2.9 dB; the filter's start takes the first block's peak about 6 % higher
	CHECK(st.tx_mic_peak == 20000 && miclimit_q8_db(st.tx_mic_low_q8) >= 2 && miclimit_q8_db(st.tx_mic_low_q8) <= 3,
	      "cut to %d dB", miclimit_q8_db(st.tx_mic_low_q8));

	// A change between transmissions is the next one's gain
	ambeVoiceSetMicGainQ8(miclimit_db_q8(-6));
	p = gainOver(1000, 3, &st);
	CHECK(peakIs(p, 1000, 128), "-6 dB: %d", p);
	ambeVoiceSetMicGainQ8(MICLIMIT_UNITY);
}

// The DMR yardstick (voiceLevel.h): the test speech through the transmit path at a board's gain reaches the codec at
// its input level plus that gain, less the about 1 dB of this speech's low end the high-pass takes when there is a gain
// (the codec's own lift is VOICE_LEVEL_AMBE2_DB, measured on air). The level M17 and
// P25 are held to, in m17VoiceHpfTest and imbeVoiceTest
#define LEVEL_FRAMES	128
static int16_t lvl_in[LEVEL_FRAMES * 160], lvl_enc[LEVEL_FRAMES * 160];
static int lvl_n;
static void lvl_encode(const int16_t pcm[VOCODER_FRAME_SAMPLES], uint8_t bits[VOCODER_BITS])
{
	if (lvl_n < LEVEL_FRAMES)
		memcpy(lvl_enc + lvl_n * 160, pcm, 160 * sizeof(int16_t));
	lvl_n++;
	fake_encode(pcm, bits);
}
static const hal_vocoder_t lvl_vocoder = { fake_present, fake_reset, lvl_encode, fake_decode, NULL, NULL, NULL, NULL, NULL };

static void testLevel(void)
{
	static const struct { double in_db; int board_db; } cases[] = { { -47, 0 }, { -45, 12 }, { -58, 24 } };
	const dmr_voice_source_t *src = ambeVoiceSource();
	uint8_t out[9];
	int n = voice_load(VOICE_PCM, 1.0, lvl_in, LEVEL_FRAMES);
	double base = voice_speech_dbfs(lvl_in, (long)n * 160);

	CHECK(n >= 100, "test speech: %d frames", n);
	ambeVoiceInit(&audio, &lvl_vocoder);
	for (unsigned k = 0; k < sizeof cases / sizeof cases[0]; k++) {
		double scale = pow(10, (cases[k].in_db - base) / 20);

		voice_load(VOICE_PCM, scale, lvl_in, LEVEL_FRAMES);
		ambeVoiceSetMicGainQ8(miclimit_db_q8(cases[k].board_db));
		src->begin(src->ctx);
		keyup();
		lvl_n = 0;
		for (int f = 0; f < n; f++) {
			memcpy(mic, lvl_in + f * 160, sizeof mic);
			block();
			while (src->next(out, src->ctx))
				;
		}
		src->end(src->ctx);
		block();
		double lift = voice_speech_dbfs(lvl_enc, (long)lvl_n * 160) - cases[k].in_db - cases[k].board_db;
		printf("# level: speech %.0f dBFS, board %+d dB: DMR's codec gets %+.1f dB over input and board gain, then "
		       "AMBE+2 adds %+.1f\n", cases[k].in_db, cases[k].board_db, lift, VOICE_LEVEL_AMBE2_DB);
		CHECK(lvl_n == n && fabs(lift) <= 1.5, "case %u: DMR's codec input %+.1f dB off (%d blocks)", k, lift, lvl_n);
	}
	ambeVoiceSetMicGainQ8(MICLIMIT_UNITY);
	ambeVoiceInit(&audio, &vocoder);
}

// Key-up with the stream already running: the board moved its mic route just before the call task began the
// transmission, so the first block the encoder sees carries the switching step (20k on one radio's ADC, a transient
// here). At +18 dB it would cut the limiter to about +3 dB for half a second. Held: no burst at the encoder, and the
// limiter keeps its set gain from the first live block
static void testKeyupStep(void)
{
	const dmr_voice_source_t *src = ambeVoiceSource();
	const uint16_t set = miclimit_db_q8(18);
	ambe_voice_stats_t st;
	uint8_t out[9];
	ambeVoiceSetMicGainQ8(set);
	src->begin(src->ctx);
	enc_peak = 0;
	for (int n = 0; n < 40; n++) {
		sineBlock(0, 600);
		if (n == 0)
			for (int i = 90; i < 130; i++)
				mic[i] = 20000;
		block();
		while (src->next(out, src->ctx))
			;
	}
	ambeVoiceGetStats(&st);
	src->end(src->ctx);
	block();
	CHECK(peakIs(enc_peak, 600, set), "the key-up step reached the encoder: peak %d, the speech %d", enc_peak,
	      600 * set / 256);
	CHECK(st.tx_mic_low_q8 == set, "the key-up cut the limiter to %d dB", miclimit_q8_db((uint16_t)st.tx_mic_low_q8));
	CHECK(st.tx_mic_peak == 20000, "the mic statistics count the key-up: peak %u", st.tx_mic_peak);
	ambeVoiceSetMicGainQ8(MICLIMIT_UNITY);
}

// A standing ADC offset (about 2750 on one radio) under the speech: through +18 dB without a high-pass it alone is
// 21.8k of the limiter's 28000, and speech of 1500 peak cuts the gain to about +16 dB (3000: +14). The high-pass takes it off
// first, so the speech keeps the set gain and the encoder gets no offset
static void testMicOffset(void)
{
	const uint16_t set = miclimit_db_q8(18);
	ambe_voice_stats_t st;
	ambeVoiceSetMicGainQ8(set);
	int p = gainOverAt(2750, 1500, 50, &st);
	CHECK(st.tx_mic_low_q8 == set, "the offset cut the limiter to %d dB", miclimit_q8_db((uint16_t)st.tx_mic_low_q8));
	CHECK(peakIs(p, 1500, set), "the encoder's peak %d, the speech's %d", p, 1500 * set / 256);
	CHECK(st.tx_mic_peak == 4250, "the mic statistics see the raw samples: peak %u", st.tx_mic_peak);
	// The offset arriving at key-up as a step, then speech on it: held, and the filter seeded on the offset
	const dmr_voice_source_t *src = ambeVoiceSource();
	uint8_t out[9];
	src->begin(src->ctx);
	enc_peak = 0;
	for (int n = 0; n < 50; n++) {
		sineBlock(n == 0 ? 0 : 2750, 300);
		if (n == 0)
			for (int i = 60; i < 160; i++)
				mic[i] = (int16_t)(mic[i] + 2750);
		block();
		while (src->next(out, src->ctx))
			;
	}
	ambeVoiceGetStats(&st);
	src->end(src->ctx);
	block();
	CHECK(st.tx_mic_low_q8 == set && peakIs(enc_peak, 300, set), "after a key-up step: lowest %d dB, peak %d",
	      miclimit_q8_db((uint16_t)st.tx_mic_low_q8), enc_peak);
	ambeVoiceSetMicGainQ8(MICLIMIT_UNITY);
}

// The mic gate (a beep on the speaker, which the mic hears): the gated block goes to the encoder as silence and is
// counted; the mic's own figures still see the board's samples

static void testMicGate(void)
{
	const dmr_voice_source_t *src = ambeVoiceSource();
	uint8_t frame[9], bits[49];
	ambe_voice_stats_t st;

	ambeVoiceSetMicGate(gateOn);
	gateStarts = 0;
	src->begin(src->ctx);
	// The key-up's blocks go out silent whatever the gate (testKeyupStep): past them first, on the same mic
	gate = false;
	for (int i = 0; i < 160; i++)
		mic[i] = (int16_t)(i & 1 ? 301 : 300);
	keyup();
	for (int n = 0; n < 2; n++) {
		gate = n == 0;
		for (int i = 0; i < 160; i++)
			mic[i] = (int16_t)(i & 1 ? 301 : 300);
		block();
		CHECK(src->next(frame, src->ctx) && ambeFecDecode(frame, bits, NULL) == 0, "frame %d", n);
		int ones = 0;
		for (int i = 0; i < 49; i++)
			ones += bits[i];
		CHECK(gate ? ones == 0 : ones == 24, "frame %d: %d bits set, gate %d", n, ones, gate);
	}
	ambeVoiceGetStats(&st);
	CHECK(st.tx_mic_muted == 1 && st.tx_mic_peak == 301, "muted %u, mic peak %u", (unsigned)st.tx_mic_muted,
	      (unsigned)st.tx_mic_peak);
	src->end(src->ctx);
	block();
	CHECK(gateStarts == 1, "tx_start %d times in one transmission", gateStarts);
	// A new transmission counts from 0, and the gate is told it started
	src->begin(src->ctx);
	block();
	ambeVoiceGetStats(&st);
	CHECK(st.tx_mic_muted == 0, "muted %u in a new transmission", (unsigned)st.tx_mic_muted);
	CHECK(gateStarts == 2, "tx_start %d times in two transmissions", gateStarts);
	src->end(src->ctx);
	block();
	ambeVoiceSetMicGate(NULL);
}

int main(void)
{
	ambeVoiceInit(&audio, &vocoder);
	testRouteTakeover();
	testRx();
	testTx();
	testSimplex();
	testMicStats();
	testFlagsMap();
	testEncodeOptions();
	testTxTone();
	testHostAudio();
	testRepeats();
	testMicGain();
	testLevel();
	testKeyupStep();
	testMicOffset();
	testMicGate();
#if CONFIG_VOICE_CAPTURE
	testCapture();
#endif
	ambeVoiceStop();
	CHECK(stops == 1 && !speaker_on, "stop");
	ambeVoiceSink()->begin(NULL, NULL);
	CHECK(starts == 2, "restarted after stop");
	// A beep's own stream routed the speaker (a talk permit tone), then the voice stream took the callback over with
	// nothing to play: its first block gives the route back
	ambeVoiceStop();
	fake_speaker(true);
	ambeVoiceSink()->begin(NULL, NULL);
	block();
	CHECK(starts == 3 && !speaker_on, "the route a beep left on is sent off on the stream's first block");
	block();
	CHECK(!speaker_on, "and stays off");
	printf("# ambeVoiceTest: %d checks, %s\n", checks, failures ? "FAILED" : "PASSED");
	return failures ? 1 : 0;
}
