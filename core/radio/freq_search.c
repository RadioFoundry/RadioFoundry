// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The frequency search engine (freq_search.h, docs/spec/radio-features.md 2.3)
#include "config.h"
#if CONFIG_FREQ_SEARCH	// the whole file
#include "radio/freq_search.h"
#include "radio/tones.h"
#include <string.h>

#define WORD_MASK	0x7FFFFFu	// a DCS word's 23 bits

static void enter(freq_search_t *fs, uint8_t state, uint32_t now_ms)
{
	fs->state = state;
	fs->state_ms = now_ms;
}

void freq_search_start(freq_search_t *fs, uint32_t now_ms)
{
	memset(fs, 0, sizeof(*fs));
	enter(fs, FS_COUNT, now_ms);
}

void freq_search_stop(freq_search_t *fs)
{
	fs->state = FS_OFF;
}

static uint32_t round_hz(uint32_t hz)
{
	return (hz + FS_ROUND_HZ / 2u) / FS_ROUND_HZ * FS_ROUND_HZ;
}

fs_act_t freq_search_counted(freq_search_t *fs, uint32_t hz, bool in_band, uint32_t now_ms)
{
	if (fs->state != FS_COUNT) {
		return FS_ACT_NONE;
	}
	fs->counts++;
	uint32_t last = fs->last_hz;
	fs->last_hz = hz;
	// With nothing on air the counter still answers, with whatever it counted: one count proves nothing. Two in a
	// row that agree, in a band the receiver tunes, are worth tuning to; the RSSI there decides
	uint32_t diff = hz > last ? hz - last : last - hz;
	if (last == 0 || diff > FS_AGREE_HZ || !in_band) {
		if (++fs->misses >= FS_BAND_COUNTS) {
			fs->misses = 0;
			fs->last_hz = 0;	// a count through the old band's input doesn't pair with the new one's
			return FS_ACT_BAND;
		}
		return FS_ACT_COUNT;
	}
	fs->misses = 0;
	fs->hz = round_hz(last / 2u + hz / 2u + ((last & 1u) + (hz & 1u)) / 2u);
	enter(fs, FS_CHECK, now_ms);
	return FS_ACT_TUNE;
}

fs_act_t freq_search_checked(freq_search_t *fs, int16_t rssi_dbm, uint32_t now_ms)
{
	if (fs->state != FS_CHECK) {
		return FS_ACT_NONE;
	}
	if (fs->div == 0) {
		if (rssi_dbm < FS_RSSI_MIN) {
			fs->checks++;
			fs->last_hz = 0;	// the next two counts must agree again
			enter(fs, FS_COUNT, now_ms);
			return FS_ACT_COUNT;
		}
		fs->count_hz = fs->best_hz = fs->hz;
		fs->best_rssi = rssi_dbm;
		fs->div = 1;
	} else if (fs->div <= FS_HARM_MAX && rssi_dbm != INT16_MIN && rssi_dbm >= fs->best_rssi + FS_HARM_DB) {
		fs->best_hz = fs->hz;	// a fraction of the count heard far stronger: the count was its harmonic
		fs->best_rssi = rssi_dbm;
	}
	if (fs->div < FS_HARM_MAX + 1u) {
		fs->div++;
		fs->hz = fs->div <= FS_HARM_MAX ? round_hz(fs->count_hz / fs->div) : fs->best_hz;
		fs->state_ms = now_ms;
		return FS_ACT_TUNE;
	}
	fs->div = 0;
	fs->rssi = rssi_dbm;
	fs->n_ctcss = fs->n_dcs = 0;
	enter(fs, FS_TONE, now_ms);
	return FS_ACT_NONE;
}

// The 23-bit word for a 9-bit code: Golay(23,12) parity in bits 22:12, the marker 100 in 11:9, the code in 8:0. The
// same word as drivers/rf/subaudio's subaudio_dcs_word (the host test checks every code against it)
static uint32_t dcs_word(uint16_t code)
{
	uint32_t data = 0x800u | (code & 0x1FFu);
	uint32_t rem = data << 11;
	for (int bit = 22; bit >= 11; bit--) {
		if (rem & (1u << bit)) {
			rem ^= 0xC75u << (bit - 11);
		}
	}
	return (rem << 12) | data;
}

static bool dcs_standard(uint16_t code)
{
	for (unsigned i = 0; i < TONES_DCS_COUNT; i++) {
		if (tones_dcs[i] == code) {
			return true;
		}
	}
	return false;
}

// Lower is better: standard before not, normal before inverted, then by code
static uint32_t dcs_rank(uint16_t code, bool inv)
{
	return (dcs_standard(code) ? 0u : 0x2000u) | (inv ? 0x1000u : 0u) | code;
}

bool freq_search_dcs(uint32_t bits, subtone_t *out)
{
	uint32_t best = UINT32_MAX;
	for (unsigned inv = 0; inv < 2; inv++) {
		uint32_t w = (inv ? ~bits : bits) & WORD_MASK;
		for (unsigned r = 0; r < 23; r++) {
			uint32_t rot = r == 0 ? w : ((w << r) | (w >> (23u - r))) & WORD_MASK;
			if ((rot & 0xE00u) != 0x800u) {
				continue;	// not the marker where a word has it
			}
			uint16_t code = (uint16_t)(rot & 0x1FFu);
			if (dcs_word(code) != rot) {
				continue;
			}
			uint32_t rank = dcs_rank(code, inv != 0);
			if (rank < best) {
				best = rank;
				out->type = inv ? TONE_DCS_INV : TONE_DCS;
				out->value = code;
			}
		}
	}
	return best != UINT32_MAX;
}

subtone_t freq_search_ctcss(uint16_t hz_x10)
{
	subtone_t t = { TONE_CTCSS, hz_x10 };
	uint16_t best = 0, best_d = UINT16_MAX;
	for (unsigned i = 0; i < TONES_CTCSS_COUNT; i++) {
		uint16_t s = tones_ctcss[i];
		uint16_t d = (uint16_t)(s > hz_x10 ? s - hz_x10 : hz_x10 - s);
		if (d < best_d) {
			best_d = d;
			best = s;
		}
	}
	if ((uint32_t)best_d * 200u <= best) {	// within 0.5 %: the readout wanders 0.1-0.3 %, and 150.0 is 0.9 % from 151.4
		t.value = best;
	}
	return t;
}

static void sort_u16(uint16_t *v, uint8_t n)
{
	for (uint8_t i = 1; i < n; i++) {
		for (uint8_t j = i; j > 0 && v[j - 1] > v[j]; j--) {
			uint16_t t = v[j];
			v[j] = v[j - 1];
			v[j - 1] = t;
		}
	}
}

// The DCS code read most often (at least twice), or none
static bool dcs_vote(const freq_search_t *fs, subtone_t *out)
{
	uint8_t best_n = 1;
	bool found = false;
	for (uint8_t i = 0; i < fs->n_dcs; i++) {
		uint8_t n = 0;
		for (uint8_t j = 0; j < fs->n_dcs; j++) {
			n += fs->dcs[j].type == fs->dcs[i].type && fs->dcs[j].value == fs->dcs[i].value;
		}
		if (n > best_n) {
			best_n = n;
			*out = fs->dcs[i];
			found = true;
		}
	}
	return found;
}

// The first standard tone above FS_PROBE_FROM at or after index i, TONES_CTCSS_COUNT when none
static uint8_t probe_next(uint8_t i)
{
	while (i < TONES_CTCSS_COUNT && tones_ctcss[i] <= FS_PROBE_FROM) {
		i++;
	}
	return i;
}

// Done reading. A DCS code decoded the same way twice or more wins: a word that passes the Golay check by chance is
// rare, while a DCS signal can make the CTCSS readout lock on something. Else CTCSS from three readings in range. Else
// the high tones one at a time (PROBE)
static void decide(freq_search_t *fs, uint32_t now_ms)
{
	subtone_t t;
	fs->tone = (subtone_t){ TONE_NONE, 0 };
	if (fs->n_dcs >= 2 && dcs_vote(fs, &t)) {
		fs->tone = t;
	} else if (fs->n_ctcss >= 3) {
		sort_u16(fs->ctcss, fs->n_ctcss);
		fs->tone = freq_search_ctcss(fs->ctcss[fs->n_ctcss / 2u]);
	} else if ((fs->probe = probe_next(0)) < TONES_CTCSS_COUNT) {
		fs->gap = false;
		enter(fs, FS_PROBE, now_ms);
		return;
	}
	enter(fs, FS_FOUND, now_ms);
}

subtone_t freq_search_probe_tone(const freq_search_t *fs)
{
	return (subtone_t){ TONE_CTCSS, fs->probe < TONES_CTCSS_COUNT ? tones_ctcss[fs->probe] : 0 };
}

fs_act_t freq_search_probed(freq_search_t *fs, bool tone_ok, bool carrier, uint32_t now_ms)
{
	if (fs->state != FS_PROBE) {
		return FS_ACT_NONE;
	}
	if (!carrier) {
		// The other radio let go: try this tone again if it is back soon, else there is no tone to find. Without the
		// limit the search waited on "Tone searching" for as long as the other radio stayed off (#1418)
		if (!fs->gap) {
			fs->gap = true;
			fs->gap_ms = now_ms;
		} else if (now_ms - fs->gap_ms >= FS_PROBE_GAP_MS) {
			fs->tone = (subtone_t){ TONE_NONE, 0 };
			enter(fs, FS_FOUND, now_ms);
			return FS_ACT_NONE;
		}
		fs->state_ms = now_ms;
		return FS_ACT_NONE;
	}
	fs->gap = false;
	uint32_t at = now_ms - fs->state_ms;
	if (tone_ok && at >= FS_PROBE_SETTLE_MS) {
		fs->tone = freq_search_probe_tone(fs);
		enter(fs, FS_FOUND, now_ms);
		return FS_ACT_NONE;
	}
	if (at < FS_PROBE_MS) {
		return FS_ACT_NONE;
	}
	fs->probe = probe_next((uint8_t)(fs->probe + 1u));
	if (fs->probe >= TONES_CTCSS_COUNT) {
		enter(fs, FS_FOUND, now_ms);	// fs->tone is none
		return FS_ACT_NONE;
	}
	fs->state_ms = now_ms;
	return FS_ACT_TONE;
}

bool freq_search_tone(freq_search_t *fs, const fs_tone_read_t *r, uint32_t now_ms)
{
	if (fs->state == FS_FOUND) {
		return true;
	}
	if (fs->state != FS_TONE) {
		return false;
	}
	if (r->ctcss_x10 >= FS_CTCSS_MIN && r->ctcss_x10 <= FS_CTCSS_MAX && fs->n_ctcss < FS_TONE_READS) {
		fs->ctcss[fs->n_ctcss++] = r->ctcss_x10;
	}
	subtone_t t;
	if (r->dcs && fs->n_dcs < FS_TONE_READS && freq_search_dcs(r->dcs_bits, &t)) {
		fs->dcs[fs->n_dcs++] = t;
	}
	bool full = fs->n_ctcss >= FS_TONE_READS || fs->n_dcs >= FS_TONE_READS;
	if (full || now_ms - fs->state_ms >= FS_TONE_MS) {
		decide(fs, now_ms);
		return fs->state == FS_FOUND;	// PROBE: not yet
	}
	return false;
}

#endif	// CONFIG_FREQ_SEARCH
