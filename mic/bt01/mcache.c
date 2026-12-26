// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: each radio's menus kept in flash, so a screen opened before shows at once and the
// radio's rows then bring it up to date. 254 KB of bank 2 between the update staging area and the settings
// (0x080C0000-0x080FF7FF, 127 sectors): records one after another, each a head, the screen's text and its rows; the
// last for a screen counts. When it is full, or Settings > Mic > Menu cache clears it, the sectors are erased one a
// main loop pass, left running (mc_poll: the program runs from bank 1, so keys and the screen go on meanwhile) and screens are kept
// again as they are opened. A record is written only when what a screen says changed (a radio's new firmware, a
// contact added, more of a list come), not for a value such as a call's age
#include <string.h>
#include "mcache.h"
#include "settings.h"

#define MC_BASE		0x080C0000u
#define MC_END		0x080FF800u
#define MC_SECTOR	2048u
#define MC_MAGIC	0x4D43u		// "CM": records of this layout (Alpha 51-52's "MC" ones are erased once)
_Static_assert(sizeof(mc_rec_t) % 4u == 0u, "a record's head is whole words");
_Static_assert(sizeof(mc_row_t) % 4u == 0u, "a row is whole words");

static uint32_t whose, build;		// the radio the screens are looked up for (0: none known)
static uint32_t clear_at;		// the next sector a clear erases (0: no clear going on)
static uint32_t end;			// where the next record goes

static const mc_rec_t *at(uint32_t a)
{
	return (const mc_rec_t *)a;
}

static uint32_t rec_len(uint16_t tlen, uint8_t n)
{
	return sizeof(mc_rec_t) + ((tlen + 3u) & ~3u) + (uint32_t)n * sizeof(mc_row_t);
}

static bool valid(uint32_t a)
{
	if (a + sizeof(mc_rec_t) > MC_END || at(a)->magic != MC_MAGIC) {
		return false;
	}
	const mc_rec_t *r = at(a);
	return r->tlen <= MC_TEXT && r->n <= MC_ROWS && r->len == rec_len(r->tlen, r->n) && a + r->len <= MC_END;
}

void mc_init(void)
{
	uint32_t a = MC_BASE;
	for (; valid(a); a += at(a)->len) {
		if (at(a)->scr == 0xFFu) {
			whose = at(a)->whose;	// the radio the newest main menu record is for: the one likely to connect again
			build = at(a)->build;
		}
	}
	end = a;
	if (a < MC_END && at(a)->magic != 0xFFFFu) {
		mc_clear();		// something else there (an older layout): the store starts again
	}
}

void mc_poll(void)
{
	if (clear_at == 0u || flash2_erase_busy()) {
		return;		// nothing to clear, or the last sector's erase still going (bank 2 not read meanwhile)
	}
	// a sector not erased already (most of a store is never used)
	while (clear_at < MC_END) {
		bool blank = true;
		for (uint32_t w = clear_at; blank && w < clear_at + MC_SECTOR; w += 4u) {
			blank = *(const uint32_t *)w == 0xFFFFFFFFu;
		}
		if (!blank) {
			break;
		}
		clear_at += MC_SECTOR;
	}
	if (clear_at < MC_END) {
		flash2_erase_start(clear_at);
		clear_at += MC_SECTOR;
		return;		// done once a later pass finds it finished
	}
	clear_at = 0;
	end = MC_BASE;
}

void mc_clear(void)
{
	clear_at = MC_BASE;
}

bool mc_clearing(void)
{
	return clear_at != 0u;
}

uint32_t mc_used(void)
{
	return clear_at != 0u ? 0u : end - MC_BASE;
}

uint32_t mc_size(void)
{
	return MC_END - MC_BASE;
}

void mc_radio(uint32_t w, uint32_t b)
{
	whose = w;
	build = b;
}

bool mc_same(uint32_t w, uint32_t b)
{
	return whose == w && build == b;
}

const mc_rec_t *mc_get(uint8_t scr, uint16_t arg)
{
	const mc_rec_t *found = NULL;
	if (whose == 0u || clear_at != 0u) {
		return NULL;
	}
	for (uint32_t a = MC_BASE; a < end; a += at(a)->len) {
		const mc_rec_t *r = at(a);
		if (r->whose == whose && r->build == build && r->scr == scr && r->arg == arg) {
			found = r;
		}
	}
	return found;
}

const char *mc_text(const mc_rec_t *r)
{
	return (const char *)(r + 1);
}

const mc_row_t *mc_row(const mc_rec_t *r, unsigned i)
{
	return (const mc_row_t *)((const char *)(r + 1) + ((r->tlen + 3u) & ~3u)) + i;
}

static uint32_t fnv(uint32_t s, const char *t, unsigned n)
{
	for (unsigned k = 0; k < n && t[k] != '\0'; k++) {
		s = (s ^ (uint8_t)t[k]) * 16777619u;
	}
	return s;
}

uint32_t mc_sum(const mc_rec_t *r, const char *text, void (*row)(unsigned i, mc_row_t *o))
{
	uint32_t s = fnv(2166136261u, r->title, sizeof r->title);
	s = (s ^ r->flags ^ (uint32_t)r->count << 8 ^ (uint32_t)r->n << 24) * 16777619u;
	s ^= r->tlen;
	for (unsigned k = 0; k < r->tlen; k++) {
		s = (s ^ (uint8_t)text[k]) * 16777619u;	// the text's parts hold zeros between label and value
	}
	for (unsigned i = 0; i < r->n; i++) {
		mc_row_t o;
		row(i, &o);
		s = fnv(s, o.label, MC_LABEL);
		s = (s ^ o.flags ^ 0x100u ^ (uint32_t)o.go_kind << 9 ^ (uint32_t)o.go_scr << 12) * 16777619u;
		s = (s ^ o.go_arg) * 16777619u;
	}
	return s;
}

void mc_put(mc_rec_t *r, const char *text, void (*row)(unsigned i, mc_row_t *o))
{
	if (whose == 0u || clear_at != 0u || r->tlen > MC_TEXT || r->n > MC_ROWS) {
		return;
	}
	r->magic = MC_MAGIC;
	r->len = (uint16_t)rec_len(r->tlen, r->n);
	r->whose = whose;
	r->build = build;
	r->sum = mc_sum(r, text, row);
	const mc_rec_t *was = mc_get(r->scr, r->arg);
	if (was != NULL && was->sum == r->sum) {
		return;		// the same as kept
	}
	if (end + r->len > MC_END) {
		mc_clear();	// full: erased a sector at a time, the screens kept again as they open
		return;
	}
	// text, rows, then the head (a record cut short by power off has none: the scan ends before it), a piece at a
	// time (a row at most in RAM)
	uint32_t a = end + sizeof *r;
	bool ok = true;
	for (unsigned k = 0; ok && k < r->tlen; k += 4u) {
		uint32_t w = 0xFFFFFFFFu;
		memcpy(&w, text + k, r->tlen - k < 4u ? r->tlen - k : 4u);
		ok = flash2_program(a, &w, 1u);
		a += 4u;
	}
	for (unsigned i = 0; ok && i < r->n; i++) {
		mc_row_t o;
		row(i, &o);
		ok = flash2_program(a, (const uint32_t *)(const void *)&o, sizeof o / 4u);
		a += sizeof o;
	}
	ok = ok && flash2_program(end, (const uint32_t *)(const void *)r, sizeof *r / 4u);
	if (ok) {
		end = a;
	} else {
		mc_clear();	// a write that failed: the store starts again
	}
}
