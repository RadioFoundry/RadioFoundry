// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: the mic's own settings. Kept in the last 2 KB sector of the flash (0x080FF800, bank
// 2, above the update staging area), as records written one after another: the last good one counts, and the sector
// is erased only when it is full (64 saves per erase). A change is saved 2 s after the last key, so stepping through a
// list costs one record. Version 1 records (Alpha 21-22) are 16 bytes and hold the first 8 settings; version 2
// records are 32 bytes
#include <string.h>
#include "hw.h"
#include "settings.h"
#include "lcd.h"

#define FL_UNLOCK	REG32(0x40022044u)	// bank 2's register pair
#define FL_STS		REG32(0x4002204Cu)
#define FL_CTRL		REG32(0x40022050u)
#define FL_ADDR		REG32(0x40022054u)
#define SEC		0x080FF800u
#define SEC_SIZE	2048u
#define REC		32u
#define REC_V1		16u
#define SET_V1		8u
#define MAGIC		0x5346u		// "FS"
#define SAVE_MS		2000u

typedef struct {
	uint16_t magic;
	uint8_t ver, sum;
	settings_t s;
	uint8_t spare[REC - 4u - sizeof(settings_t)];
} rec_t;
_Static_assert(sizeof(rec_t) == REC, "record size");

settings_t S = {
	.orient = ORIENT_UPRIGHT, .bright = 4, .dim_s = 30, .volume = VOLUME_DEFAULT, .mic_gain = SET_RADIO,
	.nr_tx = SET_RADIO, .top_pair = PAIR_CHANNEL, .front_pair = PAIR_ZONE,
};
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
	       s->bands < BANDS_N && s->lock <= 1u;
}

void settings_load(void)
{
	for (uint32_t a = SEC; a < SEC + SEC_SIZE;) {
		const rec_t *r = (const rec_t *)a;
		if (r->magic != MAGIC || (r->ver != 1u && r->ver != 2u)) {
			break;		// the end of the records (erased), or something unknown: stop there
		}
		settings_t t = S;
		if (r->ver == 1u) {
			memcpy(&t, &r->s, SET_V1);	// the rest keeps its default
		} else {
			t = r->s;
		}
		if (r->sum == sum_n(r, r->ver == 1u ? SET_V1 : sizeof r->s) && sane(&t)) {
			S = t;
		}
		a += r->ver == 1u ? REC_V1 : REC;
	}
	S.updn_vol = 0;		// the keys start on channels
}

static bool fl_wait(void)
{
	for (uint32_t t = 0; (FL_STS & 1u) != 0u; t++) {
		if ((t & 0x3FFu) == 0u) {
			wdg_kick();
		}
		if (t > 20000000u) {
			return false;
		}
	}
	bool ok = (FL_STS & 0x14u) == 0u;
	FL_STS = 0x34u;
	return ok;
}

static void unlock(void)
{
	if ((FL_CTRL & (1u << 7)) != 0u) {
		FL_UNLOCK = 0x45670123u;
		FL_UNLOCK = 0xCDEF89ABu;
	}
}

bool flash2_erase(uint32_t a)
{
	unlock();
	FL_CTRL |= 1u << 1;
	FL_ADDR = a;
	FL_CTRL |= 1u << 6;
	bool ok = fl_wait();
	FL_CTRL &= ~(1u << 1);
	FL_CTRL |= 1u << 7;
	return ok;
}

bool flash2_program(uint32_t a, const uint32_t *w, unsigned n)
{
	unlock();
	FL_CTRL |= 1u;
	bool ok = true;
	for (unsigned i = 0; ok && i < n; i++) {
		REG32(a + 4u * i) = w[i];
		ok = fl_wait() && REG32(a + 4u * i) == w[i];
	}
	FL_CTRL &= ~1u;
	FL_CTRL |= 1u << 7;
	return ok;
}

static void save(void)
{
	rec_t r;
	memset(&r, 0xFF, sizeof r);
	r.magic = MAGIC;
	r.ver = 2;
	r.s = S;
	r.s.updn_vol = 0;
	r.sum = sum(&r);
	uint32_t a = SEC;
	while (a < SEC + SEC_SIZE && ((const rec_t *)a)->magic == MAGIC) {
		a += ((const rec_t *)a)->ver == 1u ? REC_V1 : REC;
	}
	if (a + REC > SEC + SEC_SIZE || ((const rec_t *)a)->magic != 0xFFFFu) {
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

void settings_changed(void)
{
	due = true;
	due_ms = ms_now + SAVE_MS;
}

void settings_poll(void)
{
	if (due && (int32_t)(ms_now - due_ms) >= 0) {
		due = false;
		save();
	}
}

uint32_t settings_saves(void)
{
	return saves;
}
