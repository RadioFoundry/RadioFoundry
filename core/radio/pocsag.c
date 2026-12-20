// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// ITU-R M.584-2, Annex 1. Reject damaged words without guessing a correction.
#include "config.h"
#if CONFIG_POCSAG
#include "radio/pocsag.h"
#include <string.h>

#define SYNC_WORD 0x7cd215d8u
#define IDLE_WORD 0x7a89c197u

static bool valid(uint32_t word)
{
	uint32_t r = word >> 1;
	for (int i = 20; i >= 0; --i)
		if (r & (1024u << i))
			r ^= 0x769u << i;
	for (unsigned n = 16; n; n >>= 1)
		word ^= word >> n;
	return r == 0 && !(word & 1);
}

static void payload(pocsag_t *p, uint32_t word)
{
	for (int i = 30; i >= 11 && !p->ended; --i) {
		p->partial |= ((word >> i) & 1u) << p->used;
		if (++p->used != 7)
			continue;
		unsigned c = p->partial;
		p->partial = p->used = 0;
		if (!c || c == 4) {
			p->ended = true;
		} else if (p->length == sizeof p->text - 1) {
			p->collecting = false;
			return;
		} else {
			p->text[p->length++] = c >= 32 && c < 127 ? (char)c : ' ';
		}
	}
}

static unsigned month_days(unsigned y, unsigned m)
{
	static const uint8_t days[] = { 31,28,31,30,31,30,31,31,30,31,30,31 };
	return days[m - 1] + (m == 2 && y % 4 == 0);
}

// DDMMYY and HHMMSS, matching position_utc_fields. The fallback lives for ten minutes.
bool pager_beacon_utc(uint32_t *date, uint32_t *time, bool quebec, unsigned elapsed)
{
	unsigned d = *date / 10000, m = *date / 100 % 100, y = *date % 100;
	unsigned h = *time / 10000, min = *time / 100 % 100, sec = *time % 100;
	if (y < 7 || !m || m > 12 || !d || d > month_days(y, m) ||
	    h > 23 || min > 59 || sec > 59 || elapsed >= 600)
		return false;
	if (quebec) {
		// Toronto since 2007. March 1, 2000 was Wednesday. Reject both the gap and the fold.
		unsigned march = (3 + y + y / 4) % 7;
		unsigned start = 8 + (7 - march) % 7;
		unsigned end = 1 + (7 - march) % 7; // November 1 is exactly 35 weeks later
		if ((m == 3 && d == start && h == 2) || (m == 11 && d == end && h == 1))
			return false;
		bool summer = (m > 3 || (m == 3 && (d > start || (d == start && h >= 3)))) &&
			      (m < 11 || (m == 11 && (d < end || (d == end && h < 1))));
		h += summer ? 4 : 5;
	}
	sec += elapsed;
	min += sec / 60;
	h += min / 60;
	if (h >= 24 && ++d > month_days(y, m)) {
		d = 1;
		if (++m > 12) {
			m = 1;
			if (++y > 99)
				return false;
		}
	}
	*date = d * 10000 + m * 100 + y;
	*time = h % 24 * 10000 + min % 60 * 100 + sec % 60;
	return true;
}

static unsigned pair(const char *s)
{
	return (s[0] - '0') * 10 + s[1] - '0';
}

// DAPNET text beacons, function 3 only. Never interpret a personal message as a clock.
static bool beacon_text(pocsag_t *p)
{
	const char *s = p->text;
	bool swiss = p->address == 200;
	if (swiss) {
		if (p->length != 32 || memcmp(s, "XTIME=", 6) || memcmp(s, s + 16, 16))
			return false;
		s += 6;
	} else {
		if (p->length != 26 || memcmp(s, "YYYYMMDDHHMMSS", 14))
			return false;
		s += 14;
	}
	for (unsigned i = 0; i < (swiss ? 10u : 12u); i++)
		if (s[i] < '0' || s[i] > '9')
			return false;
	uint32_t date = swiss ? pair(s + 4) * 10000 + pair(s + 6) * 100 + pair(s + 8) :
				pair(s + 4) * 10000 + pair(s + 2) * 100 + pair(s);
	uint32_t time = swiss ? pair(s) * 10000 + pair(s + 2) * 100 :
				pair(s + 6) * 10000 + pair(s + 8) * 100 + pair(s + 10);
	if (!pager_beacon_utc(&date, &time, false, 0))
		return false;
	p->beacon_date = date;
	p->beacon_time = time;
	return true;
}

static bool bit_in(pocsag_t *p, bool bit, uint32_t ms, pager_view_t *v)
{
	p->shift = (p->shift << 1) | bit;
	if (!p->locked) {
		if (p->shift == SYNC_WORD || p->shift == ~SYNC_WORD) {
			p->inverted = p->shift != SYNC_WORD;
			p->locked = true;
			v->syncs++;
			p->measured = false;
			p->slot = p->bits = 0;
		}
		return false;
	}
	if (++p->bits != 32)
		return false;
	p->bits = 0;
	uint32_t word = p->inverted ? ~p->shift : p->shift;
	if (p->slot == 16) {
		p->measured = false;
		p->slot = 0;
		if (word == SYNC_WORD)
			v->syncs++;
		else
			p->locked = p->collecting = false;
		return false;
	}
	unsigned frame = p->slot++ / 2;
	if (!valid(word)) {
		p->collecting = false;
		return false;
	}
	// Require an exact sync and a checked codeword, even for idle or unrelated traffic.
	if (!p->measured)
		p->traffic = p->measured = true;
	if (word >> 31) {
		if (p->collecting)
			payload(p, word);
		return false;
	}
	// Only a clean terminating address or idle commits a text message.
	bool fresh = false;
	if (p->collecting && p->length) {
		p->text[p->length] = 0;
		bool clock = p->beacon && beacon_text(p);
		// Separate event, never a personal page, callback or duplicate-filter input.
		if (!clock && !p->addressed && v->monitor) {
			p->observed = true;
			p->observed_ric = p->address;
		}
		if (!clock && p->addressed && (!v->pages || v->ric != p->address ||
		    ms - p->last_ms >= 30000u || strcmp(v->text, p->text))) {
			memcpy(v->text, p->text, p->length + 1u);
			v->ric = p->address;
			v->pages++;
			const char *start = p->text;
			while (*start == ' ')
				++start;
			size_t n = strlen(start);
			while (n && start[n - 1] == ' ')
				--n;
			v->callback = n && n < sizeof p->config.code && p->config.code[n] == 0 &&
			              !memcmp(start, p->config.code, n);
			p->last_ms = ms;
			fresh = true;
		}
	}
	p->address = ((word >> 13) << 3) | frame;
	p->collecting = false;
	for (unsigned i = 0; i < PAGER_RICS; ++i)
		if (word != IDLE_WORD && p->address && p->address == p->config.ric[i])
			p->collecting = true;
	p->addressed = p->collecting;
	p->beacon = (p->address == 200 || p->address == 216) && ((word >> 11) & 3u) == 3;
	p->collecting |= p->beacon || (v->monitor && word != IDLE_WORD);
	p->ended = false;
	p->length = p->partial = p->used = 0;
	return fresh;
}

bool pocsag_sample(pocsag_t *p, int16_t sample, uint32_t ms, pager_view_t *v)
{
	// 20 phase units per bit, 3 per sample. Recenter at each sign transition.
	bool level = sample > 0;
	if (level != p->level) {
		p->level = level;
		p->phase = 0;
	}
	p->phase += 3;
	if (p->phase >= 20)
		p->phase -= 20;
	return p->phase >= 10 && p->phase < 13 && bit_in(p, level, ms, v);
}
#endif
