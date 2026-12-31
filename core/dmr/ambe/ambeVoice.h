// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
/*
 * DMR voice between the call stack (core/dmr/call, 72-bit air frames) and the board's PCM audio and vocoder
 * (hal_audio_t, hal_vocoder_t, 49 parameter bits).
 *
 *  RX: the call stack's voice sink FEC-decodes each frame (ambeFec) into a small queue; the audio block callback takes
 *      one frame per 20 ms, decodes it with the vocoder and plays it. Playback starts once a burst's worth (3 frames)
 *      is queued, so the 60 ms burst rhythm doesn't underrun. Frames with an uncorrectable C0, lost frames and
 *      underruns repeat the last good frame up to 3 times (60 ms), then play silence.
 *  TX: while the voice source is active, the audio callback encodes each mic block and FEC-encodes it into a queue
 *      that the source's next() empties at the air rate.
 *
 * Threading: the sink, source and ambeVoiceStop() run in the call stack's task; the vocoder runs only in the audio
 * callback (the board's audio task). The queues are single producer / single consumer, and call boundaries are
 * counters each side only reads from the other, so no locks. hal_audio_t.speaker_pcm() is called from the audio
 * callback.
 *
 * Audio streams from the first begin until ambeVoiceStop() (leaving DMR); the speaker PCM route is on only while a
 * call plays.
 */
#ifndef RFOUNDRY_AMBE_VOICE_H
#define RFOUNDRY_AMBE_VOICE_H

#include <stdint.h>
#include "config.h"
#include "hal_traits.h"
#include <stdbool.h>
#include "hal_audio.h"
#include "hal_vocoder.h"
#include "radio/beep.h"	// beep_seg_t
#include "dmr/call/dmr_call.h"

#define AMBE_VOICE_QUEUE	8	// frames each way (160 ms), power of two
#define AMBE_VOICE_PRIME	3	// frames queued before RX playback starts
#define AMBE_VOICE_REPEAT	3	// bad / missing frames concealed by repeating the last good one, then silence

typedef struct {
	uint32_t rx_in;		// frames the call stack handed in (the sink's frame calls)
	uint32_t rx_frames;	// frames decoded and played
	uint32_t rx_concealed;	// blocks played as a repeat of the last good frame (bad, lost, underrun)
	uint32_t rx_silence;	// blocks muted during a call (concealment exhausted, or no frame to repeat)
	uint32_t rx_calls;	// calls that started playing
	uint32_t rx_queue_max;	// most frames queued at once (of AMBE_VOICE_QUEUE)
	uint32_t rx_bad;	// frames with an uncorrectable C0
	uint32_t rx_bad_at[3];	// ... by place in the burst (first, second, third frame)
	uint32_t rx_lost;	// frames the call stack reported missing
	uint32_t rx_underruns;	// blocks with nothing queued during a call
	uint32_t rx_underrun_at;	// frames the call had played at its latest underrun: early = a prime too short, late = clocks
	uint32_t rx_overflows;	// frames dropped, queue full
	uint32_t rx_bit_errors;	// bits corrected by the FEC
	uint32_t rx_peak;	// largest decoded sample (absolute) in the latest call that played: near 0 = silent output
	// The checks a counter can't make: a modem that hands over the same stale voice bytes, or a stuck encoder, sends
	// or plays the same frame again and again with every other counter clean
	uint32_t rx_repeats;	// good frames whose parameter bits equal the call's previous good frame
	uint32_t tx_repeats;	// encoded frames whose parameter bits equal the transmission's previous frame
	uint32_t tx_mic_peak;	// largest mic sample (absolute) the board delivered in the latest transmission: 0 = no mic
	// The mic gain's limiter in the latest transmission (core/dsp/miclimit.h): the lowest gain it used, Q8 (the
	// set gain when it never cut; 256 at unity, which skips it), and the largest sample the encoder got after the gain
	uint32_t tx_mic_low_q8;
	uint32_t tx_enc_peak;
	uint32_t tx_frames;	// frames encoded
	uint32_t tx_overflows;	// encoded frames dropped, queue full (the stack didn't pull)
	// What the mic delivered in the latest transmission, block by block (20 ms), to tell speech from a cut or
	// disconnected mic: a peak can't (one click or a stray byte makes it large). A block's level is the mean square of
	// its sample-to-sample differences (a high pass: hum and rumble don't count) in 3 dB steps (10 log10, rounded down):
	// 0 silent, 6 = 2 LSB rms, about 84 a full-scale 1 kHz sine. Speech moves 20 dB and more between syllables and
	// pauses; an analog floor, a hum and a digital zero stay within a few dB
	uint32_t tx_mic_level_db;	// the 90th percentile block's level (the loud parts), dB re 1 LSB
	uint32_t tx_mic_spread_db;	// that minus the 10th percentile block's level, dB
	uint32_t tx_mic_zc;		// the median block's zero crossings (of 160): speech 5-40, white noise about 80
	uint32_t tx_mic_blocks;		// blocks counted
	uint32_t tx_mic_muted;		// blocks sent as silence in the latest transmission: the mic gate was on (a beep)
} ambe_voice_stats_t;

// audio and vocoder from the board; vocoder->present() false: frames are still queued and counted, but play silence
// and TX sends the vocoder's output (silence)
void ambeVoiceInit(const hal_audio_t *audio, const hal_vocoder_t *vocoder);
const dmr_voice_sink_t *ambeVoiceSink(void);
const dmr_voice_source_t *ambeVoiceSource(void);
// Stop the audio stream (leaving DMR mode); the next begin restarts it
void ambeVoiceStop(void);
// Start the audio stream now, for a voice path whose frames come from a task that must not start it (NXDN's
// provider task, radio/radio_nxdn.c): the sink's begin then finds it running. The task that calls ambeVoiceStop
void ambeVoiceStart(void);
// Whether the voice stream runs (its callback owns hal_audio_t). Call task only
bool ambeVoiceStreaming(void);
// Something else to hear while the voice stream runs (beeps): called at the end of each audio block with the speaker
// block, adds into it and returns true while it sounds (the speaker route is kept on for it). NULL = none
typedef bool (*ambe_voice_mixer_t)(int16_t *spk);
void ambeVoiceSetMixer(ambe_voice_mixer_t mixer);
// While transmitting, asked before each mic block is encoded: true sends the block as silence. The speaker's sound
// reaches the mic, so a beep the mixer plays during a transmission would go on air with the voice (issue 532); the
// gate (radio/beep.h beep_mic_echo) covers the beep and its way back. The test signal and signaling tones go out as
// they are. tx_start: the first ask of a transmission. NULL = none
typedef bool (*ambe_voice_mic_gate_t)(bool tx_start);
void ambeVoiceSetMicGate(ambe_voice_mic_gate_t gate);
// Decoded voice's gain on the speaker, Q8 (radio/voice_gain.h: the board's hal_radio_t.spk_voice_db), through a peak
// limiter before beeps are mixed in. MICLIMIT_UNITY (the default): as decoded. Any task; from the next block
void ambeVoiceSetSpkGainQ8(uint16_t q8);
// Nothing on the speaker, beeps included, and its route kept off (a radio inhibit, p25-trunking.md 5.1). Any task;
// from the next block
void ambeVoiceSetSpkMute(bool on);
ambe_voice_mic_gate_t ambeVoiceMicGate(void);	// the gate set, for the host tests
// Microphone gain for DMR transmissions, Q8 (256 = as the board delivers it): the samples go through a peak limiter
// (core/dsp/miclimit.h) before the vocoder, so a gain that lifts a quiet mic doesn't clip a loud one. Any task;
// a transmission starts at the gain set then and follows a change from its next block. Set through radio_set_mic_gain
// (radio/mic_gain.h): the Mic gain step where the board doesn't take it, plus the board's hal_radio_t.mic_pcm_db
void ambeVoiceSetMicGainQ8(uint16_t q8);
// Test signal for DMR transmissions (the debug link's RADIO op 33, RAM only): on, the encoder gets a generated tone
// that changes pitch every 60 ms in place of the mic, so an over carries known, varying audio whatever the mic hears
// (the HIL audio smoke test). Any task
#if CONFIG_SIG_TONES
// A tone sequence (up to SIG_AIR_STEPS steps of {Hz, ms}, sigtone.h) sent as voice in place of the mic: from the next block
// of the transmission, or from its first if it has not started. Encoded as a tone frame, noise reduction off for it.
// final: after the tone the mic stays muted until the transmission ends (an end of transmission tone). The encoder
// waits for room in its queue, so none of the tone is lost. Radio task. A request for a transmission that never
// starts is cancelled by ambeVoiceTxToneCancel (the stack's end of transmission drops it too, in the audio callback)
void ambeVoiceTxTone(const beep_seg_t *steps, uint8_t n, bool final);
void ambeVoiceTxToneCancel(void);
#endif
void ambeVoiceSetTestSignal(bool on);
bool ambeVoiceTestSignal(void);
// Encode options for DMR transmissions (VOCODER_OPT_*, default VOCODER_OPT_DEFAULT; Settings > Talk & listen > Mic
// noise reduction). Handed to the vocoder in the audio callback before the next frame it encodes. Any task
void ambeVoiceSetEncodeOptions(uint32_t opts);
// The options in force (those set that the vocoder takes), and the ones the vocoder takes (0: none, or no vocoder)
uint32_t ambeVoiceEncodeOptions(void);
uint32_t ambeVoiceEncodeOptionsSupported(void);
// The transmit audio comes from a host (USRP), not the microphone: it needs no noise reduction, and the encoder's
// options cost CPU a serial-linked radio is short of while the host's stream arrives. While on, every frame is encoded
// with no options and without the microphone's gain (the host's audio is at line level; raised by the mic gain it ran
// into the limiter, and the encoder took half as long again per frame). The options and gain set stay as they are for
// the next microphone transmission. Any task. Built with CONFIG_NET_USRP
void ambeVoiceHostAudio(bool on);
void ambeVoiceGetStats(ambe_voice_stats_t *out);
// Zero the counters (the debug link's RESET_COUNTERS). Counters only: no state changes. From any task; an increment
// racing the reset may survive it
void ambeVoiceResetStats(void);
#if RFOUNDRY_PACKET_MODEM
// Count a frame the modem plays itself (radio_req_voice_copy) in rx_in, rx_bad, rx_bit_errors and rx_repeats, without
// queuing it. Call task, in place of the sink
void ambeVoiceRxCount(const uint8_t ambe72[DMR_AMBE_FRAME_BYTES]);
#endif

// Voice capture (CONFIG_VOICE_CAPTURE): the next n (up to AMBE_VOICE_CAP) frames received, raw as on air, each frame or
// a lost one in order. Arm clears what was captured; 0 stops. For receive tests that compare the bits with what was
// sent (debug link RADIO op 41, the voice_cap view)
#define AMBE_VOICE_CAP	32u
typedef struct {
	uint8_t lost;			// 1: a frame the call stack lost (frame all zero)
	uint8_t frame[DMR_AMBE_FRAME_BYTES];
} ambe_cap_entry_t;
void ambeVoiceCaptureArm(uint8_t n);
// The frames captured so far (count returned), and how many were asked for
uint8_t ambeVoiceCapture(const ambe_cap_entry_t **entries, uint8_t *want);

// The audio block callback (exposed for tests; not built with RFOUNDRY_MCU_VOICE 0): one 20 ms block in, one out
void ambeVoiceAudioBlock(const int16_t *mic, int16_t *spk, void *ctx);

#endif
