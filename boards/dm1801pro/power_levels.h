// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The power levels on the radio's calibration rows (hardware-dm1801pro.md 6.4). Pure, for the host test
#ifndef DM1801PRO_POWER_LEVELS_H
#define DM1801PRO_POWER_LEVELS_H

#include <stdint.h>
#include "cal/baofeng/baofeng_cal.h"

#define DM1801PRO_POWER_LEVELS	5u
#define DM1801PRO_UHF_FROM_HZ	200000000u	// the rows' band split (5.2): UHF above

// 250 mW, 1 W, 2.5 W, 4 W, 7 W. The top three are the low, middle and high rows. 250 mW and 1 W are parts of the low
// row per band, from the PA's output against drive: no point of the band falls under them and the drive stays well
// over the PA's turn-on. Past the last level: the high row
static inline uint16_t dm1801pro_level_drive(const bf_cal_power_points_t *rows, uint32_t hz, uint8_t level)
{
	static const uint16_t pos[2][DM1801PRO_POWER_LEVELS] = {
		{ 410u, 730u, BF_CAL_POS_LOW, BF_CAL_POS_MID, BF_CAL_POS_HIGH },	// VHF
		{ 460u, 740u, BF_CAL_POS_LOW, BF_CAL_POS_MID, BF_CAL_POS_HIGH },	// UHF
	};
	return bf_cal_drive_pos(rows, pos[hz > DM1801PRO_UHF_FROM_HZ][level < DM1801PRO_POWER_LEVELS ? level
											 : DM1801PRO_POWER_LEVELS - 1u]);
}

#endif
