// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Fox hunt (CONFIG_FOX_HUNT; docs/spec/radio-features.md, "Fox hunt"): the receiver as a direction finder's meter. Pure:
// the strength's smoothing, peak, zero and 30 s history, the meter's span that follows the signal, the sound that
// follows it (tick period, pitch), the attenuator's steps and the fox's harmonics a radio can receive. The radio core
// (radio_sm.c) feeds it each poll's reading and does the tuning, the audio and the attenuator
#ifndef RFOUNDRY_RADIO_HUNT_H
#define RFOUNDRY_RADIO_HUNT_H
#include <stdbool.h>
#include <stdint.h>

#define HUNT_HIST_N		120u	// history samples kept: 30 s at HUNT_HIST_MS
#define HUNT_HIST_MS		250u
#define HUNT_SPAN_DB		30	// the meter's window: lo .. lo + HUNT_SPAN_DB
#define HUNT_SPAN_EDGE_DB	3	// within this of an end the window moves ...
#define HUNT_SPAN_MARGIN_DB	6	// ... to put the signal this far inside it
#define HUNT_ZERO_SPAN_DB	15	// zeroed: the strength runs from ref - this to ref + this
#define HUNT_HARM_MAX		5u	// the highest harmonic offered
#define HUNT_GAIN_STEP_DB	10u	// a chip attenuator's steps: 10 dB each ...
#define HUNT_GAIN_STEPS		7u	// ... 0 to 60 dB
#define HUNT_OFFSET_STEPS	5u	// off-frequency: none and four offsets (hunt_offset_hz)
#define HUNT_TICK_MS		25u	// one tick's tone
#define HUNT_TICK_HZ		1000u	// its pitch in the ticks-only mode
#define HUNT_PITCH_LO_HZ	400u	// pitch at strength 0 ...
#define HUNT_PITCH_HI_HZ	2000u	// ... and 100
#define HUNT_TONE_MS		120u	// the pitch-only mode: a tone this long ...
#define HUNT_TONE_PERIOD_MS	160u	// ... every this

typedef enum { HUNT_AUDIO_OFF, HUNT_AUDIO_TICKS, HUNT_AUDIO_PITCH, HUNT_AUDIO_BOTH, HUNT_AUDIO_COUNT } hunt_audio_t;
typedef enum { HUNT_ATT_NONE, HUNT_ATT_GAIN, HUNT_ATT_OFFSET } hunt_att_t;	// the attenuator's kind on this radio

typedef struct {
	int32_t avg_q4;		// the smoothed strength, dBm x 16
	bool have;		// a reading came in since the reset
	int16_t level;		// the smoothed strength, dBm
	int16_t peak;		// the strongest level since the reset or hunt_peak_reset
	int16_t ref;		// the zero, with zeroed
	bool zeroed;
	int16_t lo;		// the meter's window starts here
	int8_t hist[HUNT_HIST_N];	// a ring of levels (dBm, clamped to -128), one each HUNT_HIST_MS
	uint8_t hist_pos, hist_n;
	uint32_t hist_ms;	// when the last history sample was taken
	uint32_t sound_ms;	// when the last tick or tone started
} hunt_t;

void hunt_reset(hunt_t *h);
// One poll's reading: dBm with the attenuator's cut added back
void hunt_sample(hunt_t *h, int16_t dbm, uint32_t now_ms);
void hunt_peak_reset(hunt_t *h);
// Zero at the level now (on) or not (off)
void hunt_zero(hunt_t *h, bool on);
// 0..100: where the level sits in the meter's window, or around the zero when zeroed
uint8_t hunt_strength(const hunt_t *h);
// The history, oldest first, into out (up to n); the count
uint8_t hunt_history(const hunt_t *h, int8_t *out, uint8_t n);

// The sound for strength s: the period between ticks (1000 ms weak to 60 ms strong) and the pitch
uint32_t hunt_tick_period_ms(uint8_t s);
uint16_t hunt_pitch_hz(uint8_t s);
// Whether a tone starts now in mode (hunt_audio_t) at strength s: its pitch and length. Off: never
bool hunt_sound_due(hunt_t *h, uint8_t mode, uint8_t s, uint32_t now_ms, uint16_t *hz, uint16_t *ms);

// The attenuator's steps: the dB a chip step asks for, and an off-frequency step's offset (doubled on a wide channel)
static inline uint8_t hunt_gain_db(uint8_t step) { return (uint8_t)(step * HUNT_GAIN_STEP_DB); }
uint32_t hunt_offset_hz(uint8_t step, bool wide);

// The harmonics the radio can receive now, 1 (the fox's own frequency) first, then 2..HUNT_HARM_MAX where
// rx_ok(n x rx_hz) (board_in_band, so the receive-only extension counts only while it is on); the count
uint8_t hunt_harmonics(uint32_t rx_hz, bool (*rx_ok)(uint32_t hz), uint8_t out[HUNT_HARM_MAX]);
// Where the receiver listens: harmonic n of rx_hz, the offset scaled with it (the harmonic is n times as wide). 0: past
// 32 bits
uint32_t hunt_rx_hz(uint32_t rx_hz, uint8_t n, uint32_t offset_hz);
#endif
