// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// A beep while M17 voice owns the PCM stream (core/m17/m17Voice.c with core/radio/beep.c). The fake board keeps one
// audio callback, as a real one does: a start installs its callback over the running one. A key beep between calls
// is mixed into the M17 stream and leaves it running, so the next call plays and a key-up encodes the microphone.
// A beep's own stream that an M17 call takes over is not stopped by the beep's stall check.
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "c2fx.h"
#include "m17/m17Voice.h"
#include "m17/m17_rx.h"
#include "radio/beep.h"
#include "radio/mic_gain.h"
#include "dsp/miclimit.h"

static int failures, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// --- the board's PCM audio: one callback slot ---

static audio_block_cb_t pcm_cb;
static void *pcm_ctx;
static bool spk_on;
static int starts, stops;

static bool fake_start(audio_block_cb_t cb, void *ctx)
{
	pcm_cb = cb;
	pcm_ctx = ctx;
	starts++;
	return true;
}
static void fake_stop(void)
{
	pcm_cb = NULL;
	stops++;
}
static void fake_speaker(bool on) { spk_on = on; }
static const hal_audio_t audio = { .start = fake_start, .stop = fake_stop, .speaker_pcm = fake_speaker };

// mic_gain.c
static hal_radio_t mock_radio;
const board_t board = { .radio = &mock_radio };
void ambeVoiceSetMicGainQ8(uint16_t q8) { (void)q8; }

// --- fake codec: a real frame plays its first byte, the encoder records the microphone ---

static int encodes;
static double encoded_rms;	// the RMS of the last block the encoder got

// The microphone is a 1 kHz sine (8 samples a cycle): the TX high-pass (120 Hz) passes it at |H| = 0.993, where it
// would remove a constant level. A block is 20 whole cycles, so its RMS is amplitude / sqrt 2
static int16_t sine_1k(int16_t amplitude, int i)
{
	static const double s8[8] = { 0, 0.70710678, 1, 0.70710678, 0, -0.70710678, -1, -0.70710678 };

	return (int16_t)lround(amplitude * s8[i & 7]);
}

// The encoder got the microphone's 1 kHz sine of this amplitude at unity gain: within 1 %
// The mic as the encoder gets it: through the high-pass (0.993 at 1 kHz) and Codec 2's input gain (m17Voice.h)
static bool encoded_mic(int16_t amplitude)
{
	double want = amplitude / sqrt(2.0) * 0.993 * miclimit_db_q8(M17_VOICE_CODEC_DB) / 256.0;

	return fabs(encoded_rms - want) <= 0.01 * want;
}

void c2fx_dec_init(c2fx_dec_t *d) { (void)d; }
void c2fx_decode(c2fx_dec_t *d, const uint8_t *bits, int16_t pcm[C2FX_FRAME_LEN], c2fx_scratch_t *scratch)
{
	(void)d;
	(void)scratch;
	for (int i = 0; i < C2FX_FRAME_LEN; i++)
		pcm[i] = bits == NULL ? 0 : (int16_t)bits[0];
}
void c2fx_dec_flush(c2fx_dec_t *d, int16_t pcm[C2FX_FRAME_LEN])
{
	(void)d;
	for (int i = 0; i < C2FX_FRAME_LEN; i++)
		pcm[i] = 0;
}
void c2fx_enc_init(c2fx_enc_t *enc) { (void)enc; }
void c2fx_encode(c2fx_enc_t *enc, const int16_t pcm[C2FX_FRAME_LEN], uint8_t bits[C2FX_BITS_BYTES],
		 c2fx_scratch_t *scratch)
{
	double sum = 0;

	(void)enc;
	(void)scratch;
	for (int i = 0; i < C2FX_FRAME_LEN; i++)
		sum += (double)pcm[i] * pcm[i];
	encoded_rms = sqrt(sum / C2FX_FRAME_LEN);
	encodes++;
	memset(bits, 0x5a, C2FX_BITS_BYTES);
}

// --- the radio task, as radio_sm.c runs it ---

static uint32_t now_ms;
static const m17_engine_hooks_t *hk;
static m17_rx_t rx;
static int16_t spk[AUDIO_BLOCK_SAMPLES];
static c2fx_enc_t encoder;

// What radio_sm.c's voice_streaming() asks for M17
static bool shared(void)
{
	return m17VoiceStreaming();
}

static void key_beep(void)
{
	beep_play(BEEP_KEY, 50, shared());
}

// One 20 ms block through whatever callback the board holds, then a radio poll. True: the speaker block had sound
static bool tick(int16_t mic_level)
{
	int16_t mic[AUDIO_BLOCK_SAMPLES];
	bool any = false;

	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++)
		mic[i] = sine_1k(mic_level, i);
	memset(spk, 0, sizeof spk);
	if (pcm_cb != NULL)
		pcm_cb(mic, spk, pcm_ctx);
	for (int i = 0; i < AUDIO_BLOCK_SAMPLES; i++)
		any = any || spk[i] != 0;
	now_ms += AUDIO_BLOCK_MS;
	m17VoicePoll();
	beep_service(shared(), now_ms);
	return any;
}

static void feed(uint16_t fn, uint8_t a, uint8_t b)
{
	uint8_t voice[16] = { 0 };

	voice[0] = a;
	voice[8] = b;
	hk->rx_voice_fec(voice, fn, 0, false, NULL);
}

// A whole received call: its first codec frame must reach the speaker
static void receive_call(uint8_t a, const char *what)
{
	bool heard = false;

	hk->rx_start(&rx, NULL);
	feed(1, a, a);
	feed(2, a, a);
	for (int i = 0; i < 4; i++)
		heard = tick(0) && spk[0] == (int16_t)a ? true : heard;
	CHECK(pcm_cb == m17VoiceAudioBlock, "%s: the M17 callback does not own the stream", what);
	CHECK(heard && spk_on, "%s: the call's PCM never reached the speaker", what);
	hk->rx_end(NULL);
	for (int i = 0; i < 6; i++)
		tick(0);
}

// A beep played to its end between calls. M17 rests its stream once a call has played out (review 111 finding 10), so
// the beep plays on its own; the next call takes the stream over (receive_call)
static void beep_between(const char *what)
{
	bool heard = false;

	key_beep();
	for (int i = 0; i < 20; i++)
		heard = tick(0) || heard;
	CHECK(heard, "%s: the beep was not heard", what);
	CHECK(!beep_busy(), "%s: the beep did not finish", what);
	CHECK(!m17VoiceStreaming() && pcm_cb != m17VoiceAudioBlock, "%s: M17 voice kept its stream after the call", what);
	CHECK(!spk_on, "%s: the speaker route stayed on after the beep", what);
}

static void begin(void *scratch, void *state, void *queues)
{
	m17VoiceEnd();
	pcm_cb = NULL;
	spk_on = false;
	rx.type_known = true;
	rx.lsf[M17_LSF_TYPE_OFFSET] = (uint8_t)((M17_TYPE_STREAM | M17_TYPE_VOICE) >> 8);
	rx.lsf[M17_LSF_TYPE_OFFSET + 1] = (uint8_t)(M17_TYPE_STREAM | M17_TYPE_VOICE);
	m17VoiceBegin(scratch, state, queues, &rx);
}

// Receive, beep, receive, beep, key up
static void test_beep_between_calls(void *scratch, void *state, void *queues)
{
	m17_voice_counts_t c;
	int before;

	begin(scratch, state, queues);
	receive_call(0x21, "first call");
	beep_between("after the first call");
	receive_call(0x42, "call after a beep");
	beep_between("after the second call");

	CHECK(m17VoiceTxStart(&encoder), "key-up after a beep could not start");
	m17VoiceTxKeyed();	// MICLIMIT_KEYUP_BLOCKS (3) blocks held: the fourth is the mic
	before = encodes;
	for (int i = 0; i < 4; i++)
		tick(1000);
	m17VoiceGetCounts(&c);
	CHECK(encodes == before + 4 && c.tx_encoded == 4, "key-up after a beep encoded %d blocks (%u counted)",
	      encodes - before, (unsigned)c.tx_encoded);
	CHECK(encoded_mic(1000), "key-up after a beep encoded %.1f RMS, not the microphone", encoded_rms);
	m17VoiceTxStop();
	m17VoiceEnd();
}

// A beep while M17 transmits is mixed in: the speaker route is up for it, and the microphone is still encoded
static void test_beep_during_tx(void *scratch, void *state, void *queues)
{
	m17_voice_counts_t c;
	bool heard = false;

	begin(scratch, state, queues);
	CHECK(m17VoiceTxStart(&encoder), "TX did not start");
	m17VoiceTxKeyed();
	tick(1000);
	key_beep();
	for (int i = 0; i < 20; i++)
		heard = tick(1000) || heard;
	m17VoiceGetCounts(&c);
	CHECK(heard, "a beep during TX was not mixed");
	CHECK(pcm_cb == m17VoiceAudioBlock && c.tx_encoded == 21 && encoded_mic(1000),
	      "a beep during TX stopped the encoder: %u blocks", (unsigned)c.tx_encoded);
	CHECK(!spk_on, "the speaker route stayed on after a beep during TX");
	m17VoiceTxStop();
	m17VoiceEnd();
}

// The beep's own stream runs when a call comes in: M17 takes it over, and the beep's stall check leaves it alone
static void test_call_takes_beep_stream(void *scratch, void *state, void *queues)
{
	begin(scratch, state, queues);
	key_beep();
	CHECK(pcm_cb == beep_audio_block, "precondition: the beep's own stream");
	tick(0);
	hk->rx_start(&rx, NULL);
	feed(1, 0x63, 0x63);
	feed(2, 0x63, 0x63);
	m17VoicePoll();
	CHECK(pcm_cb == m17VoiceAudioBlock, "the call did not take the stream over");
	for (int i = 0; i < 16; i++) {
		feed((uint16_t)(3 + i), 0x63, 0x63);
		tick(0);
	}
	CHECK(pcm_cb == m17VoiceAudioBlock && spk[0] == 0x63,
	      "the beep's stall check stopped the M17 call's stream");
	m17VoiceEnd();
}

// The board's speaker voice gain (hal_radio_t.spk_voice_db, radio/voice_gain.h) applies to M17 receive audio as it does
// to DMR, NXDN and P25: unset, or set to unity (a board value of 0), the level is the decoder's; 12 dB is about 4x
static int16_t call_level(uint8_t a)
{
	int16_t level = 0;

	hk->rx_start(&rx, NULL);
	feed(1, a, a);
	feed(2, a, a);
	for (int i = 0; i < 40; i++) {
		feed((uint16_t)(3 + i), a, a);
		tick(0);
		level = spk[0];
	}
	hk->rx_end(NULL);
	for (int i = 0; i < 6; i++)
		tick(0);
	return level;
}

static void test_spk_gain(void *scratch, void *state, void *queues)
{
	begin(scratch, state, queues);
	int16_t base = call_level(0x20);
	CHECK(base == 0x20, "no gain set: the level changed to %d", base);
	m17VoiceSetSpkGainQ8(MICLIMIT_UNITY);	// a board's 0 dB
	CHECK(call_level(0x20) == base, "a gain of unity changed the level");
	m17VoiceSetSpkGainQ8(miclimit_db_q8(12));
	int16_t loud = call_level(0x20);
	CHECK(loud > base * 3 && loud < base * 5, "12 dB gave %d for %d", loud, base);
	m17VoiceSetSpkGainQ8(MICLIMIT_UNITY);
	CHECK(call_level(0x20) == base, "back to unity: the level did not return");
	m17VoiceEnd();
}

int main(void)
{
	static uint64_t scratch[8];
	static uint64_t state[8];
	static uint64_t queues[(sizeof(m17_voice_queue_t) + 7) / 8];

	m17VoiceInit(&audio);
	beep_init(&audio);
	m17VoiceSetMixer(beep_mix);
	hk = m17VoiceHooks();

	test_beep_between_calls(scratch, state, queues);
	test_beep_during_tx(scratch, state, queues);
	test_call_takes_beep_stream(scratch, state, queues);
	test_spk_gain(scratch, state, queues);

	printf("# m17VoiceBeepTest: %d checks, %s\n", checks, failures ? "FAILED" : "PASSED");
	return failures ? 1 : 0;
}
