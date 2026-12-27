// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// HR_C7000 PCM audio shared by the boards (audio_pcm.c): the modem's two 10 ms PCM buffers in the shared SRAM as
// hal_audio_t, paced by the microphone interrupt
#ifndef HRC_AUDIO_PCM_H
#define HRC_AUDIO_PCM_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "config.h"
#include "hal_audio.h"
#include "modem/hrc7000/hrc7000.h"

#if CONFIG_DMR
// Once, from the radio init, after the modem is attached. speaker_pcm(on) switches the modem's speaker source between
// its FM demodulator and the CPU's PCM buffer (the radio owns the AUDIO_CONTROL bits); it runs with interrupts on
void hrc_audio_pcm_attach(hrc7000_t *modem, void (*speaker_pcm)(bool on));
// Optional: sound(true), from the timer interrupt, as the first chunk with a sample other than 0 goes to the FIFO after
// one without (a beep's tone after its lead-in, voice after silence; it plays within the FIFO's depth, 8 ms), and
// sound(false) once silence has followed long enough for the last of it to have played. A board whose amplifier pops
// can switch it with these, against the sound, not as the route opens and closes around it
void hrc_audio_pcm_on_sound(void (*sound)(bool on));
// Keep speaker PCM out of the prompt FIFO while another user owns it (APRS AFSK); what is queued plays after
void hrc_audio_pcm_hold(bool on);
// The stream's input: the modem's FM receive copy (fm_rx_audio.h, the stream's reader) while on, the microphone off.
// Task level, with the reader started before on and stopped after off (hrc_audio_tap.c)
void hrc_audio_pcm_fm_input(bool on);
// Blocks of the FM input that came short and went out as silence (counted once per run-out)
uint32_t hrc_audio_pcm_fm_underruns(void);
// A gain on the speaker samples, Q15 (32768 = as they come), for a volume below the codec DAC's floor
// (hrc7000_sample_gain_q15). From the next block on
void hrc_audio_pcm_spk_gain(uint16_t q15);

// The board's AUDIO_CONTROL b7 (ring play: speaker PCM, APRS AFSK), held clear while the gate is closed. Interrupts on
// or off
void hrc_audio_pcm_ring(hrc7000_t *modem, bool want);
// APRS AFSK's tones own ring play while they play: on whatever the board's speaker PCM asks meanwhile (a beep ending
// mid-frame would cut the tones), then back to the board's last hrc_audio_pcm_ring. Interrupts on or off
void hrc_audio_pcm_ring_tones(hrc7000_t *modem, bool on);
// From the DMR glue as the DMR engine or an air session starts to transmit. The prompt FIFO also feeds the modulator
// (modem-hrc7000.md 8.4): while the gate is closed, ring play is clear and nothing is pushed. It opens once the
// transmission has stopped (hrc_dmr_tx_active); on either edge the speaker queue is emptied. Task context
void hrc_audio_pcm_tx_gate(void);
// Speaker audio other than silence still queued or in the FIFO (hal_audio_t.spk_pending)
bool hrc_audio_pcm_spk_pending(void);
// The gate is closed: speaker audio queued now is dropped when it opens (hal_audio_t.speaker_blocked)
bool hrc_audio_pcm_speaker_blocked(void);
// The gate's counters, for the DMR glue's "pg" diagnostics line: closings, those that found a beep still sounding (its
// tail cut, never sent), checks that found ring play on while closed (never). Reset with the DMR counters
void hrc_audio_pcm_gate_stats(uint32_t *closings, uint32_t *late, uint32_t *ring_on);
void hrc_audio_pcm_gate_reset(void);

// The board's hal_audio_t: hrc_audio_pcm, or the board's own that adds its hooks (speaker_warm, speaker_lead_ms):
// { HRC_AUDIO_PCM_OPS, .speaker_warm = ..., .speaker_hang_s = ... }
bool hrc_audio_pcm_start(audio_block_cb_t cb, void *ctx);
void hrc_audio_pcm_stop(void);
void hrc_audio_pcm_speaker(bool on);
#if CONFIG_M17_VOICE && CONFIG_DEBUGLINK
bool hrc_audio_pcm_defer(void (*job)(void));
#define HRC_AUDIO_DEFER	, .defer = hrc_audio_pcm_defer
#else
#define HRC_AUDIO_DEFER
#endif
#define HRC_AUDIO_PCM_OPS	.start = hrc_audio_pcm_start, .stop = hrc_audio_pcm_stop, \
				.speaker_pcm = hrc_audio_pcm_speaker, .spk_pending = hrc_audio_pcm_spk_pending, \
				.speaker_blocked = hrc_audio_pcm_speaker_blocked, \
				.spk_reprimes = hrc_audio_pcm_spk_reprimes HRC_AUDIO_DEFER
extern const hal_audio_t hrc_audio_pcm;

// Block, overrun and underrun counters for diagnostics (underruns: the speaker queue ran out with the FIFO taking
// more while audio played; stays 0)
void hrc_audio_pcm_stats(uint32_t *blocks, uint32_t *overruns, uint32_t *underruns);
void hrc_audio_pcm_reset_stats(void);
// hal_audio_t.spk_reprimes: the speaker queue ran out mid-stream and was primed again, since boot
uint32_t hrc_audio_pcm_spk_reprimes(void);
#endif

// The microphone level for VOX (hal_power_t.mic_level), from the mic PCM (audio_pcm.c, drivers/audio/miclevel).
// HRC_MIC_LEVEL is the hook for a board's hal_power_t, NULL in a build without the PCM stream or VOX
#if CONFIG_DMR && CONFIG_VOX
uint8_t hrc_audio_pcm_mic_level(void);
// The meter now: its level, the last half's peak from its mean (0..32767), halves measured, running. Doesn't start it
void hrc_audio_pcm_mic_stats(uint8_t *level, uint16_t *peak, uint32_t *halves, bool *on);
#define HRC_MIC_LEVEL		hrc_audio_pcm_mic_level
#else
#define HRC_MIC_LEVEL		NULL
#endif

#if !CONFIG_DMR
static inline void hrc_audio_pcm_attach(hrc7000_t *modem, void (*speaker_pcm)(bool on)) { (void)modem; (void)speaker_pcm; }
static inline void hrc_audio_pcm_hold(bool on) { (void)on; }
static inline void hrc_audio_pcm_on_sound(void (*sound)(bool on)) { (void)sound; }
static inline void hrc_audio_pcm_spk_gain(uint16_t q15) { (void)q15; }
// No DMR, no gate: ring play is the board's alone (APRS AFSK)
static inline void hrc_audio_pcm_ring(hrc7000_t *modem, bool want)
{
	hrc7000_audio_bits(modem, want ? C7_AUDIO_RING_PLAY : 0, want ? 0 : C7_AUDIO_RING_PLAY);
}
static inline void hrc_audio_pcm_ring_tones(hrc7000_t *modem, bool on)
{
	hrc_audio_pcm_ring(modem, on);
}
#endif

#endif
