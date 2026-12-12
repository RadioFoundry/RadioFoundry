// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The receiver's floor, per band, from idle polls (sql_floor.h)
#include "radio/sql_floor.h"

void sql_floor_init(sql_floor_t *f, int16_t start_dbm, uint8_t rise_polls)
{
	f->start_dbm = start_dbm;
	f->rise_polls = rise_polls ? rise_polls : 1u;
	f->fall_hz = 0;
	for (unsigned b = 0; b < 2; b++) {
		f->floor_dbm[b] = start_dbm;
		f->fall_dbm[b] = start_dbm;
		f->rise[b] = 0;
		f->fall[b] = 0;
		f->learned[b] = false;
	}
}

void sql_floor_retune(sql_floor_t *f)
{
	f->fall[0] = f->fall[1] = 0;
}

void sql_floor_idle(sql_floor_t *f, uint32_t hz, int16_t rssi_dbm)
{
	if (rssi_dbm < SQL_FLOOR_RSSI_MIN_DBM) {
		return;
	}
	if (hz != f->fall_hz) {
		f->fall_hz = hz;	// a fall needs its polls on one frequency
		sql_floor_retune(f);
	}
	unsigned b = sql_floor_band(hz);
	int16_t *floor_dbm = &f->floor_dbm[b];
	if (!f->learned[b] && rssi_dbm >= *floor_dbm) {
		*floor_dbm = rssi_dbm;
		f->learned[b] = true;
		f->rise[b] = 0;
		f->fall[b] = 0;
		return;
	}
	if (rssi_dbm < *floor_dbm) {
		f->fall_dbm[b] = f->fall[b] == 0 || rssi_dbm > f->fall_dbm[b] ? rssi_dbm : f->fall_dbm[b];
		f->rise[b] = 0;
		if (++f->fall[b] >= SQL_FLOOR_FALL_POLLS) {
			*floor_dbm = f->fall_dbm[b];
			f->learned[b] = true;
			f->fall[b] = 0;
		}
		return;
	}
	f->fall[b] = 0;	// a reading at or over the floor: the floor is not too high
	if (rssi_dbm > *floor_dbm && ++f->rise[b] >= f->rise_polls) {
		f->rise[b] = 0;
		(*floor_dbm)++;
	}
}
