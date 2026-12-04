// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The frequency search engine (docs/spec/radio-features.md 2.3): finds a strong nearby carrier with the board's
// frequency counter, checks it, and reads its CTCSS tone or DCS code. No hardware here: the radio core (radio_sm.c)
// runs the counter, tunes and reads, and tells the engine what it got.
//
// States: COUNT (counting until two counts agree) -> CHECK (tuned there: is the RSSI up?) -> TONE (reading the tone
// for up to FS_TONE_MS) -> FOUND. A check that fails goes back to COUNT. When the readouts find no tone, PROBE tries
// the CTCSS tones above FS_PROBE_FROM one at a time with the receiver's tone squelch (the readout misses them on some
// chips) before FOUND.
#ifndef RADIO_FREQ_SEARCH_H
#define RADIO_FREQ_SEARCH_H

#include <stdint.h>
#include <stdbool.h>
#include "hal_radio.h"
#include "hal_freq_search.h"

typedef enum { FS_OFF, FS_COUNT, FS_CHECK, FS_TONE, FS_FOUND, FS_PROBE } fs_state_t;
typedef enum { FS_ACT_NONE, FS_ACT_COUNT, FS_ACT_TUNE, FS_ACT_TONE, FS_ACT_BAND } fs_act_t;

#define FS_AGREE_HZ	1000u	// two counts this close are the same carrier
// The counter counts through the input of the band the receiver is tuned to: a radio in another band gives counts that
// never agree (446.1 MHz from a receiver on 151.82 on the first board). After this many counts with no two agreeing,
// the receiver moves to the next band and counts again (about 1.5 s)
#define FS_BAND_COUNTS	6u
#define FS_SETTLE_MS	150u	// after the tune, before the RSSI and tone are read
#define FS_RSSI_MIN	(-80)	// dBm at the counted frequency: below this the count was not a carrier
// A harmonic: through the other band's input the counter can count a nearby radio's 2nd or 3rd harmonic (151.82 MHz
// counted as 303.64 and 455.46 on a UHF input). Half and a third of the count are tried too, and one heard this much
// stronger than the count is the carrier (on the bench: +19 dBm at the carrier, -45 dBm at its 3rd harmonic)
#define FS_HARM_DB	10
#define FS_HARM_MAX	3u	// the highest harmonic tried
#define FS_TONE_MS	2000u	// how long the tone is read
#define FS_TONE_READS	16	// readings kept
#define FS_ROUND_HZ	100u	// the frequency shown
#define FS_CTCSS_MIN	600u	// CTCSS readings Hz x 10 outside this range are no tone (as tones_valid)
#define FS_CTCSS_MAX	2600u
#define FS_PROBE_FROM	1835u	// PROBE tries the standard CTCSS tones above this one (Hz x 10)
#define FS_PROBE_MS	700u	// ... each this long (a radio's tone squelch locked 0.37-0.52 s after the tone was set)
#define FS_PROBE_SETTLE_MS	200u	// ... its answer counted from this long after the tone is set
#define FS_PROBE_GAP_MS	1000u	// PROBE: the carrier gone this long ends it with no tone (the other radio let go)
#define FS_CUT_DB	20	// the gain cut (attenuate) lowers the RSSI about this much while the tone is read and probed

typedef struct {
	uint8_t state;		// fs_state_t
	uint32_t state_ms;	// when the state began
	uint32_t last_hz;	// the count before this one (0 none)
	uint32_t hz;		// the candidate, then the result (rounded to FS_ROUND_HZ)
	int16_t rssi;		// dBm at the result
	subtone_t tone;		// the result's tone (TONE_NONE: none found)
	uint16_t counts;	// counts taken in this search
	uint16_t checks;	// candidates tuned to and refused
	uint8_t misses;		// counts since the last agreeing pair or band change (FS_BAND_COUNTS)
	uint16_t ctcss[FS_TONE_READS];	// CTCSS readings, Hz x 10
	uint8_t n_ctcss;
	subtone_t dcs[FS_TONE_READS];	// decoded DCS readings
	uint8_t n_dcs;
	uint8_t probe;		// PROBE: the tones_ctcss index being tried
	uint32_t gap_ms;	// PROBE: when the carrier went ...
	bool gap;		// ... while it is away
	uint8_t div;		// CHECK: 0 the count, 2..FS_HARM_MAX fs->hz is count / div, FS_HARM_MAX + 1 back on the best
	uint32_t count_hz;	// CHECK: the count
	uint32_t best_hz;	// ... the strongest of the count and its fractions so far
	int16_t best_rssi;
} freq_search_t;

void freq_search_start(freq_search_t *fs, uint32_t now_ms);
void freq_search_stop(freq_search_t *fs);

// A count finished: hz in Hz (corrected for the board's reference trim), in_band whether the receiver can tune it.
// TUNE: tune to fs->hz and call freq_search_checked after FS_SETTLE_MS; COUNT: count again; BAND: tune the receiver to
// its next band, then count again
fs_act_t freq_search_counted(freq_search_t *fs, uint32_t hz, bool in_band, uint32_t now_ms);

// The RSSI at fs->hz once settled (INT16_MIN: fs->hz is not in a band the receiver tunes). COUNT: not a carrier,
// count again; TUNE: tune to fs->hz (half or a third of the count, then the strongest) and call again after
// FS_SETTLE_MS; NONE: read the tone (freq_search_tone)
fs_act_t freq_search_checked(freq_search_t *fs, int16_t rssi_dbm, uint32_t now_ms);

// A reading of the tone readouts while in FS_TONE. A CTCSS frequency outside FS_CTCSS_MIN..FS_CTCSS_MAX is no tone
// (a DCS signal can lock the CTCSS readout on one); DCS bits count when they decode (freq_search_dcs). True once FOUND
bool freq_search_tone(freq_search_t *fs, const fs_tone_read_t *r, uint32_t now_ms);	// FS_PROBE after it: not FOUND yet

// PROBE: the tone the receiver's tone squelch is to be set to now
subtone_t freq_search_probe_tone(const freq_search_t *fs);

// A poll while in PROBE, with whether the tone squelch hears the tone set (the radio core's debounced tone_ok) and
// whether the carrier is there (no carrier: this tone's time starts again, so a short gap in the key-up doesn't skip
// it; gone FS_PROBE_GAP_MS: FOUND with no tone). TONE: set the next tone (freq_search_probe_tone); NONE: wait, or
// FOUND (the tone, or none after the last)
fs_act_t freq_search_probed(freq_search_t *fs, bool tone_ok, bool carrier, uint32_t now_ms);

// The DCS code in received bits: each of the 23 rotations of the low 23 bits, and of their complement (inverted), is
// tried against the Golay words. Of the codes that match (a word has several), a standard one (tones_dcs) wins over
// one that isn't, normal polarity over inverted, then the lowest code. False when none matches
bool freq_search_dcs(uint32_t bits, subtone_t *out);

// A CTCSS reading (Hz x 10) as a tone: the nearest standard tone within 0.5 %, else the value itself
subtone_t freq_search_ctcss(uint16_t hz_x10);

#endif
