// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: each radio's menus kept in flash (mcache.c)
#ifndef MCACHE_H
#define MCACHE_H
#include <stdbool.h>
#include <stdint.h>

#define MC_ROWS		40u	// a screen's rows kept (link.h PG_MAX: what the mic holds of a list at once)
#define MC_LABEL	27u
#define MC_VALUE	28u
#define MC_TEXT		424u	// the text above a screen's rows (link.h PG_TEXT)

typedef struct {
	char label[MC_LABEL];
	char value[MC_VALUE];
	uint8_t flags;
	uint8_t go_kind, go_scr;	// where OK on it went last time (BT01_RF_GO_OPEN: that screen), 0 not known
	uint16_t go_arg;
} mc_row_t;

// A screen of a radio's menus as it last came, followed in flash by its text (tlen bytes, to a whole word) and its
// first n rows: whose (the radio, from its main menu's head), build (its firmware), the screen as the mic asked for it
// (scr, arg), its head (title, flags) and its rows (count). sum: what it says (not the values, which change as calls
// come): a record is written again only when that changed
typedef struct {
	uint16_t magic, len;
	uint32_t whose, build, sum;
	uint8_t scr, flags;
	uint16_t arg, count, tlen;
	uint8_t n, spare;
	char title[MC_LABEL + 1u];
} mc_rec_t;

void mc_init(void);				// the radio last seen, from the records
void mc_poll(void);				// a clear going on: a sector erased a call
void mc_radio(uint32_t whose, uint32_t build);	// the radio connected now
bool mc_same(uint32_t whose, uint32_t build);	// it is the radio the records are for now
const mc_rec_t *mc_get(uint8_t scr, uint16_t arg);	// its screen's record, NULL if none
const char *mc_text(const mc_rec_t *r);		// r's text (tlen bytes, not ended)
const mc_row_t *mc_row(const mc_rec_t *r, unsigned i);	// r's row i < n
// A screen as it came: its head in r (whose, build, magic, len, sum filled in here), its text, and row i from row()
void mc_put(mc_rec_t *r, const char *text, void (*row)(unsigned i, mc_row_t *o));
uint32_t mc_sum(const mc_rec_t *r, const char *text, void (*row)(unsigned i, mc_row_t *o));
void mc_clear(void);				// every screen of every radio forgotten (the sectors erased by mc_poll)
bool mc_clearing(void);
uint32_t mc_used(void);				// bytes of records
uint32_t mc_size(void);
#endif
