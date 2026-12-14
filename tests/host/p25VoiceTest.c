// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The P25 voice path (core/p25/p25Voice.c) on a made-up PCM stream: the engine's hooks feed frames a LDU at a time,
// the audio callback is driven block by block. Playback waits for a whole LDU and its lead-in, plays every frame in
// order, conceals a late LDU through the decoder and mutes; bad frames, overflow, a call that ends early, the speaker
// route, the mixer and the stream's start and stop.
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

#include "p25/p25Voice.h"
#include "dsp/miclimit.h"

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// A steady mic's settling at key-up (p25Voice.c settling): only its first block goes as silence
#define STEADY_SETTLE	1

// ── The board's PCM stream ──
static bool running, spk_on;
static int starts, stops;
static bool fake_start(audio_block_cb_t cb, void *ctx)
{
	(void)cb;
	(void)ctx;
	running = true;
	starts++;
	return true;
}
static void fake_stop(void) { running = false; stops++; }
static void fake_speaker(bool on) { spk_on = on; }
static const hal_audio_t audio = { .start = fake_start, .stop = fake_stop, .speaker_pcm = fake_speaker };

static p25_voice_mem_t vmem;
static const p25_engine_hooks_t *hk;

// A voiced frame: pitch code 60, mid gain, every band voiced, the rest of the bits varied by n
static void frame(uint8_t f[P25_IMBE_BYTES], int n)
{
	for (int i = 0; i < P25_IMBE_BYTES; i++)
		f[i] = (uint8_t)(0x35 * (i + 1) + 7 * n);
	f[0] = 60;
}

static void ldu(uint8_t errs)
{
	uint8_t f[P25_IMBE_BYTES];
	for (int i = 0; i < P25_VOICE_FRAMES; i++) {
		frame(f, i);
		hk->rx_voice(f, errs, NULL);
	}
}

// One audio block; true when it is not silent
static bool block(void)
{
	int16_t mic[AUDIO_BLOCK_SAMPLES] = { 0 }, spk[AUDIO_BLOCK_SAMPLES];
	memset(spk, 0x55, sizeof spk);
	p25VoiceAudioBlock(mic, spk, NULL);
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++)
		if (spk[i] != 0)
			return true;
	return false;
}

static void begin(void)
{
	p25VoiceEnd();
	p25VoiceResetStats();
	running = spk_on = false;
	starts = stops = 0;
	p25VoiceBegin(&vmem);
}

static void testPlayback(void)
{
	p25_voice_stats_t s;
	bool heard = false;

	begin();
	p25VoicePoll();
	CHECK(!running, "the stream started before any call");
	CHECK(!block(), "sound before any call");
	hk->rx_start(NULL, NULL);
	p25VoicePoll();
	CHECK(running && starts == 1, "the stream did not start with the call");
	// Eight frames are not a LDU: nothing plays yet
	uint8_t f[P25_IMBE_BYTES];
	for (int i = 0; i < P25_VOICE_FRAMES - 1; i++) {
		frame(f, i);
		hk->rx_voice(f, 0, NULL);
	}
	CHECK(!block() && !spk_on, "played before a whole LDU was in");
	frame(f, 8);
	hk->rx_voice(f, 0, NULL);
	// The lead-in: the speaker route on, silence
	for (int i = 0; i < P25_VOICE_LEAD; i++)
		CHECK(!block(), "lead-in block %d not silent", i);
	CHECK(spk_on, "the speaker route is off while the call plays");
	for (int i = 0; i < P25_VOICE_FRAMES; i++)
		heard |= block();
	p25VoiceGetStats(&s);
	CHECK(heard, "a voiced LDU played silent");
	CHECK(s.rx_frames == 9 && s.rx_in == 9 && s.rx_calls == 1, "frames %u in %u calls %u", (unsigned)s.rx_frames,
	      (unsigned)s.rx_in, (unsigned)s.rx_calls);
	CHECK(s.rx_queue_max == 9, "queue max %u", (unsigned)s.rx_queue_max);
	CHECK(s.rx_peak > 0, "no peak");
	// The next LDU is late: the decoder conceals, then mutes
	for (int i = 0; i < MBE_REPEAT_MAX + 2; i++)
		block();
	p25VoiceGetStats(&s);
	CHECK(s.rx_underruns == MBE_REPEAT_MAX + 2 && s.rx_concealed == MBE_REPEAT_MAX + 2,
	      "underruns %u concealed %u", (unsigned)s.rx_underruns, (unsigned)s.rx_concealed);
	CHECK(s.rx_underrun_at == 9, "underrun at %u", (unsigned)s.rx_underrun_at);
	CHECK(!block(), "concealment did not mute");
	// The LDU arrives after all: it plays at once (the call is primed), then the end turns the route off
	ldu(0);
	hk->rx_end(NULL);
	heard = false;
	for (int i = 0; i < P25_VOICE_FRAMES; i++)
		heard |= block();
	CHECK(heard, "the late LDU did not play");
	CHECK(spk_on, "route off before the queue ran dry");
	CHECK(!block() && !spk_on, "the route stayed on after the call");
	p25VoiceGetStats(&s);
	CHECK(s.rx_frames == 18, "frames %u", (unsigned)s.rx_frames);
	p25VoiceEnd();
	CHECK(!running && stops == 1 && !spk_on, "end did not stop the stream");
}

static void testBadAndOverflow(void)
{
	p25_voice_stats_t s;

	begin();
	hk->rx_start(NULL, NULL);
	ldu(IMBE_ERRS(11, 2, 0));	// frames the decoder does not trust
	for (int i = 0; i < P25_VOICE_LEAD + P25_VOICE_FRAMES; i++)
		CHECK(!block(), "a bad frame with nothing to repeat sounded");
	p25VoiceGetStats(&s);
	CHECK(s.rx_bad == 9 && s.rx_concealed == 9 && s.rx_frames == 0, "bad %u concealed %u frames %u",
	      (unsigned)s.rx_bad, (unsigned)s.rx_concealed, (unsigned)s.rx_frames);
	// Corrected bits are counted on good frames
	ldu(2);
	p25VoiceGetStats(&s);
	CHECK(s.rx_bit_errors == 18, "bit errors %u", (unsigned)s.rx_bit_errors);
	// More than the queue holds: the rest is dropped and counted
	for (int i = 0; i < 4; i++)
		ldu(0);
	p25VoiceGetStats(&s);
	CHECK(s.rx_queue_max == P25_VOICE_QUEUE, "queue max %u", (unsigned)s.rx_queue_max);
	CHECK(s.rx_overflows == 5 * 9 - P25_VOICE_QUEUE, "overflows %u", (unsigned)s.rx_overflows);
}

static void testShortCallAndNewCall(void)
{
	p25_voice_stats_t s;
	uint8_t f[P25_IMBE_BYTES];
	bool heard = false;

	begin();
	// A call of three frames that ends: they play without waiting for a LDU
	hk->rx_start(NULL, NULL);
	for (int i = 0; i < 3; i++) {
		frame(f, i);
		hk->rx_voice(f, 0, NULL);
	}
	hk->rx_end(NULL);
	for (int i = 0; i < P25_VOICE_LEAD + 3; i++)
		heard |= block();
	CHECK(heard, "a short call was not played");
	CHECK(!block() && !spk_on, "the short call did not end");
	// A call that ends before any frame: nothing
	hk->rx_start(NULL, NULL);
	hk->rx_end(NULL);
	CHECK(!block() && !spk_on, "an empty call sounded");
	// Frames left of a call that was cut off are dropped when the next starts
	hk->rx_start(NULL, NULL);
	ldu(0);
	block();
	hk->rx_start(NULL, NULL);	// (the engine starts a new call without an end: a squelch decision)
	for (int i = 0; i < 3; i++)
		CHECK(!block(), "the cut call's frames played in the next");
	p25VoiceGetStats(&s);
	CHECK(s.rx_calls == 2, "calls %u", (unsigned)s.rx_calls);
	// Frames with no call open start one
	hk->rx_end(NULL);
	ldu(0);
	heard = false;
	for (int i = 0; i < P25_VOICE_LEAD + 9; i++)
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
	uint8_t f[P25_IMBE_BYTES];
	p25_voice_stats_t s;

	begin();
	p25VoiceSetMixer(mix);
	mixing = true;
	CHECK(block() && spk_on, "the mixer's sound is not routed");
	mixing = false;
	CHECK(!block() && !spk_on, "the route stayed on after the mixer");
	p25VoiceSetMixer(NULL);
	// No transmission: the transmit hook has nothing (the engine sends its own silence)
	CHECK(!hk->tx_voice(f, NULL), "a tx frame with no transmission on");
	p25VoiceGetStats(&s);
	CHECK(s.tx_frames == 0, "tx frames %u", (unsigned)s.tx_frames);
	// Without memory (P25 not running) the callback is silent and safe
	p25VoiceEnd();
	CHECK(!block(), "sound after the end");
}

// A vowel-like mic block: harmonics of 125 Hz (a 64-sample period), the phase running on from block to block
static int mic_n;
static void mic_block(int16_t *mic, int amp)
{
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++, mic_n++) {
		double v = 0;
		for (int h = 1; h <= 20; h++)
			v += sin(2 * M_PI * h * mic_n / 64.0 + h * h * 0.3) / (1 + 0.2 * h);
		mic[i] = (int16_t)(amp * v);
	}
}

static bool gate_on(void) { return true; }

// One block while transmitting: the speaker must stay silent
static void tx_blocks(int n, int amp)
{
	int16_t mic[AUDIO_BLOCK_SAMPLES], spk[AUDIO_BLOCK_SAMPLES];

	for (int i = 0; i < n; i++) {
		mic_block(mic, amp);
		memset(spk, 0x55, sizeof spk);
		p25VoiceAudioBlock(mic, spk, NULL);
		for (int k = 0; k < AUDIO_BLOCK_SAMPLES; k++)
			if (spk[k] != 0) {
				CHECK(false, "speaker not silent while transmitting");
				return;
			}
	}
}

static void testTransmit(void)
{
	static mbe_params_t pr;
	imbe_state_t st;
	uint8_t f[P25_IMBE_BYTES];
	p25_voice_stats_t s;
	int got = 0, voiced = 0, pitch_ok = 0;

	begin();
	CHECK(!running, "the stream runs before anything happened");
	p25VoiceTx(true);
	CHECK(running && starts == 1, "the transmission did not start the stream");
	p25VoiceTx(true);
	CHECK(starts == 1, "a second start");
	// The engine takes each frame as it is made: all of them arrive, and they say what the mic heard
	imbe_state_reset(&st);
	for (int i = 0; i < 30; i++) {
		tx_blocks(1, 6000);
		while (hk->tx_voice(f, NULL)) {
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
	p25VoiceGetStats(&s);
	CHECK(s.tx_frames == 30 && s.tx_encoded == 30 && s.tx_dropped == 0, "tx counts %u %u %u", (unsigned)s.tx_frames,
	      (unsigned)s.tx_encoded, (unsigned)s.tx_dropped);
	CHECK(s.tx_mic_peak > 6000 && s.tx_mic_peak < 32768, "mic peak %u", (unsigned)s.tx_mic_peak);
	// The engine not taking them: the queue fills, the rest are dropped, the encoder keeps running
	tx_blocks(P25_VOICE_TX_QUEUE + 3, 6000);
	p25VoiceGetStats(&s);
	CHECK(s.tx_encoded == 30 + P25_VOICE_TX_QUEUE + 3 && s.tx_dropped == 3, "full queue: %u encoded, %u dropped",
	      (unsigned)s.tx_encoded, (unsigned)s.tx_dropped);
	// The end: what is still queued is not sent, in this transmission or the next
	p25VoiceTx(false);
	CHECK(!hk->tx_voice(f, NULL), "a frame after the end");
	p25VoiceTx(true);
	CHECK(!hk->tx_voice(f, NULL), "a frame of the last transmission in a new one");
	// A transmission's first blocks go as silence, whatever the mic gives (the path settling at key-up)
	tx_blocks(STEADY_SETTLE, 6000);
	for (int i = 0; i < STEADY_SETTLE; i++)
		CHECK(hk->tx_voice(f, NULL) && memcmp(f, imbe_silence, sizeof f) == 0, "settling block %d is not silence", i);
	// An all-zero mic (the route off) gives silence frames
	{
		int16_t mic[AUDIO_BLOCK_SAMPLES] = { 0 }, spk[AUDIO_BLOCK_SAMPLES];
		p25VoiceAudioBlock(mic, spk, NULL);
	}
	CHECK(hk->tx_voice(f, NULL) && memcmp(f, imbe_silence, sizeof f) == 0, "a zero block is not a silence frame");
	p25VoiceGetStats(&s);
	CHECK(s.tx_silent == 2 * STEADY_SETTLE + 1, "silent frames %u (two settlings and the zero one)",
	      (unsigned)s.tx_silent);
	// The mic gate on (a beep on the speaker): the mic's block goes out as a silence frame, and is counted
	p25VoiceSetMicGate(gate_on);
	tx_blocks(1, 6000);
	p25VoiceSetMicGate(NULL);
	CHECK(hk->tx_voice(f, NULL) && memcmp(f, imbe_silence, sizeof f) == 0, "a gated block is not a silence frame");
	p25VoiceGetStats(&s);
	CHECK(s.tx_silent == 2 * STEADY_SETTLE + 2 && s.tx_mic_muted == 1, "gated: silent %u, muted %u", (unsigned)s.tx_silent,
	      (unsigned)s.tx_mic_muted);
	tx_blocks(1, 6000);
	CHECK(hk->tx_voice(f, NULL) && memcmp(f, imbe_silence, sizeof f) != 0, "the gate held after it went off");
	// The mic gain: 6 dB up doubles what the encoder sees
	p25VoiceTx(false);
	p25VoiceTx(true);
	mic_n = 0;
	tx_blocks(STEADY_SETTLE + 2, 1000);	// (the settling blocks are silence)
	p25VoiceGetStats(&s);
	uint32_t unity = s.tx_mic_peak;
	p25VoiceTx(false);
	p25VoiceSetMicGainQ8(miclimit_db_q8(6));
	p25VoiceTx(true);
	mic_n = 0;
	tx_blocks(STEADY_SETTLE + 2, 1000);	// (the settling blocks are silence)
	p25VoiceGetStats(&s);
	CHECK(unity > 1000 && s.tx_mic_peak >= 2 * unity - 16 && s.tx_mic_peak <= 2 * unity, "mic peak %u, with gain %u",
	      (unsigned)unity, (unsigned)s.tx_mic_peak);
	CHECK(s.tx_mic_low_q8 == miclimit_db_q8(6), "the limiter cut a quiet mic: lowest %u", (unsigned)s.tx_mic_low_q8);
	p25VoiceSetMicGainQ8(MICLIMIT_UNITY);
	p25VoiceTx(false);
	// Reception after it: a call plays as before (the decoder starts over)
	hk->rx_start(NULL, NULL);
	ldu(0);
	for (int i = 0; i < P25_VOICE_LEAD; i++)
		CHECK(!block(), "sound in the lead");
	CHECK(block(), "no sound in a call after a transmission");
	p25VoiceEnd();
	p25VoiceTx(true);	// not running: nothing happens
	CHECK(!running, "a transmission started the stream with P25 off");
}

// One transmission of `blocks` mic blocks of the test voice at amplitude amp and gain q8, played back through this
// module's own receive path (the real decoder): the rms of what the speaker gets once the decoder has settled, and
// the transmission's statistics. The level that comes out of the decoder is what a listener hears, so it shows the
// gain reached the encoder, not just the samples
#define LOOP_BLOCKS	36
#define LOOP_SETTLE	8	// decoded frames skipped: the encoder's and the decoder's predictions start from none
static int loop_spk_peak;	// loopback_rms: the largest speaker sample played
static double loopback_rms(uint16_t q8, int amp, p25_voice_stats_t *tx)
{
	static uint8_t frames[LOOP_BLOCKS][P25_IMBE_BYTES];
	int n = 0, fed = 0;
	double sum = 0;
	long count = 0;
	p25_voice_stats_t s;

	begin();
	p25VoiceSetMicGainQ8(q8);
	p25VoiceTx(true);
	mic_n = 0;
	loop_spk_peak = 0;
	for (int i = 0; i < LOOP_BLOCKS; i++) {
		tx_blocks(1, amp);
		while (n < LOOP_BLOCKS && hk->tx_voice(frames[n], NULL))
			n++;
	}
	p25VoiceGetStats(tx);
	p25VoiceTx(false);
	CHECK(n == LOOP_BLOCKS, "frames taken %d of %d", n, LOOP_BLOCKS);

	// Two LDUs' worth queued, then one more a block: playback primes on one LDU, so the queue never overflows
	hk->rx_start(NULL, NULL);
	for (; fed < 2 * P25_VOICE_FRAMES && fed < n; fed++)
		hk->rx_voice(frames[fed], 0, NULL);
	for (int b = 0; b < 4 * LOOP_BLOCKS; b++) {
		int16_t mic[AUDIO_BLOCK_SAMPLES] = { 0 }, spk[AUDIO_BLOCK_SAMPLES];
		if (fed < n)
			hk->rx_voice(frames[fed++], 0, NULL);
		p25VoiceGetStats(&s);
		uint32_t before = s.rx_frames;
		p25VoiceAudioBlock(mic, spk, NULL);
		p25VoiceGetStats(&s);
		if (s.rx_frames != before && before >= LOOP_SETTLE)
			for (int k = 0; k < AUDIO_BLOCK_SAMPLES; k++, count++) {
				sum += (double)spk[k] * spk[k];
				int a = spk[k] < 0 ? -spk[k] : spk[k];
				loop_spk_peak = a > loop_spk_peak ? a : loop_spk_peak;
			}
		if (s.rx_frames == (uint32_t)n)
			break;
	}
	hk->rx_end(NULL);
	CHECK(s.rx_frames == (uint32_t)n, "frames played %u of %d", (unsigned)s.rx_frames, n);
	p25VoiceSetMicGainQ8(MICLIMIT_UNITY);
	p25VoiceEnd();
	return count ? sqrt(sum / count) : 0;
}

// The mic gain and its limiter on P25 (as DMR's, core/dsp/miclimit.h): a board whose mic reaches the PCM quiet gets
// its hal_radio_t.mic_pcm_db here too. A quiet voice lifted 12 dB comes out of the decoder about 12 dB louder; a loud
// one at the same gain is held at the ceiling, with no sample past it, and comes out about as loud as at unity
static void testMicGainLimiter(void)
{
	p25_voice_stats_t s;
	uint16_t g12 = miclimit_db_q8(12);

	double quiet = loopback_rms(MICLIMIT_UNITY, 500, &s);
	uint32_t quiet_peak = s.tx_mic_peak;
	CHECK(quiet > 50, "the quiet voice decoded silent: rms %.1f", quiet);
	CHECK(s.tx_mic_low_q8 == MICLIMIT_UNITY, "unity: lowest gain %u", (unsigned)s.tx_mic_low_q8);

	double lifted = loopback_rms(g12, 500, &s);
	double db = 20 * log10(lifted / quiet);
	CHECK(db > 11 && db < 13, "12 dB of gain came out as %.1f dB (rms %.1f against %.1f)", db, lifted, quiet);
	CHECK(s.tx_mic_low_q8 == g12, "the limiter cut a quiet voice: lowest %u of %u", (unsigned)s.tx_mic_low_q8, g12);
	CHECK(s.tx_mic_peak > 3 * quiet_peak && s.tx_mic_peak <= MICLIMIT_CEILING, "lifted peak %u, unity %u",
	      (unsigned)s.tx_mic_peak, (unsigned)quiet_peak);

	// Loud: at unity its peaks are near full scale, so +12 dB would clip
	double loud = loopback_rms(MICLIMIT_UNITY, 7000, &s);
	uint32_t loud_peak = s.tx_mic_peak;
	CHECK(loud_peak > MICLIMIT_CEILING / 2, "the loud voice is not loud: peak %u", (unsigned)loud_peak);
	double held = loopback_rms(g12, 7000, &s);
	CHECK(s.tx_mic_peak <= MICLIMIT_CEILING && s.tx_mic_peak > MICLIMIT_CEILING - 2000, "loud at +12 dB: peak %u",
	      (unsigned)s.tx_mic_peak);
	CHECK(s.tx_mic_low_q8 < g12 && miclimit_q8_db((uint16_t)s.tx_mic_low_q8) <= 2, "the limiter's lowest gain %d dB",
	      miclimit_q8_db((uint16_t)s.tx_mic_low_q8));
	db = 20 * log10(held / loud);
	// Held to the 1-2 dB its peak allows, not the 12 asked for, and not pumped down below unity
	CHECK(db > -0.5 && db < 3, "the held voice came out %.1f dB over unity", db);
}

// The decoded voice's gain on the speaker (hal_radio_t.spk_voice_db): quiet speech comes out 9 dB louder; loud speech
// is held under the limiter's ceiling instead of clipping
static void testSpkVoiceGain(void)
{
	p25_voice_stats_t s;
	double quiet = loopback_rms(MICLIMIT_UNITY, 500, &s);
	p25VoiceSetSpkGainQ8(miclimit_db_q8(9));
	double lifted = loopback_rms(MICLIMIT_UNITY, 500, &s);
	double db = 20 * log10(lifted / quiet);
	CHECK(db > 8 && db < 10, "9 dB on the speaker came out as %.1f dB", db);
	(void)loopback_rms(miclimit_db_q8(12), 7000, &s);
	CHECK(loop_spk_peak <= MICLIMIT_CEILING && loop_spk_peak > MICLIMIT_CEILING / 2, "loud voice at +9 dB: peak %d",
	      loop_spk_peak);
	p25VoiceSetSpkGainQ8(MICLIMIT_UNITY);
}

#define KEYUP_BLOCKS	18

// A radio's mic at key-up right after the talk permit, its first six blocks as the board delivered them (the path
// switching on, swinging to full scale both ways and drifting back to its rest level of about 2320)
static const int16_t keyup_real[6 * AUDIO_BLOCK_SAMPLES] = {
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2223, 2179, 2232,
	2162, 2234, 2202, 2160, 2320, 1948, 2684, 1262, 4095, -25151, -32768, -31966, -32768, -32706, -32768, -32768,
	-32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768,
	-32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768,
	-32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32768, -32202, -31253, -30325, -29427, -28553, -27705, -26881,
	-26080, -25305, -24548, -23815, -23102, -22408, -21733, -21081, -20443, -19827, -19230, -18648, -18081, -17531, -16994, -16475,
	-15973, -15483, -15005, -14545, -14091, -13653, -13227, -12812, -12416, -12024, -11646, -11273, -10913, -10566, -10225, -9897,
	-9577, -9267, -8964, -8668, -8381, -8104, -7835, -7573, -7319, -7071, -6829, -6592, -6361, -6141, -5924, -5712,
	-5510, -5310, -5117, -4930, -4744, -4566, -4395, -4222, -4062, -3904, -3749, -3599, -3452, -3310, -3167, -3035,
	-2901, -2776, -2649, -2529, -2414, -2300, -2187, -2079, -1973, -1873, -1770, -1673, -1585, -1490, -1402, -1314,
	-1229, -1147, -1068, -986, -908, -839, -767, -696, -626, -561, -497, -430, -376, -311, -263, -195,
	-144, -104, -40, 6, 51, 96, 158, 198, 244, 289, 329, 371, 408, 449, 488, 525,
	560, 597, 628, 661, 696, 729, 759, 788, 819, 846, 870, 898, 923, 952, 979, 999,
	1028, 1050, 1071, 1094, 1113, 1135, 1158, 1174, 1195, 1213, 1231, 1253, 1267, 1284, 1304, 1316,
	1334, 1349, 1362, 1381, 1393, 1408, 1421, 1432, 1449, 1461, 1473, 1484, 1499, 1510, 1518, 1529,
	1542, 1555, 1562, 1570, 1581, 1590, 1603, 1613, 1620, 1628, 1634, 1645, 1649, 1658, 1665, 1671,
	1681, 1682, 1702, 1687, 1721, 1745, 3500, 5847, 7311, 9219, 11126, 12920, 14635, 16255, 17805, 19277,
	20684, 22023, 23298, 24524, 25693, 26804, 27878, 28889, 29840, 30732, 31583, 32346, 32767, 32767, 32767, 32767,
	32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767,
	32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767,
	32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767, 32761,
	32439, 32115, 31797, 31472, 31151, 30819, 30486, 30148, 29811, 29474, 29145, 28824, 28501, 28176, 27851, 27525,
	27189, 26854, 26531, 26220, 25908, 25598, 25282, 24970, 24655, 24340, 24027, 23721, 23433, 23140, 22860, 22565,
	22273, 21983, 21690, 21415, 21134, 20873, 20607, 20336, 20071, 19805, 19539, 19283, 19034, 18789, 18554, 18308,
	18071, 17833, 17594, 17357, 17127, 16908, 16693, 16481, 16268, 16054, 15844, 15637, 15428, 15225, 15032, 14842,
	14654, 14475, 14290, 14109, 13924, 13744, 13573, 13405, 13243, 13083, 12925, 12763, 12608, 12446, 12294, 12142,
	11996, 11858, 11720, 11584, 11450, 11318, 11175, 11043, 10917, 10792, 10669, 10554, 10443, 10325, 10203, 10089,
	9973, 9865, 9762, 9659, 9567, 9469, 9369, 9266, 9158, 9068, 8973, 8892, 8805, 8725, 8641, 8556,
	8466, 8374, 8299, 8221, 8146, 8070, 8005, 7937, 7864, 7786, 7710, 7642, 7579, 7512, 7450, 7392,
	7337, 7272, 7206, 7148, 7085, 7034, 6979, 6928, 6882, 6832, 6777, 6714, 6661, 6616, 6573, 6527,
	6486, 6448, 6404, 6350, 6299, 6257, 6222, 6187, 6148, 6111, 6084, 6041, 5990, 5946, 5910, 5882,
	5853, 5819, 5791, 5761, 5725, 5685, 5645, 5620, 5595, 5568, 5543, 5519, 5488, 5454, 5419, 5388,
	5361, 5346, 5326, 5301, 5277, 5256, 5226, 5191, 5168, 5149, 5131, 5112, 5092, 5072, 5052, 5024,
	4996, 4981, 4963, 4947, 4929, 4909, 4895, 4878, 4846, 4825, 4817, 4802, 4787, 4770, 4754, 4739,
	4716, 4691, 4675, 4667, 4655, 4645, 4626, 4618, 4604, 4580, 4560, 4550, 4540, 4532, 4521, 4504,
	4493, 4475, 4457, 4442, 4434, 4429, 4419, 4410, 4398, 4384, 4372, 4352, 4338, 4339, 4335, 4324,
	4315, 4299, 4288, 4271, 4258, 4244, 4244, 4239, 4232, 4216, 4204, 4197, 4179, 4170, 4163, 4158,
	4156, 4145, 4138, 4125, 4113, 4107, 4087, 4083, 4081, 4078, 4074, 4059, 4053, 4041, 4024, 4011,
	4012, 4011, 4011, 4004, 3993, 3984, 3967, 3956, 3946, 3949, 3944, 3944, 3937, 3925, 3915, 3903,
	3893, 3886, 3886, 3885, 3883, 3876, 3867, 3858, 3849, 3833, 3831, 3832, 3832, 3832, 3824, 3812,
	3800, 3787, 3784, 3781, 3785, 3784, 3777, 3770, 3759, 3747, 3741, 3735, 3736, 3734, 3730, 3724,
	3714, 3707, 3700, 3691, 3688, 3688, 3684, 3684, 3676, 3668, 3659, 3648, 3642, 3639, 3641, 3644,
	3639, 3632, 3625, 3615, 3606, 3597, 3595, 3598, 3596, 3592, 3589, 3578, 3566, 3558, 3549, 3551,
	3552, 3553, 3551, 3541, 3534, 3531, 3519, 3513, 3517, 3514, 3513, 3506, 3507, 3496, 3486, 3477,
	3475, 3480, 3475, 3474, 3464, 3463, 3458, 3447, 3438, 3433, 3437, 3441, 3433, 3431, 3425, 3417,
	3409, 3400, 3399, 3402, 3398, 3397, 3395, 3391, 3385, 3377, 3371, 3368, 3371, 3370, 3367, 3366,
	3360, 3351, 3337, 3334, 3334, 3334, 3336, 3334, 3329, 3326, 3315, 3305, 3299, 3301, 3303, 3302,
	3299, 3297, 3291, 3280, 3276, 3271, 3267, 3271, 3269, 3266, 3265, 3257, 3255, 3246, 3242, 3243,
	3246, 3243, 3241, 3238, 3232, 3226, 3217, 3216, 3213, 3216, 3218, 3214, 3211, 3203, 3191, 3187,
	3185, 3187, 3192, 3189, 3187, 3176, 3172, 3163, 3156, 3160, 3161, 3163, 3159, 3157, 3150, 3142,
	3134, 3131, 3131, 3131, 3130, 3129, 3127, 3122, 3114, 3106, 3103, 3105, 3107, 3105, 3101, 3098,
	3089, 3086, 3081, 3080, 3082, 3081, 3083, 3080, 3075, 3064, 3064, 3059, 3057, 3060, 3057, 3052,
	3050, 3048, 3044, 3036, 3030, 3029, 3028, 3031, 3029, 3024, 3017, 3015, 3013, 3012, 3009, 3007,
	3010, 3004, 3001, 2999, 2994, 2989, 2988, 2986, 2988, 2985, 2981, 2981, 2974, 2973, 2967, 2965,
	2967, 2966, 2966, 2958, 2956, 2954, 2950, 2946, 2945, 2946, 2945, 2940, 2936, 2934, 2933, 2932,
};
// A quiet mic that rests off zero, with the board's path settling at key-up (as measured on a radio: 2330 at rest, a
// spike up to full scale in the first block, its tail into the next two): encoded and played back, the
// transmission's start is as quiet as the rest. Before, the encoder's high-pass met the offset as a step, and the
// tail as a slow ramp: a thump
static int keyup_peak(int drift, bool real)
{
	static uint8_t frames[KEYUP_BLOCKS][P25_IMBE_BYTES];
	int n = 0, fed = 0, peak = 0;
	uint32_t seed = 1;
	p25_voice_stats_t s;

	begin();
	p25VoiceTx(true);
	for (int b = 0; b < KEYUP_BLOCKS; b++) {
		int16_t mic[AUDIO_BLOCK_SAMPLES], spk[AUDIO_BLOCK_SAMPLES];
		for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++) {
			seed = seed * 1103515245u + 12345u;
			int v = 2330 + (int)((seed >> 16) % 41) - 20;	// the rest level and a little hiss
			int t = b * AUDIO_BLOCK_SAMPLES + i, nr = (int)(sizeof keyup_real / sizeof keyup_real[0]);
			if (real && t < nr) {
				v = keyup_real[t];
			} else if (real) {
				v += (int)((keyup_real[nr - 1] - 2330) * exp(-(t - nr) / 260.0));	// the rest of its drift back
			} else {
				v += (int)(30000 * exp(-t / 60.0));	// the path settling: a spike and its tail
				v += (int)(drift * exp(-t / 800.0));	// after the speaker played: a slow drift (100 ms)
			}
			mic[i] = (int16_t)v;
		}
		p25VoiceAudioBlock(mic, spk, NULL);
		while (n < KEYUP_BLOCKS && hk->tx_voice(frames[n], NULL))
			n++;
	}
	p25VoiceTx(false);
	CHECK(n == KEYUP_BLOCKS, "frames taken %d of %d", n, KEYUP_BLOCKS);
	hk->rx_start(NULL, NULL);
	for (int b = 0; b < 4 * KEYUP_BLOCKS; b++) {
		int16_t mic[AUDIO_BLOCK_SAMPLES] = { 0 }, spk[AUDIO_BLOCK_SAMPLES];
		while (fed < n && fed < 2 * P25_VOICE_FRAMES)
			hk->rx_voice(frames[fed++], 0, NULL);
		p25VoiceAudioBlock(mic, spk, NULL);
		for (int k = 0; k < AUDIO_BLOCK_SAMPLES; k++) {
			int a = spk[k] < 0 ? -spk[k] : spk[k];
			peak = a > peak ? a : peak;
		}
		p25VoiceGetStats(&s);
		if (s.rx_frames == (uint32_t)n)
			break;
		if (fed < n)
			hk->rx_voice(frames[fed++], 0, NULL);
	}
	hk->rx_end(NULL);
	CHECK(s.rx_frames == (uint32_t)n, "frames played %u of %d", (unsigned)s.rx_frames, n);
	return peak;
}

static void testKeyUpThump(void)
{
	int peak = keyup_peak(0, false);
	CHECK(peak < 300, "the key-up of a mic at rest off zero played back at %d", peak);
	// Keyed right after a beep or the talk permit (as measured: the level drifts some 2000 counts for 100 ms)
	peak = keyup_peak(2000, false);
	CHECK(peak < 300, "the key-up after a beep played back at %d", peak);
	// The radio's own capture of that
	peak = keyup_peak(0, true);
	CHECK(peak < 300, "the captured key-up after the talk permit played back at %d", peak);
}

// A beep's own stream left the speaker route on and the transmission took the running stream over (#705): the
// first block gives the route back
static void testRouteTakeover(void)
{
	begin();
	spk_on = true;		// the beep's callback routed the speaker
	p25VoiceTx(true);
	block();
	CHECK(!spk_on, "the beep's route left on after the takeover");
	p25VoiceTx(false);
	p25VoiceEnd();
}

int main(void)
{
	p25VoiceInit(&audio);
	hk = p25VoiceHooks();
	testPlayback();
	testBadAndOverflow();
	testShortCallAndNewCall();
	testMixerAndTx();
	testTransmit();
	testMicGainLimiter();
	testSpkVoiceGain();
	testRouteTakeover();
	testKeyUpThump();
	printf("p25VoiceTest: %d checks, %d failed\n", checks, failures);
	return failures ? 1 : 0;
}
