// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The full-rate voice path (core/imbe/imbeVoice.c) on a made-up PCM stream: the engine's hooks feed frames a LDU at a time,
// the audio callback is driven block by block. Playback waits for a whole LDU and its lead-in, plays every frame in
// order, conceals a late LDU through the decoder and mutes; bad frames, overflow, a call that ends early, the speaker
// route, the mixer and the stream's start and stop.
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

#include "imbe/imbeVoice.h"
#include "dsp/miclimit.h"
#include "mbe/mbe_est.h"
#include "voiceLevel.h"

#define LDU		9	// frames a group (P25's), the prime
#define TX_DEPTH	8

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ── The board's PCM stream ──
static bool running, spk_on;
static bool start_fails;
static int starts, stops;
static bool fake_start(audio_block_cb_t cb, void *ctx)
{
	(void)cb;
	(void)ctx;
	starts++;
	running = !start_fails;
	return running;
}
static void fake_stop(void) { running = false; stops++; }
static void fake_speaker(bool on) { spk_on = on; }
static const hal_audio_t audio = { .start = fake_start, .stop = fake_stop, .speaker_pcm = fake_speaker };

static imbe_voice_mem_t vmem;

// A voiced frame: pitch code 60, mid gain, every band voiced, the rest of the bits varied by n
static void frame(uint8_t f[IMBE_BYTES], int n)
{
	for (int i = 0; i < IMBE_BYTES; i++)
		f[i] = (uint8_t)(0x35 * (i + 1) + 7 * n);
	f[0] = 60;
}

static void ldu(uint8_t errs)
{
	uint8_t f[IMBE_BYTES];
	for (int i = 0; i < LDU; i++) {
		frame(f, i);
		imbeVoiceRxFrame(f, errs);
	}
}

// One audio block; true when it is not silent
static bool block(void)
{
	int16_t mic[AUDIO_BLOCK_SAMPLES] = { 0 }, spk[AUDIO_BLOCK_SAMPLES];
	memset(spk, 0x55, sizeof spk);
	imbeVoiceAudioBlock(mic, spk, NULL);
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++)
		if (spk[i] != 0)
			return true;
	return false;
}

static void begin(void)
{
	imbeVoiceEnd();
	imbeVoiceResetStats();
	running = spk_on = false;
	starts = stops = 0;
	imbeVoiceBegin(&vmem, LDU, TX_DEPTH);
}

static void testPlayback(void)
{
	imbe_voice_stats_t s;
	bool heard = false;

	begin();
	imbeVoicePoll();
	CHECK(!running, "the stream started before any call");
	CHECK(!block(), "sound before any call");
	imbeVoiceRxStart();
	imbeVoicePoll();
	CHECK(running && starts == 1, "the stream did not start with the call");
	// Eight frames are not a LDU: nothing plays yet
	uint8_t f[IMBE_BYTES];
	for (int i = 0; i < LDU - 1; i++) {
		frame(f, i);
		imbeVoiceRxFrame(f, 0);
	}
	CHECK(!block() && !spk_on, "played before a whole LDU was in");
	frame(f, 8);
	imbeVoiceRxFrame(f, 0);
	// The lead-in: the speaker route on, silence
	for (int i = 0; i < IMBE_VOICE_LEAD; i++)
		CHECK(!block(), "lead-in block %d not silent", i);
	CHECK(spk_on, "the speaker route is off while the call plays");
	for (int i = 0; i < LDU; i++)
		heard |= block();
	imbeVoiceGetStats(&s);
	CHECK(heard, "a voiced LDU played silent");
	CHECK(s.rx_frames == 9 && s.rx_in == 9 && s.rx_calls == 1, "frames %u in %u calls %u", (unsigned)s.rx_frames,
	      (unsigned)s.rx_in, (unsigned)s.rx_calls);
	CHECK(s.rx_queue_max == 9, "queue max %u", (unsigned)s.rx_queue_max);
	CHECK(s.rx_peak > 0, "no peak");
	// The next LDU is late: the decoder conceals, then mutes
	for (int i = 0; i < MBE_REPEAT_MAX + 2; i++)
		block();
	imbeVoiceGetStats(&s);
	CHECK(s.rx_underruns == MBE_REPEAT_MAX + 2 && s.rx_concealed == MBE_REPEAT_MAX + 2,
	      "underruns %u concealed %u", (unsigned)s.rx_underruns, (unsigned)s.rx_concealed);
	CHECK(s.rx_underrun_at == 9, "underrun at %u", (unsigned)s.rx_underrun_at);
	CHECK(!block(), "concealment did not mute");
	// The LDU arrives after all: it plays at once (the call is primed), then the end turns the route off
	ldu(0);
	imbeVoiceRxEnd();
	heard = false;
	for (int i = 0; i < LDU; i++)
		heard |= block();
	CHECK(heard, "the late LDU did not play");
	CHECK(spk_on, "route off before the queue ran dry");
	CHECK(!block() && !spk_on, "the route stayed on after the call");
	imbeVoiceGetStats(&s);
	CHECK(s.rx_frames == 18, "frames %u", (unsigned)s.rx_frames);
	imbeVoiceEnd();
	CHECK(!running && stops == 1 && !spk_on, "end did not stop the stream");
}

static void testBadAndOverflow(void)
{
	imbe_voice_stats_t s;

	begin();
	imbeVoiceRxStart();
	ldu(IMBE_ERRS(11, 2, 0));	// frames the decoder does not trust
	for (int i = 0; i < IMBE_VOICE_LEAD + LDU; i++)
		CHECK(!block(), "a bad frame with nothing to repeat sounded");
	imbeVoiceGetStats(&s);
	CHECK(s.rx_bad == 9 && s.rx_concealed == 9 && s.rx_frames == 0, "bad %u concealed %u frames %u",
	      (unsigned)s.rx_bad, (unsigned)s.rx_concealed, (unsigned)s.rx_frames);
	// Corrected bits are counted on good frames
	ldu(2);
	imbeVoiceGetStats(&s);
	CHECK(s.rx_bit_errors == 18, "bit errors %u", (unsigned)s.rx_bit_errors);
	// More than the queue holds: the rest is dropped and counted
	for (int i = 0; i < 4; i++)
		ldu(0);
	imbeVoiceGetStats(&s);
	CHECK(s.rx_queue_max == IMBE_VOICE_QUEUE, "queue max %u", (unsigned)s.rx_queue_max);
	CHECK(s.rx_overflows == 5 * 9 - IMBE_VOICE_QUEUE, "overflows %u", (unsigned)s.rx_overflows);
}

static void testShortCallAndNewCall(void)
{
	imbe_voice_stats_t s;
	uint8_t f[IMBE_BYTES];
	bool heard = false;

	begin();
	// A call of three frames that ends: they play without waiting for a LDU
	imbeVoiceRxStart();
	for (int i = 0; i < 3; i++) {
		frame(f, i);
		imbeVoiceRxFrame(f, 0);
	}
	imbeVoiceRxEnd();
	for (int i = 0; i < IMBE_VOICE_LEAD + 3; i++)
		heard |= block();
	CHECK(heard, "a short call was not played");
	CHECK(!block() && !spk_on, "the short call did not end");
	// A call that ends before any frame: nothing
	imbeVoiceRxStart();
	imbeVoiceRxEnd();
	CHECK(!block() && !spk_on, "an empty call sounded");
	// Frames left of a call that was cut off are dropped when the next starts
	imbeVoiceRxStart();
	ldu(0);
	block();
	imbeVoiceRxStart();	// (the engine starts a new call without an end: a squelch decision)
	for (int i = 0; i < 3; i++)
		CHECK(!block(), "the cut call's frames played in the next");
	imbeVoiceGetStats(&s);
	CHECK(s.rx_calls == 2, "calls %u", (unsigned)s.rx_calls);
	// Frames with no call open start one
	imbeVoiceRxEnd();
	ldu(0);
	heard = false;
	for (int i = 0; i < IMBE_VOICE_LEAD + 9; i++)
		heard |= block();
	CHECK(heard, "frames without a start did not play");
}

static bool mixing;
static bool mix(int16_t *spk)
{
	if (mixing)
		spk[0] = 1000;
	return mixing;
}

static void testMixerAndTx(void)
{
	uint8_t f[IMBE_BYTES];
	imbe_voice_stats_t s;

	begin();
	imbeVoiceSetMixer(mix);
	mixing = true;
	CHECK(block() && spk_on, "the mixer's sound is not routed");
	mixing = false;
	CHECK(!block() && !spk_on, "the route stayed on after the mixer");
	imbeVoiceSetMixer(NULL);
	// No transmission: the transmit hook has nothing (the engine sends its own silence)
	CHECK(!imbeVoiceTxNext(f), "a tx frame with no transmission on");
	imbeVoiceGetStats(&s);
	CHECK(s.tx_frames == 0, "tx frames %u", (unsigned)s.tx_frames);
	// Without memory (P25 not running) the callback is silent and safe
	imbeVoiceEnd();
	CHECK(!block(), "sound after the end");
}

// A vowel-like mic block: harmonics of 125 Hz (a 64-sample period), the phase running on from block to block. amp
// is the level the encoder gets at the board's unity gain: the mic is that under the codec's input gain
// (IMBE_VOICE_CODEC_DB)
static int mic_n;
static void mic_block(int16_t *mic, int amp)
{
	const double codec_x = miclimit_db_q8(IMBE_VOICE_CODEC_DB) / 256.0;

	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++, mic_n++) {
		double v = 0;
		for (int h = 1; h <= 20; h++)
			v += sin(2 * M_PI * h * mic_n / 64.0 + h * h * 0.3) / (1 + 0.2 * h);
		mic[i] = (int16_t)(amp * v / codec_x);
	}
}

static int gate_asks, gate_starts;
static bool gate_mute = true;
static bool gate_on(bool tx_start)
{
	gate_asks++;
	gate_starts += tx_start;
	return gate_mute;
}

// One block while transmitting: the speaker must stay silent
static void tx_blocks(int n, int amp)
{
	int16_t mic[AUDIO_BLOCK_SAMPLES], spk[AUDIO_BLOCK_SAMPLES];

	for (int i = 0; i < n; i++) {
		mic_block(mic, amp);
		memset(spk, 0x55, sizeof spk);
		imbeVoiceAudioBlock(mic, spk, NULL);
		for (int k = 0; k < AUDIO_BLOCK_SAMPLES; k++)
			if (spk[k] != 0) {
				CHECK(false, "speaker not silent while transmitting");
				return;
			}
	}
}

// The board keyed (imbeVoiceTxKeyed): the key-up's MICLIMIT_KEYUP_BLOCKS silent blocks, their frames taken and
// dropped, and the statistics cleared, so a test counts from the first live block
static void keyup(void)
{
	int16_t mic[AUDIO_BLOCK_SAMPLES] = { 0 }, spk[AUDIO_BLOCK_SAMPLES];
	uint8_t f[IMBE_BYTES];

	imbeVoiceTxKeyed();
	for (unsigned i = 0; i < MICLIMIT_KEYUP_BLOCKS; i++) {
		imbeVoiceAudioBlock(mic, spk, NULL);
		while (imbeVoiceTxNext(f))
			;
	}
	imbeVoiceResetStats();
}

static void testTransmit(void)
{
	static mbe_params_t pr;
	imbe_state_t st;
	uint8_t f[IMBE_BYTES];
	imbe_voice_stats_t s;
	int got = 0, voiced = 0, pitch_ok = 0;

	begin();
	CHECK(!running, "the stream runs before anything happened");
	imbeVoiceTx(true);
	CHECK(running && starts == 1, "the transmission did not start the stream");
	imbeVoiceTx(true);
	CHECK(starts == 1, "a second start");
	keyup();
	// The engine takes each frame as it is made: all of them arrive, and they say what the mic heard
	imbe_state_reset(&st);
	for (int i = 0; i < 30; i++) {
		tx_blocks(1, 6000);
		while (imbeVoiceTxNext(f)) {
			got++;
			if (imbe_unpack(&st, f, &pr) == IMBE_FRAME_OK && i >= 4) {
				// (125 Hz: w0 = 2 pi / 64 in the core's units, 32 harmonics by the standard's count)
				pitch_ok += pr.L >= 28 && pr.L <= 30;
				for (int k = 1; k <= 6; k++)
					voiced += pr.v[k] != 0;
			}
		}
	}
	CHECK(got == 30, "frames taken %d of 30", got);
	CHECK(pitch_ok >= 24, "the pitch was found in %d of 26 frames", pitch_ok);
	CHECK(voiced >= 24 * 6, "low harmonics voiced %d of %d", voiced, 26 * 6);
	imbeVoiceGetStats(&s);
	CHECK(s.tx_frames == 30 && s.tx_encoded == 30 && s.tx_dropped == 0, "tx counts %u %u %u", (unsigned)s.tx_frames,
	      (unsigned)s.tx_encoded, (unsigned)s.tx_dropped);
	CHECK(s.tx_mic_peak > 6000 && s.tx_mic_peak < 32768, "mic peak %u", (unsigned)s.tx_mic_peak);
	// The engine not taking them: the queue fills, the rest are dropped, the encoder keeps running
	tx_blocks(TX_DEPTH + 3, 6000);
	imbeVoiceGetStats(&s);
	CHECK(s.tx_encoded == 30 + TX_DEPTH + 3 && s.tx_dropped == 3, "full queue: %u encoded, %u dropped",
	      (unsigned)s.tx_encoded, (unsigned)s.tx_dropped);
	// The end: what is still queued is not sent, in this transmission or the next
	imbeVoiceTx(false);
	CHECK(!imbeVoiceTxNext(f), "a frame after the end");
	// The air's settle (hal_air_t.tx_settle_ms): its first blocks are encoded and not queued, so the queue holds what
	// follows, and the engine taking frames late drops none. Only that transmission skips
	imbeVoiceTxSkip(230);
	imbeVoiceTx(true);
	CHECK(!imbeVoiceTxNext(f), "a frame of the last transmission in a new one");
	tx_blocks(11 + TX_DEPTH, 6000);
	imbeVoiceGetStats(&s);
	CHECK(s.tx_skipped == 11 && s.tx_dropped == 3, "settle: %u skipped, %u dropped", (unsigned)s.tx_skipped,
	      (unsigned)s.tx_dropped);
	for (got = 0; imbeVoiceTxNext(f); got++)
		;
	CHECK(got == TX_DEPTH, "after the settle %d frames queued of %d", got, TX_DEPTH);
	imbeVoiceTx(false);
	imbeVoiceTx(true);
	tx_blocks(1, 6000);
	imbeVoiceGetStats(&s);
	CHECK(s.tx_skipped == 11 && imbeVoiceTxNext(f), "a skip held over to the next transmission");
	imbeVoiceTx(false);
	imbeVoiceTx(true);	// a fresh encoder for the checks below
	keyup();
	// An all-zero mic (the route off) gives silence frames
	{
		int16_t mic[AUDIO_BLOCK_SAMPLES] = { 0 }, spk[AUDIO_BLOCK_SAMPLES];
		imbeVoiceAudioBlock(mic, spk, NULL);
	}
	CHECK(imbeVoiceTxNext(f) && memcmp(f, imbe_silence, sizeof f) == 0, "a zero block is not a silence frame");
	imbeVoiceGetStats(&s);
	CHECK(s.tx_silent == 1, "silent frames %u", (unsigned)s.tx_silent);
	// The mic gate on (a beep on the speaker): the mic's block goes out as a silence frame, and is counted
	imbeVoiceSetMicGate(gate_on);
	tx_blocks(1, 6000);
	imbeVoiceSetMicGate(NULL);
	CHECK(imbeVoiceTxNext(f) && memcmp(f, imbe_silence, sizeof f) == 0, "a gated block is not a silence frame");
	imbeVoiceGetStats(&s);
	CHECK(s.tx_silent == 2 && s.tx_mic_muted == 1, "gated: silent %u, muted %u", (unsigned)s.tx_silent,
	      (unsigned)s.tx_mic_muted);
	tx_blocks(1, 6000);
	CHECK(imbeVoiceTxNext(f) && memcmp(f, imbe_silence, sizeof f) != 0, "the gate held after it went off");
	CHECK(gate_asks == 1 && gate_starts == 0, "asked mid-transmission: %d asks, %d starts", gate_asks, gate_starts);
	// The mic gain: 6 dB up doubles what the encoder sees. The gate is told the first block of a transmission
	imbeVoiceTx(false);
	imbeVoiceTx(true);
	gate_asks = gate_starts = 0;
	gate_mute = false;
	imbeVoiceSetMicGate(gate_on);
	keyup();	// (the gate is asked in these blocks too)
	mic_n = 0;
	tx_blocks(2, 1000);
	imbeVoiceSetMicGate(NULL);
	CHECK(gate_asks == MICLIMIT_KEYUP_BLOCKS + 2 && gate_starts == 1, "a new transmission: %d asks, %d starts", gate_asks, gate_starts);
	imbeVoiceGetStats(&s);
	uint32_t unity = s.tx_mic_peak;
	imbeVoiceTx(false);
	imbeVoiceSetMicGainQ8(miclimit_db_q8(6));
	imbeVoiceTx(true);
	keyup();
	mic_n = 0;
	tx_blocks(2, 1000);
	imbeVoiceGetStats(&s);
	CHECK(unity > 1000 && s.tx_mic_peak >= 2 * unity - 16 && s.tx_mic_peak <= 2 * unity, "mic peak %u, with gain %u",
	      (unsigned)unity, (unsigned)s.tx_mic_peak);
	CHECK(s.tx_mic_low_q8 == miclimit_add_db(miclimit_db_q8(6), IMBE_VOICE_CODEC_DB),
	      "the limiter cut a quiet mic: lowest %u", (unsigned)s.tx_mic_low_q8);
	imbeVoiceSetMicGainQ8(MICLIMIT_UNITY);
	imbeVoiceTx(false);
	// Reception after it: a call plays as before (the decoder starts over)
	imbeVoiceRxStart();
	ldu(0);
	for (int i = 0; i < IMBE_VOICE_LEAD; i++)
		CHECK(!block(), "sound in the lead");
	CHECK(block(), "no sound in a call after a transmission");
	imbeVoiceEnd();
	imbeVoiceTx(true);	// not running: nothing happens
	CHECK(!running, "a transmission started the stream with P25 off");
}

// One transmission of `blocks` mic blocks of the test voice at amplitude amp and gain q8, played back through this
// module's own receive path (the real decoder): the rms of what the speaker gets once the decoder has settled, and
// the transmission's statistics. The level that comes out of the decoder is what a listener hears, so it shows the
// gain reached the encoder, not just the samples
#define LOOP_BLOCKS	36
#define LOOP_SETTLE	8	// decoded frames skipped: the encoder's and the decoder's predictions start from none
static int loop_spk_peak;	// loopback_rms: the largest speaker sample played
static double loopback_rms(uint16_t q8, int amp, imbe_voice_stats_t *tx)
{
	static uint8_t frames[LOOP_BLOCKS][IMBE_BYTES];
	int n = 0, fed = 0;
	double sum = 0;
	long count = 0;
	imbe_voice_stats_t s;

	begin();
	imbeVoiceSetMicGainQ8(q8);
	imbeVoiceTx(true);
	keyup();
	mic_n = 0;
	loop_spk_peak = 0;
	for (int i = 0; i < LOOP_BLOCKS; i++) {
		tx_blocks(1, amp);
		while (n < LOOP_BLOCKS && imbeVoiceTxNext(frames[n]))
			n++;
	}
	imbeVoiceGetStats(tx);
	imbeVoiceTx(false);
	CHECK(n == LOOP_BLOCKS, "frames taken %d of %d", n, LOOP_BLOCKS);

	// Two LDUs' worth queued, then one more a block: playback primes on one LDU, so the queue never overflows
	imbeVoiceRxStart();
	for (; fed < 2 * LDU && fed < n; fed++)
		imbeVoiceRxFrame(frames[fed], 0);
	for (int b = 0; b < 4 * LOOP_BLOCKS; b++) {
		int16_t mic[AUDIO_BLOCK_SAMPLES] = { 0 }, spk[AUDIO_BLOCK_SAMPLES];
		if (fed < n)
			imbeVoiceRxFrame(frames[fed++], 0);
		imbeVoiceGetStats(&s);
		uint32_t before = s.rx_frames;
		imbeVoiceAudioBlock(mic, spk, NULL);
		imbeVoiceGetStats(&s);
		if (s.rx_frames != before && before >= LOOP_SETTLE)
			for (int k = 0; k < AUDIO_BLOCK_SAMPLES; k++, count++) {
				sum += (double)spk[k] * spk[k];
				int a = spk[k] < 0 ? -spk[k] : spk[k];
				loop_spk_peak = a > loop_spk_peak ? a : loop_spk_peak;
			}
		if (s.rx_frames == (uint32_t)n)
			break;
	}
	imbeVoiceRxEnd();
	CHECK(s.rx_frames == (uint32_t)n, "frames played %u of %d", (unsigned)s.rx_frames, n);
	imbeVoiceSetMicGainQ8(MICLIMIT_UNITY);
	imbeVoiceEnd();
	return count ? sqrt(sum / count) : 0;
}

// The mic gain and its limiter on P25 (as DMR's, core/dsp/miclimit.h): a board whose mic reaches the PCM quiet gets
// its hal_radio_t.mic_pcm_db here too. A quiet voice lifted 12 dB comes out of the decoder about 12 dB louder; a loud
// one at the same gain is held at the ceiling, with no sample past it, and comes out about as loud as at unity
static void testMicGainLimiter(void)
{
	imbe_voice_stats_t s;
	uint16_t g12 = miclimit_db_q8(12);

	double quiet = loopback_rms(MICLIMIT_UNITY, 500, &s);
	uint32_t quiet_peak = s.tx_mic_peak;
	CHECK(quiet > 50, "the quiet voice decoded silent: rms %.1f", quiet);
	CHECK(s.tx_mic_low_q8 == miclimit_db_q8(IMBE_VOICE_CODEC_DB), "unity: lowest gain %u", (unsigned)s.tx_mic_low_q8);

	double lifted = loopback_rms(g12, 500, &s);
	double db = 20 * log10(lifted / quiet);
	CHECK(db > 11 && db < 13, "12 dB of gain came out as %.1f dB (rms %.1f against %.1f)", db, lifted, quiet);
	CHECK(s.tx_mic_low_q8 == miclimit_add_db(g12, IMBE_VOICE_CODEC_DB), "the limiter cut a quiet voice: lowest %u",
	      (unsigned)s.tx_mic_low_q8);
	CHECK(s.tx_mic_peak > 3 * quiet_peak && s.tx_mic_peak <= MICLIMIT_CEILING, "lifted peak %u, unity %u",
	      (unsigned)s.tx_mic_peak, (unsigned)quiet_peak);

	// Loud: at unity its peaks are near full scale, so +12 dB would clip
	double loud = loopback_rms(MICLIMIT_UNITY, 7000, &s);
	uint32_t loud_peak = s.tx_mic_peak;
	CHECK(loud_peak > MICLIMIT_CEILING / 2, "the loud voice is not loud: peak %u", (unsigned)loud_peak);
	double held = loopback_rms(g12, 7000, &s);
	CHECK(s.tx_mic_peak <= MICLIMIT_CEILING && s.tx_mic_peak > MICLIMIT_CEILING - 2000, "loud at +12 dB: peak %u",
	      (unsigned)s.tx_mic_peak);
	CHECK(miclimit_q8_db((uint16_t)s.tx_mic_low_q8) <= 2 + IMBE_VOICE_CODEC_DB, "the limiter's lowest gain %d dB",
	      miclimit_q8_db((uint16_t)s.tx_mic_low_q8));
	db = 20 * log10(held / loud);
	// Held to the 1-2 dB its peak allows, not the 12 asked for, and not pumped down below unity
	CHECK(db > -0.5 && db < 3, "the held voice came out %.1f dB over unity", db);
}

// The decoded voice's gain on the speaker (hal_radio_t.spk_voice_db): quiet speech comes out 9 dB louder; loud speech
// is held under the limiter's ceiling instead of clipping
static void testSpkVoiceGain(void)
{
	imbe_voice_stats_t s;
	double quiet = loopback_rms(MICLIMIT_UNITY, 500, &s);
	imbeVoiceSetSpkGainQ8(miclimit_db_q8(9));
	double lifted = loopback_rms(MICLIMIT_UNITY, 500, &s);
	double db = 20 * log10(lifted / quiet);
	CHECK(db > 8 && db < 10, "9 dB on the speaker came out as %.1f dB", db);
	(void)loopback_rms(miclimit_db_q8(12), 7000, &s);
	CHECK(loop_spk_peak <= MICLIMIT_CEILING && loop_spk_peak > MICLIMIT_CEILING / 2, "loud voice at +9 dB: peak %d",
	      loop_spk_peak);
	imbeVoiceSetSpkGainQ8(MICLIMIT_UNITY);
}

// A beep's own stream left the speaker route on and the transmission took the running stream over (#705): the
// first block gives the route back
static void testRouteTakeover(void)
{
	begin();
	spk_on = true;		// the beep's callback routed the speaker
	imbeVoiceTx(true);
	block();
	CHECK(!spk_on, "the beep's route left on after the takeover");
	imbeVoiceTx(false);
	imbeVoiceEnd();
}

// A stream that did not start is started again by the poll, whatever the number of calls before
static void testPollAfterManyCalls(void)
{
	begin();
	start_fails = true;
	for (int i = 1; i <= 600; i++) {
		imbeVoiceRxStart();
		imbeVoicePoll();
		CHECK(starts == i, "call %d: the poll did not try to start the stream", i);
		imbeVoiceRxEnd();
	}
	start_fails = false;
	imbeVoiceEnd();
}

// PTT over a call: the voice queued before is not heard after it, whether the call ended meanwhile or goes on
static void testTxFlushesRx(void)
{
	for (int k = 0; k < 2; k++) {
		bool heard = false;

		begin();
		imbeVoiceRxStart();
		imbeVoicePoll();
		ldu(0);
		ldu(0);
		for (int i = 0; i < IMBE_VOICE_LEAD + 4; i++)
			heard |= block();
		CHECK(heard && spk_on, "the call does not play");
		imbeVoiceTx(true);
		CHECK(!block() && !spk_on, "the speaker route stayed on into the transmission");
		ldu(0);			// in hand when the transmission started
		for (int i = 0; i < 5; i++)
			CHECK(!block(), "sound while transmitting");
		if (k == 0)
			imbeVoiceRxEnd();
		imbeVoiceTx(false);
		for (int i = 0; i < 3 * LDU; i++)
			CHECK(!block() && !spk_on, "block %d after PTT: the old call's voice", i);
		// The call that goes on, or a new one
		if (k == 0)
			imbeVoiceRxStart();
		ldu(0);
		heard = false;
		for (int i = 0; i < IMBE_VOICE_LEAD + LDU; i++)
			heard |= block();
		CHECK(heard && spk_on, "what came after PTT did not play");
		imbeVoiceEnd();
	}
}

// Key-up on a board whose mic route steps when it keys and then stands on an offset (2749 on one radio, a 20k step):
// the blocks before imbeVoiceTxKeyed and MICLIMIT_KEYUP_BLOCKS after it go to the encoder as silence, and the high-pass,
// seeded on the first live block, keeps the offset off the limiter, which holds the set gain from the first live block
static void testKeyupOffset(void)
{
	const uint16_t set = miclimit_add_db(miclimit_db_q8(12), IMBE_VOICE_CODEC_DB);
	int16_t mic[AUDIO_BLOCK_SAMPLES], spk[AUDIO_BLOCK_SAMPLES];
	uint8_t f[IMBE_BYTES];
	imbe_voice_stats_t s;
	int silent = 0, live = 0;

	begin();
	imbeVoiceSetMicGainQ8(miclimit_db_q8(12));
	imbeVoiceTx(true);
	for (int b = 0; b < 4 + (int)MICLIMIT_KEYUP_BLOCKS + 30; b++) {
		if (b == 4)
			imbeVoiceTxKeyed();
		mic_block(mic, 300);
		for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
			int off = b < 4 ? (i < 97 ? 0 : 20000) : b == 4 ? 20000 + (2749 - 20000) * i / AUDIO_BLOCK_SAMPLES : 2749;
			mic[i] = (int16_t)(mic[i] + off);
		}
		imbeVoiceAudioBlock(mic, spk, NULL);
		while (imbeVoiceTxNext(f)) {
			if (memcmp(f, imbe_silence, sizeof f) == 0)
				silent++;
			else
				live++;
		}
		if (b == 3 + (int)MICLIMIT_KEYUP_BLOCKS) {
			imbeVoiceGetStats(&s);
			CHECK(s.tx_mic_peak == 0 && silent == b + 1 && live == 0, "the key-up reached the encoder: peak %u, "
			      "%d silent", (unsigned)s.tx_mic_peak, silent);
		}
	}
	imbeVoiceGetStats(&s);
	CHECK(s.tx_mic_low_q8 == set, "the limiter cut to %d dB", miclimit_q8_db((uint16_t)s.tx_mic_low_q8));
	CHECK(live >= 28 && s.tx_mic_peak < MICLIMIT_CEILING / 2, "%d live frames, peak %u", live,
	      (unsigned)s.tx_mic_peak);
	imbeVoiceTx(false);
	imbeVoiceSetMicGainQ8(MICLIMIT_UNITY);
	imbeVoiceEnd();
}

// ── The level against DMR's (voiceLevel.h) ──
#define LEVEL_FRAMES	128
static int16_t speech[LEVEL_FRAMES * AUDIO_BLOCK_SAMPLES];
static uint8_t level_frames[LEVEL_FRAMES][IMBE_BYTES];

// The test speech at in_db dBFS through the transmit path with the board's gain (as radio_set_mic_gain sets it) and
// the frames through the full-rate decoder: the decoded level less the input and the board's gain. The peaks out
static double level_lift(double in_db, int board_db, int *peak, uint32_t *enc_peak)
{
	static int16_t pcm[LEVEL_FRAMES * AUDIO_BLOCK_SAMPLES];
	static imbe_dec_state_t ds;
	static mbe_params_t dp;
	static mbe_state_t ms;
	static mbe_frame_t prev, cur;
	static int32_t dbuf[MBE_BUF_WORDS];
	imbe_mem_t d = { &ds, &dp, { &ms, &prev, &cur, dbuf } };
	int n = voice_load(VOICE_PCM, 1.0, speech, LEVEL_FRAMES), got = 0;
	double scale = pow(10, (in_db - voice_speech_dbfs(speech, (long)n * AUDIO_BLOCK_SAMPLES)) / 20);
	imbe_voice_stats_t s;

	CHECK(n >= 100, "test speech: %d frames", n);
	voice_load(VOICE_PCM, scale, speech, LEVEL_FRAMES);
	begin();
	imbeVoiceSetMicGainQ8(miclimit_db_q8(board_db));
	imbeVoiceTx(true);
	keyup();
	for (int f = 0; f < n; f++) {
		int16_t spk[AUDIO_BLOCK_SAMPLES];

		imbeVoiceAudioBlock(speech + f * AUDIO_BLOCK_SAMPLES, spk, NULL);
		while (got < LEVEL_FRAMES && imbeVoiceTxNext(level_frames[got]))
			got++;
	}
	imbeVoiceGetStats(&s);
	*enc_peak = s.tx_mic_peak;
	imbeVoiceTx(false);
	imbeVoiceSetMicGainQ8(MICLIMIT_UNITY);
	imbeVoiceEnd();
	CHECK(got == n, "frames taken %d of %d", got, n);
	imbe_dec_init(&d);
	for (int f = 0; f < got; f++)
		imbe_dec_frame(&d, level_frames[f], 0, pcm + f * AUDIO_BLOCK_SAMPLES);
	*peak = voice_peak(pcm, (long)got * AUDIO_BLOCK_SAMPLES);
	return voice_speech_dbfs(pcm, (long)got * AUDIO_BLOCK_SAMPLES) - in_db - board_db;
}

// P25 against DMR, as M17's (m17VoiceHpfTest): a quiet mic on a board without gain, one lifted 12 and 24 dB, and a
// loud one the limiter holds at its ceiling. The lift is the codec's input gain (imbeVoice.h) plus what the full-rate
// codec adds, and lands on AMBE+2's
static void testLevel(void)
{
	static const struct { double in_db; int board_db; bool held; } cases[] = {
		{ -47, 0, false }, { -45, 12, false }, { -58, 24, false }, { -35, 24, true },
	};

	for (unsigned k = 0; k < sizeof cases / sizeof cases[0]; k++) {
		int peak;
		uint32_t enc_peak;
		double lift = level_lift(cases[k].in_db, cases[k].board_db, &peak, &enc_peak);

		printf("# level: speech %.0f dBFS, board %+d dB: decoded %+.1f dB over input and board gain (target %+.1f), "
		       "peak %d, encoder's peak %u\n", cases[k].in_db, cases[k].board_db, lift,
		       VOICE_LEVEL_AMBE2_DB + VOICE_LEVEL_P25_OVER_DMR_DB, peak,
		       (unsigned)enc_peak);
		CHECK(enc_peak <= MICLIMIT_CEILING, "case %u: the encoder got %u, over the ceiling", k, (unsigned)enc_peak);
		if (!cases[k].held) {
			CHECK(peak <= VOICE_LEVEL_PEAK_MAX, "case %u: decoded peak %d is over -1 dBFS", k, peak);
			CHECK(fabs(lift - VOICE_LEVEL_AMBE2_DB - VOICE_LEVEL_P25_OVER_DMR_DB) <= VOICE_LEVEL_TOL_DB,
			      "case %u: P25 decodes %+.1f dB over its input and gain, target %+.1f", k, lift,
			      VOICE_LEVEL_AMBE2_DB + VOICE_LEVEL_P25_OVER_DMR_DB);
		}
	}
}

int main(void)
{
	imbeVoiceInit(&audio);
	testPlayback();
	testBadAndOverflow();
	testShortCallAndNewCall();
	testMixerAndTx();
	testTransmit();
	testMicGainLimiter();
	testSpkVoiceGain();
	testRouteTakeover();
	testKeyupOffset();
	testLevel();
	testTxFlushesRx();
	testPollAfterManyCalls();
	printf("imbeVoiceTest: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
