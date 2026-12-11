// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// RadioFoundry BT01 mic firmware: each radio's menus kept in flash (mcache.c)
#ifndef MCACHE_H
#define MCACHE_H
#include <stdbool.h>
#include <stdint.h>

#define MC_ROWS		12u	// a screen's first rows kept (what opens in view)
#define MC_LABEL	27u
#define MC_VALUE	28u

typedef struct {
	char label[MC_LABEL];
	char value[MC_VALUE];
	uint8_t flags;
} mc_row_t;

// A screen of a radio's menus as it last came: whose (the radio, from its main menu's head), build (its firmware), the
// screen as the mic asked for it (scr, arg), its head (title, flags), its rows (count) and the first n of them. sum:
// what it says (not the values, which change as calls come): a record is written again only when that changed
typedef struct {
	uint16_t magic, len;
	uint32_t whose, build, sum;
	uint8_t scr, flags;
	uint16_t arg, count;
	uint8_t n, spare[3];
	char title[MC_LABEL + 1u];
	mc_row_t row[MC_ROWS];
} mc_rec_t;

void mc_init(void);				// the radio last seen, from the records
void mc_radio(uint32_t whose, uint32_t build);	// the radio connected now
bool mc_same(uint32_t whose, uint32_t build);	// it is the radio the records are for now
const mc_rec_t *mc_get(uint8_t scr, uint16_t arg);	// its screen's record, NULL if none
void mc_put(mc_rec_t *r);			// a screen as it came (whose, build, magic, len filled in here)
uint32_t mc_sum(const mc_rec_t *r);		// what r says
#endif
