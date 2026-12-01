// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 Josh Noble (KN0BLE)
// Morse timing (docs/spec/morse.md), used by the CW ID (the hotspot's SEND_CWID, docs/spec/mmdvm-protocol.md 2.11):
// text to key-down / key-up segments in units of one dot, at a speed in words per minute on the PARIS standard (a word
// is 50 units, so a dot is 1200 / wpm ms). Dot 1 unit, dash 3, the gap inside a character 1, between characters 3,
// between words 7 (ITU-R M.1677-1). Optional Farnsworth spacing stretches only the gaps between characters and words.
// Letters between '<' and '>' are keyed as one prosign (<AR>, <SK>). No hardware here: the radio core turns the key
// into the board's tone (hal_radio_t tx_tone / tx_tone_key).
#ifndef RADIO_MORSE_H
#define RADIO_MORSE_H

#include <stdint.h>
#include <stdbool.h>
#include "config.h"

#define MORSE_WPM_DEFAULT	20
#define MORSE_WPM_MIN		5
#define MORSE_WPM_MAX		40
#define MORSE_TONE_HZ_DEFAULT	800
#define MORSE_TONE_MIN_HZ	300	// the keyer's tone range (settings_t.cw_tone_hz)
#define MORSE_TONE_MAX_HZ	3000
// A CW message's lead-in, the carrier before its first element (settings_t.cw_lead): long enough for a receiver's
// squelch, battery save and subtone decoder to open (morse.md 5.2)
#define MORSE_LEAD_MS_DEFAULT	600
#define MORSE_LEAD_MS_MIN	300
#define MORSE_LEAD_MS_MAX	2000
#define MORSE_LEAD_MS_STEP	100
// A straight key's hang (morse.md 8): the carrier stays up this long after the last release (settings cw_hang)
#define MORSE_HANG_MS_DEFAULT	1000
#define MORSE_HANG_MS_MIN	300
#define MORSE_HANG_MS_MAX	3000
#define MORSE_HANG_MS_STEP	100
// A straight key's and the bug's delay (morse.md 8, settings cw_key_delay): 0, live keying, unless set
#define MORSE_KEY_DELAY_MS_MAX	2000
#define MORSE_KEY_DELAY_MS_STEP	100
#define MORSE_ID_MAX		40	// a CW ID's characters; a longer ID is cut (the SDR bench sends up to 40, MMDVMHost a callsign)
// The characters morse_t holds; longer text is cut. CW messages (CONFIG_CW_SEND) need the message editor's length
#ifndef MORSE_TEXT_MAX
#if CONFIG_CW_SEND
#define MORSE_TEXT_MAX		144
#else
#define MORSE_TEXT_MAX		MORSE_ID_MAX
#endif
#endif
#if MORSE_TEXT_MAX < MORSE_ID_MAX
#error "MORSE_TEXT_MAX must hold a CW ID"
#endif
#if MORSE_TEXT_MAX > 255
#error "MORSE_TEXT_MAX must fit morse_t's uint8_t positions"
#endif

typedef struct {
	char text[MORSE_TEXT_MAX];
	uint8_t len;
	uint8_t pos;		// the character being keyed
	uint8_t code;		// its elements still to send, with the leading marker bit (morse_code); 1 = none left
	bool gap_due;		// the gap after the element just keyed
	uint16_t dot_ms;
	uint16_t char_gap_ms;	// the gap between characters: 3 dots, longer with Farnsworth spacing
	uint16_t word_gap_ms;	// the gap between words: 7 dots, longer with Farnsworth spacing
	bool prosign;		// the character being keyed is inside '<' ... '>'
	bool key;		// key down now
	bool done;
	uint32_t until;		// end of the current segment (ms)
	uint32_t units;		// units keyed so far (key down and up), for the tests
} morse_t;

// The dot length for a speed (clamped to MORSE_WPM_MIN..MAX)
uint16_t morse_dot_ms(uint8_t wpm);
// A character's elements, MSB first after a leading 1 marker: 0 dot, 1 dash (A .- = 0b101). 0 for a character with no
// Morse (skipped), letters in either case
uint8_t morse_code(char c);
// The units a text takes at standard spacing, from the first element to the end of the last (no trailing gap)
uint32_t morse_units(const char *text, uint8_t len);

// The gaps between characters and between words for a character speed wpm and an overall (Farnsworth) speed eff_wpm,
// both clamped to MORSE_WPM_MIN..MAX. eff_wpm 0 or not below wpm: the standard 3 and 7 dots. Otherwise the ARRL
// Farnsworth timing: the spacing that brings a 50 unit word down to eff_wpm, shared 3:7 between the two gaps
void morse_gap_ms(uint8_t wpm, uint8_t eff_wpm, uint16_t *char_ms, uint16_t *word_ms);

// How long text keys at wpm with Farnsworth spacing at eff_wpm (0 = standard), from the first element to the end of
// the last, in ms: what morse_start_farnsworth() and morse_poll() take for it
uint32_t morse_ms(const char *text, uint8_t len, uint8_t wpm, uint8_t eff_wpm);

// Start keying text at now_ms (the first element starts at once)
void morse_start(morse_t *m, const char *text, uint8_t len, uint8_t wpm, uint32_t now_ms);
// The same with Farnsworth spacing: characters at wpm, the text as a whole at eff_wpm (morse_gap_ms)
void morse_start_farnsworth(morse_t *m, const char *text, uint8_t len, uint8_t wpm, uint8_t eff_wpm, uint32_t now_ms);
// Run with the time (every few ms): true while the key is down. m->done once the last element has ended. Segments end
// on the schedule, so a poll a little late doesn't drift it; one more than a dot late stretches the segment it ends and
// the schedule goes on from then, so every element is keyed at its length
bool morse_poll(morse_t *m, uint32_t now_ms);

#endif
