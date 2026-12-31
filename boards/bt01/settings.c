// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: the mic's own settings. Kept in the last 4 KB of the flash (flash_bt01.h), as records
// written one after another: the last good one counts, and the sector is erased only when it is full (128 saves per
// erase). A change is saved 2 s after the last key, so stepping through a list costs one record. Version 1 records (the
// first builds) are 16 bytes and hold the first 8 settings; the later ones are 32 bytes
#include <string.h>
#include <stddef.h>
#include "hw.h"
#include "settings.h"
#include "flash_bt01.h"
#include "lcd.h"
#include "keyfn.h"

#define SEC		SETTINGS_BASE
#define SEC_OLD		0x080FF800u	// builds up to Beta 3 kept them in the last 2 KB only
#define REC		32u
#define REC_V1		16u
#define SET_V1		8u
#define SET_V2		offsetof(settings_t, volume_b)	// a version 2 record's settings: those before band B's volume
#define SET_V3		offsetof(settings_t, permit_off)	// version 3: those before the talk permit switch
#define MAGIC		0x5346u		// "FS"
#define SAVE_MS		2000u
#define VER		4u
#define FN_SPLIT_BETA3	24u	// Talkaround's key function number up to Beta 3: FN_R_SPLIT's now

typedef struct {
	uint16_t magic;
	uint8_t ver, sum;
	settings_t s;
	uint8_t spare[REC - 4u - sizeof(settings_t)];
} rec_t;
_Static_assert(sizeof(rec_t) == REC, "record size");

#define SETTINGS_DEFAULTS { \
	.orient = ORIENT_UPRIGHT, .bright = 4, .dim_s = 30, .volume = VOLUME_DEFAULT, .mic_gain = SET_RADIO, \
	.nr_tx = SET_RADIO, .top_pair = PAIR_CHANNEL, .front_pair = PAIR_ZONE, .volume_b = VOLUME_DEFAULT, \
}
settings_t S = SETTINGS_DEFAULTS;
static uint32_t due_ms, saves;
static bool due;

static uint8_t sum_n(const rec_t *r, unsigned n)
{
	const uint8_t *p = (const uint8_t *)&r->s;
	uint8_t c = 0x5Au;
	for (unsigned i = 0; i < n; i++) {
		c = (uint8_t)(c + p[i]);
	}
	return c;
}

static uint8_t sum(const rec_t *r)
{
	return sum_n(r, sizeof r->s);
}

static bool sane(const settings_t *s)
{
	return s->orient < ORIENT_N && s->bright >= 1u && s->bright <= 5u && (s->volume <= 10u || s->volume == SET_RADIO) &&
	       ((s->mic_gain >= 1u && s->mic_gain <= 16u) || s->mic_gain == SET_RADIO) &&
	       (s->nr_tx <= 15u || s->nr_tx == SET_RADIO) && s->updn_vol <= 1u && s->beep_off <= 1u &&
	       s->top_pair < PAIR_N && s->front_pair < PAIR_N && s->theme < THEME_N && s->text_small < TEXT_N &&
	       s->bands < BANDS_N && s->lock <= 1u && (s->volume_b <= 10u || s->volume_b == 0xFFu) &&
	       s->permit_off <= 1u;
}

static const rec_t *rec(uint32_t a)
{
	return flash2_at(a);
}

// Records start at the sector, or in its second half as an earlier build left them (its first half was the menu cache's)
static uint32_t first(void)
{
	return rec(SEC)->magic != MAGIC && rec(SEC_OLD)->magic == MAGIC ? SEC_OLD : SEC;
}

// A record this build reads: anything else ends them, for the load and for the save alike
static bool known(const rec_t *r)
{
	return r->magic == MAGIC && r->ver >= 1u && r->ver <= VER;
}

void settings_load(void)
{
	for (uint32_t a = first(); a < SETTINGS_END;) {
		const rec_t *r = rec(a);
		if (!known(r)) {
			break;		// the end of the records (erased), or a later build's
		}
		settings_t t = S;
		unsigned n = r->ver == 1u ? SET_V1 : r->ver == 2u ? SET_V2 : r->ver == 3u ? SET_V3 : sizeof r->s;
		memcpy(&t, &r->s, n);	// an older record: the rest keeps its default (band B's volume: as band A's)
		if (r->ver == 2u) {
			t.volume_b = 0xFFu;
		}
		if (r->sum == sum_n(r, n) && sane(&t)) {
			S = t;
		}
		a += r->ver == 1u ? REC_V1 : REC;
	}
	S.updn_vol = 0;		// the keys start on channels
	for (unsigned i = 0; i < sizeof S.pf; i++) {
		if (S.pf[i] == FN_SPLIT_BETA3) {
			S.pf[i] = FN_R_SPLIT;
		}
	}
}

static void save(void)
{
	flash2_settle();	// the sector is read below: not while the menu cache erases
	rec_t r;
	memset(&r, 0xFF, sizeof r);
	r.magic = MAGIC;
	r.ver = VER;
	r.s = S;
	r.s.updn_vol = 0;
	r.sum = sum(&r);
	uint32_t a = first();
	while (a < SETTINGS_END && known(rec(a))) {
		a += rec(a)->ver == 1u ? REC_V1 : REC;
	}
	if (a + REC > SETTINGS_END || rec(a)->magic != 0xFFFFu) {	// full, or a record load stops at too
		if (!flash2_erase(SEC)) {
			return;
		}
		a = SEC;
	}
	uint32_t w[REC / 4u];
	memcpy(w, &r, REC);
	if (flash2_program(a, w, REC / 4u)) {
		saves++;
	}
}

// Every mic setting back to its default (Settings > Mic > Reset to defaults), saved: the caller applies them
void settings_reset(void)
{
	static const settings_t d = SETTINGS_DEFAULTS;
	S = d;
	settings_changed();
}

void settings_changed(void)
{
	due = true;
	due_ms = ms_now + SAVE_MS;
}

void settings_flush(void)
{
	if (due) {
		due = false;
		save();
	}
}

void settings_poll(void)
{
	if ((int32_t)(ms_now - due_ms) >= 0) {
		settings_flush();
	}
}

uint32_t settings_saves(void)
{
	return saves;
}
