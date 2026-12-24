// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * Full-rate voice between a mode's engine (88-bit frames: P25, docs/spec/p25.md 5, and YSF's VW, docs/spec/ysf.md 3.5)
 * and the board's PCM audio (hal_audio_t). One mode uses it at a time.
 *
 *  RX: the engine hands each frame in (imbeVoiceRxFrame); the audio block callback takes one per 20 ms and decodes it
 *      with the full-rate decoder (core/mbe/imbe.h). Frames come several at a time (P25: nine, one LDU every 180 ms;
 *      VW: five every 100 ms), so playback starts once `prime` frames, one such group, are queued and IMBE_VOICE_LEAD
 *      more blocks have passed: the next group then arrives with that much to spare. A frame the FEC could not trust,
 *      and a block with nothing queued during a call, go to the decoder as bad: it repeats the last good frame, then
 *      mutes.
 *  TX: while a transmission is on (imbeVoiceTx) the audio block callback encodes each mic block with the full-rate
 *      encoder and queues the frame; the engine takes them one at a time (imbeVoiceTxNext). With none ready it says so
 *      and the engine sends silence (its tx_filler). The speaker is silent meanwhile.
 *
 * Threading: imbeVoiceBegin, imbeVoicePoll, imbeVoiceTx and imbeVoiceEnd run in the radio core's task, imbeVoiceRx* and
 * imbeVoiceTxNext in the provider's task, the decoder and the encoder only in the audio callback. Each queue is single
 * producer / single consumer and call boundaries are counters each side only reads from the other, as in
 * core/dmr/ambe/ambeVoice.c. No RTOS call. imbeVoiceEnd takes the memory away: the provider's calls must have ended.
 *
 * Memory is the caller's (imbe_voice_mem_t): it may be lent by something idle meanwhile (hal_vocoder_t.lend).
 */
#ifndef RFOUNDRY_IMBE_VOICE_H
#define RFOUNDRY_IMBE_VOICE_H

#include <stdbool.h>
#include <stdint.h>
#include "hal_audio.h"
#include "config.h"
#include "../mbe/imbe.h"
#include "../mbe/mbe_est.h"
#if CONFIG_MBE2400
#include "../mbe/mbe2400.h"
#endif

#define IMBE_VOICE_QUEUE	32	// frames (640 ms), power of two: two of P25's LDUs and room for jitter
#define IMBE_VOICE_PRIME_MAX	(IMBE_VOICE_QUEUE / 2)
#define IMBE_VOICE_LEAD		2	// blocks of silence after the prime, the margin for the next group
// Encoded frames waiting for the engine at most (320 ms), power of two; a mode takes fewer (imbeVoiceBegin). A YSF VW
// transmission has 260 ms of air (preamble, header, the CSD3 in the first frame) ahead of the first block's speech
#define IMBE_VOICE_TX_QUEUE	16

typedef struct {
	uint8_t seq;		// the call it belongs to
	uint8_t errs;		// what the FEC corrected, packed (IMBE_ERRS)
	uint8_t imbe[IMBE_BYTES];
} imbe_voice_entry_t;

typedef struct {
	uint8_t gen;		// the transmission it belongs to
	uint8_t imbe[IMBE_BYTES];
} imbe_voice_tx_entry_t;

// Everything the voice path needs while its mode runs: the queues, and the decoder's and the encoder's kept and scratch
// memory. A radio transmits or receives, so the two share the prediction state and the scratch; only the estimator's
// history is the encoder's own
typedef struct {
	imbe_voice_entry_t q[IMBE_VOICE_QUEUE];
	imbe_voice_tx_entry_t tq[IMBE_VOICE_TX_QUEUE];
	mbe_est_state_t est;
#if CONFIG_MBE2400
	union {
		imbe_dec_state_t st;
		mbe2400_state_t st24;	// the 2400 bit/s codec's, when the path runs it (imbeVoiceBegin2400)
	};
#else
	imbe_dec_state_t st;
#endif
	mbe_params_t pr;
	mbe_state_t ms;
	mbe_frame_t prev, cur;
	int32_t buf[MBE_BUF_WORDS];
} imbe_voice_mem_t;

typedef struct {
	uint32_t rx_in;		// frames the engine handed in
	uint32_t rx_frames;	// good frames decoded and played
	uint32_t rx_bad;	// frames the FEC could not trust (played as concealment). 2400 mode: counted as they play
	uint32_t rx_concealed;	// blocks the decoder filled from a bad or missing frame (repeat, then mute)
	uint32_t rx_calls;	// calls that started playing
	uint32_t rx_underruns;	// blocks with nothing queued during a call
	uint32_t rx_underrun_at;	// frames the call had played at its latest underrun
	uint32_t rx_overflows;	// frames dropped, queue full
	uint32_t rx_bit_errors;	// bits corrected by the FEC in good frames (2400 mode: a second word past correcting is 4)
	uint32_t rx_queue_max;	// most frames queued at once (of IMBE_VOICE_QUEUE)
	uint32_t rx_peak;	// largest decoded sample (absolute) in the latest call that played
	uint32_t tx_frames;	// frames handed to the engine for transmission
	uint32_t tx_encoded;	// mic blocks encoded
	uint32_t tx_dropped;	// encoded frames dropped, queue full (the engine took none in time)
	uint32_t tx_skipped;	// encoded frames not queued: the air's settle before the first symbol (imbeVoiceTxSkip)
#if CONFIG_IMBE_TX_TRIM
	uint32_t tx_trimmed;	// encoded frames taken off the queue unsent (imbeVoiceTxTrim; the engine's task counts these)
#endif
	uint32_t tx_silent;	// of tx_encoded, the frames the encoder made silence frames (no signal at all)
	uint32_t tx_mic_peak;	// largest mic sample (absolute, after the gain and its limiter) in the latest transmission
	uint32_t tx_mic_muted;	// blocks of it sent as silence: the mic gate was on (a beep, imbeVoiceSetMicGate)
	// The mic gain's limiter in the latest transmission (core/dsp/miclimit.h): the lowest gain it used, Q8 (the set
	// gain when it never cut; 256 at unity, which skips it)
	uint32_t tx_mic_low_q8;
} imbe_voice_stats_t;

// The board's PCM audio (NULL: frames are counted, nothing plays). Once, at start-up
void imbeVoiceInit(const hal_audio_t *audio);
// Start on mem (radio task, before the engine); the stream starts with the first call (imbeVoicePoll), or now
// (imbeVoiceStart). prime: frames queued before a call plays, 1..IMBE_VOICE_PRIME_MAX;
// tx_depth: encoded frames held for the engine at most, 1..IMBE_VOICE_TX_QUEUE
void imbeVoiceBegin(imbe_voice_mem_t *mem, uint8_t prime, uint8_t tx_depth);
#if CONFIG_MBE2400
// The same path on the 2400 bit/s codec (core/mbe/mbe2400.h: D-STAR's voice) until imbeVoiceEnd: frames are
// MBE2400_BYTES, carried in the first bytes of the IMBE_BYTES the frame calls take; errs is not used (the codec's
// frame carries its own FEC)
void imbeVoiceBegin2400(imbe_voice_mem_t *mem, uint8_t prime, uint8_t tx_depth);
#endif
void imbeVoiceStart(void);
// Radio task, every tick while it runs: starts the audio stream once a call is heard, or at once where the stream is
// slow to start (hal_audio_t.slow_start: the start is retried until the provider takes it)
void imbeVoicePoll(void);
// A transmission starts (the stream starts if it was not running; from the next block the mic is encoded) or ends.
// Radio task, around the engine's transmit calls
void imbeVoiceTx(bool on);
// Before imbeVoiceTx(true): the next transmission's first ms of microphone are encoded (the encoder's history) and
// not queued, the air time before its first symbol (hal_air_t.tx_settle_ms). Radio task
void imbeVoiceTxSkip(uint16_t ms);
#if CONFIG_IMBE_TX_TRIM
// The engine's task, before its first imbeVoiceTxNext of a transmission whose framing sends something else first (a
// preamble and a header): the frames encoded meanwhile are skipped but the newest keep, which the engine starts with.
// Without it they stay queued for the whole transmission: the voice is that much late, the queue that much nearer
// full, and what is still queued at the end is never sent. Counted in tx_trimmed
void imbeVoiceTxTrim(uint8_t keep);
#endif
// Microphone gain for its transmissions, Q8 (256 = as the board delivers it), through the same peak limiter as DMR's
// (core/dsp/miclimit.h). Any task; a transmission starts at the gain set then and follows a change from its next
// block. Set through radio_set_mic_gain (radio/mic_gain.h), with the same gain DMR gets: the Mic gain step where the
// board doesn't take it, plus the board's hal_radio_t.mic_pcm_db
void imbeVoiceSetMicGainQ8(uint16_t q8);
// Decoded voice's gain on the speaker, Q8 (radio/voice_gain.h: the board's hal_radio_t.spk_voice_db), through a peak
// limiter before beeps are mixed in. MICLIMIT_UNITY (the default): as decoded. Any task; from the next block
void imbeVoiceSetSpkGainQ8(uint16_t q8);
// Stop (radio task, after the engine): the stream stops and mem is free again
void imbeVoiceEnd(void);
// Whether the voice stream runs (its callback owns hal_audio_t). Radio task only
bool imbeVoiceStreaming(void);
// Something else to hear while the stream runs (beeps), as ambeVoiceSetMixer
typedef bool (*imbe_voice_mixer_t)(int16_t *spk);
void imbeVoiceSetMixer(imbe_voice_mixer_t mixer);
// While transmitting, asked before each mic block is encoded: true sends the block as silence (a beep on the speaker
// is in the mic too), as ambeVoiceSetMicGate; tx_start on the first ask of a transmission. NULL = none
typedef bool (*imbe_voice_mic_gate_t)(bool tx_start);
void imbeVoiceSetMicGate(imbe_voice_mic_gate_t gate);
imbe_voice_mic_gate_t imbeVoiceMicGate(void);	// the gate set, for the host tests
// Provider's task. A call that plays begins; its next frame, errs what the FEC corrected (IMBE_ERRS): frames with no
// call open begin one; it ended
void imbeVoiceRxStart(void);
void imbeVoiceRxFrame(const uint8_t imbe[IMBE_BYTES], uint8_t errs);
void imbeVoiceRxEnd(void);
// The encoder's next frame, false when none is ready
bool imbeVoiceTxNext(uint8_t imbe[IMBE_BYTES]);
void imbeVoiceGetStats(imbe_voice_stats_t *out);
void imbeVoiceResetStats(void);

// The audio block callback (exposed for tests): one 20 ms block in, one out
void imbeVoiceAudioBlock(const int16_t *mic, int16_t *spk, void *ctx);

#endif
