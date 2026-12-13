// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The signal meter's scale: from UI_METER_FLOOR_DBM to the strongest level the receiver reports (board_t.rssi_full_dbm)
#ifndef UI_METER_H
#define UI_METER_H

#include <stdint.h>

#define UI_METER_FLOOR_DBM	(-120)
#define UI_METER_FULL_DBM	(-60)	// full scale where the board names none

// Segments lit of seg. Any level above the floor lights one. full_dbm 0, or not above the floor: UI_METER_FULL_DBM
static inline int ui_meter_lit(int16_t dbm, int16_t full_dbm, int seg)
{
	int full = full_dbm != 0 && full_dbm > UI_METER_FLOOR_DBM ? full_dbm : UI_METER_FULL_DBM;
	int lit = (dbm - UI_METER_FLOOR_DBM) * seg / (full - UI_METER_FLOOR_DBM);
	if (dbm > UI_METER_FLOOR_DBM && lit < 1) {
		return 1;
	}
	return lit < 0 ? 0 : lit > seg ? seg : lit;
}

#endif
