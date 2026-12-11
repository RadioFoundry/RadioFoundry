// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: each radio's menus kept in flash, so a screen opened before shows at once and the
// radio's rows then bring it up to date. The 14 KB of bank 2 between the update staging area and the settings
// (0x080FC000-0x080FF7FF, 7 sectors): records one after another, the last for a screen counts. When it is full every
// sector is erased once and screens are kept again as they are opened. A record is written only when what a screen says
// changed (a radio's new firmware, a contact added), not for a value such as a call's age
#include <string.h>
#include "mcache.h"
#include "settings.h"

#define MC_BASE		0x080FC000u
#define MC_END		0x080FF800u
#define MC_SECTOR	2048u
#define MC_MAGIC	0x434Du		// "MC"
#define MC_LEN		((uint16_t)sizeof(mc_rec_t))
_Static_assert(sizeof(mc_rec_t) % 4u == 0u, "a record is whole words");

static uint32_t whose, build;		// the radio the screens are looked up for (0: none known)

static const mc_rec_t *at(uint32_t a)
{
	return (const mc_rec_t *)a;
}

static bool valid(uint32_t a)
{
	return a + MC_LEN <= MC_END && at(a)->magic == MC_MAGIC && at(a)->len == MC_LEN;
}

void mc_init(void)
{
	// The radio the newest main menu record is for: the one likely to connect again
	for (uint32_t a = MC_BASE; valid(a); a += MC_LEN) {
		if (at(a)->scr == 0xFFu) {
			whose = at(a)->whose;
			build = at(a)->build;
		}
	}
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
	if (whose == 0u) {
		return NULL;
	}
	for (uint32_t a = MC_BASE; valid(a); a += MC_LEN) {
		const mc_rec_t *r = at(a);
		if (r->whose == whose && r->build == build && r->scr == scr && r->arg == arg) {
			found = r;
		}
	}
	return found;
}

uint32_t mc_sum(const mc_rec_t *r)
{
	uint32_t s = 2166136261u;
	const uint8_t *t = (const uint8_t *)r->title;
	for (unsigned k = 0; k < sizeof r->title && t[k] != 0u; k++) {
		s = (s ^ t[k]) * 16777619u;
	}
	s = (s ^ r->flags ^ (uint32_t)r->count << 8 ^ (uint32_t)r->n << 24) * 16777619u;
	for (unsigned i = 0; i < r->n && i < MC_ROWS; i++) {
		const uint8_t *l = (const uint8_t *)r->row[i].label;
		for (unsigned k = 0; k < MC_LABEL && l[k] != 0u; k++) {
			s = (s ^ l[k]) * 16777619u;
		}
		s = (s ^ r->row[i].flags ^ 0x100u) * 16777619u;
	}
	return s;
}

void mc_put(mc_rec_t *r)
{
	if (whose == 0u) {
		return;
	}
	r->magic = MC_MAGIC;
	r->len = MC_LEN;
	r->whose = whose;
	r->build = build;
	r->sum = mc_sum(r);
	const mc_rec_t *was = mc_get(r->scr, r->arg);
	if (was != NULL && was->sum == r->sum) {
		return;		// the same as kept
	}
	uint32_t a = MC_BASE;
	while (valid(a)) {
		a += MC_LEN;
	}
	if (a + MC_LEN > MC_END || at(a)->magic != 0xFFFFu) {
		// full (or something unknown there): every sector erased once, the screens kept again as they open
		for (uint32_t s = MC_BASE; s < MC_END; s += MC_SECTOR) {
			if (!flash2_erase(s)) {
				return;
			}
		}
		a = MC_BASE;
	}
	(void)flash2_program(a, (const uint32_t *)(const void *)r, MC_LEN / 4u);
}
