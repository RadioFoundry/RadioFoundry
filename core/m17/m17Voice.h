// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * M17 voice between the engine (m17_engine.h) and the board's PCM audio (hal_audio_t).
 * docs/spec/m17.md 9.
 *
 *  RX: rx_voice_fec queues each stream frame's two codec frames. The audio block callback takes one
 *      per 20 ms and decodes it. Playback starts once four codec frames are queued (two stream frames)
 *      and one more block has passed. A frame whose Viterbi count is over 12, a frame placed by
 *      counting, and a block with nothing queued during a call go to c2fx as lost (NULL bitstream).
 *      The codec repeats, fades, then mutes. This file does not fade again. When a call ends, one more block plays
 *      what c2fx_dec_flush returns, the last 10 ms still inside the decoder. The decoder is initialized at the first
 *      call of a session (a new channel), after a retarget (m17VoiceRetarget) and after the bench, never per call:
 *      it keeps the background level it learned from the channel (c2fx docs/integration.md).
 *
 *  TX: the audio callback encodes each 20 ms microphone block. The engine takes two packed
 *      codec frames per stream frame, or supplies its own fallback when a pair is unavailable.
 *
 * Begin, Poll, Halt, End, TxStart, TxKeyed, TxRelease and TxStop run in the radio task. The TX hooks
 * (tx_voice, tx_voice_more) run where the engine is read: in the radio task while the air session primes, then
 * in the modem task, from the provider's TX space events. The provider queues RX, and the audio callback runs
 * the codecs. Each queue has one producer and one consumer at a time.
 *
 * The caller supplies codec scratch, decoder state, queues and, for TX, encoder state.
 */
#ifndef RFOUNDRY_M17_VOICE_H
#define RFOUNDRY_M17_VOICE_H

#include "config.h"

#if CONFIG_M17 && CONFIG_M17_VOICE

#include <stdbool.h>
#include <stdint.h>
#include "hal_audio.h"
#include "m17_engine.h"

#define M17_VOICE_QUEUE		16	// codec frames (8 stream frames), power of two
#define M17_VOICE_PRIME		4	// queued before playback: two stream frames
#define M17_VOICE_LEAD		1	// silent block after that
#define M17_VOICE_ERR_MAX	12	// Viterbi corrections at or under this are decoded
// Transmit (docs/spec/m17.md 9.3). The queue, in codec frames, power of two: the held silence, the live speech of a
// first pull as late as 150 ms after keying (5 blocks), and room for a late modem task
#define M17_VOICE_TX_QUEUE	8
#define M17_VOICE_TX_HELD	3	// held silent blocks queued at most: the rest are encoded and discarded
// Pulls come up to 60 ms apart (three blocks). The first pair goes once this many blocks are queued, or one fewer with
// the mic's speech among them
#define M17_VOICE_TX_LEAD	4
// A decode can take most of the CPU, and only the idle task feeds the hang check (app/watchdog.h). Once the idle task
// has been out this long, received voice is silence instead of decodes until it has run (m17VoiceSetIdleOut): a third
// of the hang check's shortest limit (3 s), so the tasks that waited for the CPU have the rest to finish in
#define M17_VOICE_SHED_MS	1000u
// After our transmission ends, a call joined late (its LSF missed: it began while we transmitted) from our own
// callsign is our over repeated back by a hotspot or repeater and is not played (m17VoiceOwnEcho). 1 s: the late
// join needs up to a superframe (6 frames, 240 ms) of LICH for the source, after a turnaround of a few hundred ms;
// an ECHO reply is a new stream with its own LSF and plays whenever it comes
#define M17_VOICE_OWN_ECHO_MS	1000u
// Codec 2's input gain, on top of the board's mic gain (radio_mic_pcm_q8) and under the same limiter
// (docs/spec/radio-features.md 3.6, "Level per mode"). The board's gain is set for DMR, whose AMBE+2 codec decodes
// about 14 dB over its input; Codec 2 decodes at its input level (within about 1 dB on speech at -30 to -60 dBFS), so
// without this an over decodes 13 dB under DMR's for the same mic. 9, about DMR's level - 4 dB: 15 (2026-12-02, as loud
// as M17 goes unclipped) decoded about 6 dB over DMR, NXDN and P25 on the same input on both radios, and sounded far
// too hot by ear (bench and owner, 2026-12-07)
#define M17_VOICE_CODEC_DB	9

struct m17_rx;

typedef struct {
	uint8_t seq;
	uint8_t lost;		// 1: c2fx_decode with a NULL bitstream
	uint8_t bits[8];
} m17_voice_entry_t;

// The caller's queue. The live call's counters are here; when the memory is released (End, or Begin with new memory)
// the receive counters are added into totals in BSS, so m17VoiceGetCounts reads them after the call until the next boot.
typedef struct {
	m17_voice_entry_t q[M17_VOICE_QUEUE];
	uint32_t rx_frames;	// codec frames decoded and played
	uint32_t rx_lost;	// codec frames given to the decoder as lost
	uint32_t rx_underruns;	// blocks with nothing queued during a call
	uint32_t rx_dropped;	// codec frames not queued: the queue was full (the provider task's count)
	uint32_t rx_discarded;	// codec frames queued and not played: an old call's, or a call ended before playback
	uint32_t rx_own;	// codec frames not queued: our own over repeated back (the provider task's count)
	uint32_t rx_shed;	// blocks not decoded: the idle task was out for M17_VOICE_SHED_MS or more
#if CONFIG_M17_STATIC_CODEC
	uint8_t tx[M17_VOICE_TX_QUEUE][8];
	uint32_t tx_encoded;	// encoded 20 ms blocks, including drops (m17v.tx_encoded)
	uint32_t tx_dropped;	// encoded 20 ms blocks dropped when full (m17v.tx_dropped)
	uint32_t tx_underruns;	// 40 ms pair requests underfilled during TX
#endif
} m17_voice_queue_t;

// The receive counters, since boot
typedef struct {
	uint32_t frames, lost, underruns, dropped, discarded, own, shed;
	uint32_t spk_reprimes;	// the board's speaker queue ran out and was primed again (hal_audio_t.spk_reprimes)
} m17_voice_rx_counts_t;

typedef struct {
	// Since boot (m17v.rx_*): they survive the call's memory
	uint32_t rx_frames;
	uint32_t rx_lost;
	uint32_t rx_underruns;
	uint32_t rx_dropped, rx_discarded, rx_own, rx_shed;
	uint32_t spk_reprimes;
	// The latest received call's share of them (m17v.last_*), from its first block played
	m17_voice_rx_counts_t last;
	// The active session's transmit counters, zero without one
	uint32_t tx_encoded, tx_dropped, tx_underruns;
	// The latest transmission's mic, as DMR's voice.tx_mic_*: the largest raw sample (before the high-pass), the
	// largest sample the encoder got (after the gain; 0 at unity gain) and the limiter's lowest gain (Q8)
	uint16_t tx_mic_peak, tx_enc_peak, tx_mic_low_q8;
	// The live mic's speech level, as the off-air measure: the RMS of the loudest 30 % of its 100 ms windows, raw
	// (before the high-pass and the gain) and AC only, dBFS (INT16_MIN before a window), and the windows counted
	int16_t tx_mic_rms_db;
	uint16_t tx_mic_windows;
	int16_t tx_mic_dc;		// the latest block's mean, raw: the offset under the speech
	// Key-up: the blocks held silent until the board's mic route settled, and their largest raw sample (the step)
	uint16_t tx_mic_held, tx_mic_hold_peak;
	uint16_t tx_mic_muted;		// live blocks sent as silence: the mic gate was on (m17VoiceSetMicGate)
} m17_voice_counts_t;

// The receive FEC of plain stream frames that passed CAN squelch, per call and since boot (m17v.fec_*, docs/spec/m17.md
// 9.2). The provider task counts; a new call heard from its LSF or its LICH zeroes the call's
#define M17_VOICE_FEC_BINS	5	// Viterbi corrections per frame: 0, 1-2, 3-5, 6-11, 12 and over
typedef struct {
	uint32_t frames;		// stream frames decoded
	uint32_t sum;			// their Viterbi corrections
	uint32_t peak;			// the most in one frame
	uint32_t hist[M17_VOICE_FEC_BINS];
	uint32_t over;			// frames over M17_VOICE_ERR_MAX, given to the decoder as lost
	uint32_t lich_bad;		// frames whose LICH failed its Golay check, payload decoded anyway
	uint32_t lich_played;		// ... of them, at or under M17_VOICE_ERR_MAX: played
	uint32_t lsf;			// link setup frames whose CRC passed
	uint32_t lsf_sum, lsf_peak;	// their Viterbi corrections
} m17_voice_fec_t;

// Set the board's PCM audio interface once at startup
void m17VoiceInit(const hal_audio_t *audio);
// Radio task, every tick: our callsign as an M17 address (0: none) and whether a transmission is under way (keyed up
// to its end). While it is and for M17_VOICE_OWN_ECHO_MS after, a call joined late whose source is own is not played,
// as DMR's own-ID echo rule (DMR_CALL_OWN_ECHO_MS); another station, and a call heard from its LSF, play
void m17VoiceOwnEcho(uint64_t own, bool transmitting, uint32_t now_ms);
// Radio task, before the air session can deliver frames. A NULL or misaligned pointer leaves the path idle
void m17VoiceBegin(void *scratch, void *state, void *queues, const struct m17_rx *rx);
// Radio task, every tick: starts the stream once a playable frame is queued
void m17VoicePoll(void);
// Radio task. End the old call on a retune; the consumer discards frames from the old channel
void m17VoiceHalt(void);
// Radio task: what the session listens for changed without a new session (talk group, CAN). The next call starts the
// decoder afresh: the background level learned on the old one means nothing there
void m17VoiceRetarget(void);
// Radio task, after the air session is closed: the stream stops, then the caller's memory is unused
void m17VoiceEnd(void);
// Radio task. The aligned encoder state must remain valid until TxStop, Halt or End returns.
bool m17VoiceTxStart(void *encoder);
// Radio task, once the board has keyed (hal_radio_t.tx() returned): its mic route is set, so the mic goes live a few
// blocks later. Until then the encoder gets silence (m17Voice.c, MICLIMIT_KEYUP_BLOCKS)
void m17VoiceTxKeyed(void);
// Radio task, at PTT release, before m17_engine_tx_stop: the mic stops, the encoder's delayed block is flushed and the
// engine sends what is queued, then the end of transmission. The PCM stream stops at m17VoiceTxStop, or at
// m17VoicePoll once the queue is drained
void m17VoiceTxRelease(void);
// Radio task: transmit voice ends now (transmission done, failure, abort, retune, session end). Queued frames are dropped
void m17VoiceTxStop(void);
// Whether the voice stream runs (its callback owns hal_audio_t). Radio task only
bool m17VoiceStreaming(void);
// Something else to hear while the stream runs (beeps), as ambeVoiceSetMixer: added into each speaker block, RX or
// TX, and true while it sounds (the speaker route stays on for it). NULL = none
typedef bool (*m17_voice_mixer_t)(int16_t *spk);
void m17VoiceSetMixer(m17_voice_mixer_t mixer);
// Decoded voice's gain on the speaker, Q8 (radio/voice_gain.h: the board's hal_radio_t.spk_voice_db), through a peak
// limiter before beeps are mixed in, as ambeVoiceSetSpkGainQ8. MICLIMIT_UNITY (the default): as decoded. Any task; from
// the next block
void m17VoiceSetSpkGainQ8(uint16_t q8);
// While transmitting, asked for each mic block before it is encoded: true sends a live block as silence (a beep on the
// speaker is in the mic too), as ambeVoiceSetMicGate. tx_start: the transmission's first block. NULL = none
typedef bool (*m17_voice_mic_gate_t)(bool tx_start);
void m17VoiceSetMicGate(m17_voice_mic_gate_t gate);
// How long the idle task has been out, in ms (watchdog_idle_out_ms), asked before each decode of received voice: from
// M17_VOICE_SHED_MS on, the frame is dropped and the block is silent, so a radio short of CPU gets to its idle task.
// NULL (the default) = never. Feeds nothing: a stuck task still ends in the hang check's restart
typedef uint32_t (*m17_voice_idle_out_t)(void);
void m17VoiceSetIdleOut(m17_voice_idle_out_t idle_out);
const m17_engine_hooks_t *m17VoiceHooks(void);
void m17VoiceGetCounts(m17_voice_counts_t *out);
// The latest call's receive FEC (zero before one) and the totals since boot or the last m17VoiceFecReset. Any task
void m17VoiceGetFec(m17_voice_fec_t *call, m17_voice_fec_t *total);
// Both to zero (the debug link's RESET_COUNTERS). A frame counted while it runs may be kept or lost
void m17VoiceFecReset(void);

// The codec bench and a live call share decoder state. False: a call holds it, so the bench must not enter
bool m17VoiceBenchEnter(void);
void m17VoiceBenchLeave(void);

// The audio block callback (exposed for tests)
void m17VoiceAudioBlock(const int16_t *mic, int16_t *spk, void *ctx);

#endif
#endif
