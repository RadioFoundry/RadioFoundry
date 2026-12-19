// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Signaling tones (docs/spec/radio-features.md 4.3): short tone chains played at the start of a transmission, at
// its end and when a reception ends, on the speaker, on air, or both, separately for DMR and FM; and a melody on the
// speaker when the radio has started (4.3.1). Up to SIG_STEPS {Hz, ms} steps each (the power-on melody
// SIG_POWER_STEPS), the shape of the Frequency / Period rows of a CPS alert tone page.
//
// This file is pure data and a sample generator: no RTOS, no board. The radio core (radio_sm.c) picks what to play
// and where; beep.c plays the speaker copy; the DMR voice encoder and the FM tone hook carry the on air copy.
#ifndef RADIO_SIGTONE_H
#define RADIO_SIGTONE_H

#include <stdint.h>
#include <stdbool.h>
#include "radio/beep.h"

#define SIG_STEPS	10u	// ten: an eight tone ZVEI or a CPS call tone's five and some to spare
#define SIG_AIR_GUARD_MS 60u	// silence the DMR on air copy carries before a start tone: a link that drops the first
				// frames of a transmission (a hotspot) loses this instead of the tone
#define SIG_AIR_END_GUARD_MS 100u	// the same after an end tone (longer than SIG_AIR_GUARD_MS: a receiver that is slow to
				// close its audio cut the tone's last part now and then at 60)
#define SIG_AIR_STEPS	(SIG_STEPS + 1u)	// a chain and its guard
#define SIG_MAX_MS	900u	// a sequence's total length is cut to this: it holds the transmission or the speaker (on air
				// the call stack's tail hold is three superframes, about 1.08 s)
#define SIG_POWER_ON_DELAY_MS 500u	// the power-on tone plays this long after the radio core starts: the volume has
				// been read and the first channel tuned by then
// The power-on melody is longer: it never goes on air, so the transmission's tail hold doesn't bound it. 32 steps are
// a tune of 16 notes with a gap after each
#define SIG_POWER_STEPS	32u
#define SIG_POWER_MAX_MS 10000u

typedef enum {
	SIG_EV_BEGIN,		// the transmission starts (talk permit)
	SIG_EV_END,		// the transmission ends (roger)
	SIG_EV_IDLE,		// the reception ends, the channel is free
	SIG_EV_POWER_ON,	// the radio has started: the speaker only, one output for every mode (its DMR output)
	SIG_EV_COUNT
} sig_event_t;

typedef enum {
	SIG_OUT_DEFAULT,	// what the radio did before this setting existed
	SIG_OUT_OFF,
	SIG_OUT_LOCAL,		// the speaker only
	SIG_OUT_AIR,		// transmitted only
	SIG_OUT_BOTH,
	SIG_OUT_COUNT
} sig_out_t;

// The power-on tone's setting: its one output (sig_dmr[SIG_EV_POWER_ON], settings_t.sig_power, its record's first
// byte) says what plays, all on the speaker. NONE is what a radio from before the setting reads; OFF (a CPS's Off) is no
// tone too. STANDARD is the standard sound whatever the chain holds, CUSTOM the chain (the standard sound while it has
// no step), so switching between them keeps the melody
#define SIG_POWER_NONE		0u	// SIG_OUT_DEFAULT
#define SIG_POWER_OFF		1u	// SIG_OUT_OFF
#define SIG_POWER_STANDARD	2u
#define SIG_POWER_CUSTOM	3u

// A chain is up to SIG_STEPS steps, each a frequency (Hz, 0 = a pause) and a length in units of SIG_MS_UNIT. A step of
// length 0 ends the chain; a chain with no step is the event's standard sound
#define SIG_MS_UNIT	10u
#define SIG_HZ_MAX	3400u	// inside the voice band the AMBE encoder carries
#define SIG_HZ_UNIT	10u	// frequencies are multiples of this (the settings store a step in 16 bits)
#define SIG_STEP_MAX_MS	900u	// one step's length (its stored byte, in SIG_MS_UNIT)

// Whether the event has an on air copy: a transmission's start and end only (nothing is being sent when a reception
// ends or the radio starts)
static inline bool sig_ev_air(sig_event_t ev)
{
	return ev == SIG_EV_BEGIN || ev == SIG_EV_END;
}

// The event's chain: how many steps, and the most it plays in all
static inline unsigned sig_steps(sig_event_t ev)
{
	return ev == SIG_EV_POWER_ON ? SIG_POWER_STEPS : SIG_STEPS;
}

static inline uint32_t sig_max_ms(sig_event_t ev)
{
	return ev == SIG_EV_POWER_ON ? SIG_POWER_MAX_MS : SIG_MAX_MS;
}

// Whether out sounds on the speaker / goes on air
static inline bool sig_out_local(uint8_t out)
{
	return out == SIG_OUT_LOCAL || out == SIG_OUT_BOTH;
}

static inline bool sig_out_air(uint8_t out, sig_event_t ev)
{
	return sig_ev_air(ev) && (out == SIG_OUT_AIR || out == SIG_OUT_BOTH);
}

// The chain, the outputs' checks and the records below are in sigtone.c, which builds with CONFIG_SIG_TONES only (the
// sample generator is the beep engine's, beep.h). Out of line, not inline here: the 32 step melody made them big enough
// that a copy in each caller cost the fullest builds their room in flash

// Whether out is one the event's setting takes: the outputs the menu offers (a reception's end has no air copy), the
// power-on tone's SIG_POWER_* values
bool sig_out_ok(uint8_t out, sig_event_t ev);

// A valid out for the event, else DEFAULT (for power-on NONE, no tone: the radio had none before the setting existed).
// The power-on tone's OFF reads as NONE, the one "no tone" the menu shows
uint8_t sig_out_clean(uint8_t out, sig_event_t ev);

// A chain (as stored: hz[], ms10[] in SIG_MS_UNIT, sig_steps(ev) of each) into out[] (room for sig_steps(ev)); the
// count. An empty chain gives the event's standard sound, so there is always at least one step. A frequency over
// SIG_HZ_MAX is cut to it; the total length is within sig_max_ms(ev)
uint8_t sig_chain(const uint16_t *hz, const uint8_t *ms10, sig_event_t ev, beep_seg_t *out);

// The settings area's record of one event (docs/spec/codeplug-settings.md 3): the outputs and the chain, the fields in
// this order. A record shorter than its length (sig_rec_len) reads with the missing fields zero (Default, no step); a
// longer one (a later version) is read from the front
// The first SIG_REC_BASE steps are laid out as the first version's five (a record written then reads unchanged), the
// next to SIG_STEPS follow: hz[SIG_REC_BASE..] and ms10[SIG_REC_BASE..]. The power-on record goes on with its steps
// SIG_STEPS to SIG_POWER_STEPS - 1 the same way, their frequencies then their lengths
#define SIG_REC_BASE	5u
#define SIG_REC_LEN	(2u + 3u * SIG_STEPS)
#define SIG_REC_MAX	(2u + 3u * SIG_POWER_STEPS)	// the power-on record
static inline unsigned sig_rec_len(sig_event_t ev)
{
	return 2u + 3u * sig_steps(ev);
}
typedef struct {
	uint8_t dmr, fm;			// sig_out_t (power-on: SIG_POWER_*, the two the same)
	uint16_t hz[SIG_POWER_STEPS];		// sig_steps(ev) used, the rest 0
	uint8_t ms10[SIG_POWER_STEPS];		// in SIG_MS_UNIT
} sig_rec_t;
// A value as read (len bytes, v holds at most SIG_REC_MAX of them) as the event's record: false when the setting
// can't take it (an output the event doesn't have, a frequency off the SIG_HZ_UNIT grid or over the limit, a step over
// SIG_STEP_MAX_MS), which reads as an absent key. Nothing is clamped. The power-on tone's record reads its DMR output
// into both (its FM byte is not read)
bool sig_rec_decode(const uint8_t *v, int len, sig_event_t ev, sig_rec_t *r);
// The record as stored, sig_rec_len(ev) bytes into out (room for SIG_REC_MAX); the length
unsigned sig_rec_encode(const sig_rec_t *r, sig_event_t ev, uint8_t *out);
// Whether two records hold the same (the event's steps only: the struct has padding)
bool sig_rec_same(const sig_rec_t *a, const sig_rec_t *b, sig_event_t ev);


#endif
