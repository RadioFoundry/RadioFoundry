// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The DM-32UV's five power levels (hardware-dm32.md 11.4): the drive each takes at a TX frequency, from the radio's
// own calibration rows (the lowest extended down from the next two), and the PA ramps. The names are in
// board.c (power_names, power_names_vhf), in the same order
#ifndef DM32_POWER_LEVELS_H
#define DM32_POWER_LEVELS_H

#include <stdint.h>
#include <stdbool.h>
#include "cal/baofeng/baofeng_cal.h"
#include "radio/apc_ramp.h"

#define DM32_POWER_LEVELS	5u
#define DM32_UHF_FROM_HZ	280000000u	// the PA / LNA band split (8.5): the levels follow it

// The levels over the lowest: 1 W, 2.5 W, 5 W, then the high row (8 W UHF, 9 W VHF). VHF: places on the rows
// (bf_cal_drive_pos). UHF: parts of the high row in thousandths, because there the low row doesn't follow the PA (it
// falls from 400 to 435 MHz and rises again) and the levels as places on it were 1-1.6 dB off over the band
static inline uint16_t dm32_row_drive(const bf_cal_power_points_t *rows, uint32_t hz, uint8_t i)
{
	static const uint16_t vhf_pos[DM32_POWER_LEVELS - 1u] = { 782, 1122, 1985, BF_CAL_POS_HIGH };
	static const uint16_t uhf_part[DM32_POWER_LEVELS - 1u] = { 418, 563, 754, 1000 };
	return hz < DM32_UHF_FROM_HZ ? bf_cal_drive_pos(rows, vhf_pos[i])
		: (uint16_t)(((uint32_t)rows->high * uhf_part[i] + 500u) / 1000u);
}
// The lowest level, 500 mW: this radio's 1 W and 2.5 W drives extended down in a straight line, a third of the 1 W
// to 2.5 W step under 1 W ((1 - 0.5) / (2.5 - 1)). The PA's output bends upward over its turn-on, so this reads
// 0.6-0.75 W, on purpose: a drive that gives 0.5 W can sit within 25 counts of the turn-on, where the output drops
// out. The line follows each radio's calibration and with it the turn-on, which moves from radio to radio: a fixed
// drive set just over one radio's turn-on can be under another's, which leaves its PA dark or creeping
static inline uint16_t dm32_floor_drive(const bf_cal_power_points_t *rows, uint32_t hz)
{
	int32_t one = dm32_row_drive(rows, hz, 0u);
	int32_t step = (int32_t)dm32_row_drive(rows, hz, 1u) - one;
	int32_t d = one - (step > 0 ? (step + 1) / 3 : 0);
	return (uint16_t)(d > 0 ? d : 0);
}

// The PA ramps' knee and the anchor of the DMR key-up's lift: a part of the lowest level's drive, at the PA's turn-on.
// Swept on the measured radio, the turn-on is 0.83-0.91 of the lowest level's drive. The ramps and the lift were set
// on a knee at the turn-on, and 0.92 of the lowest level puts the knee within 0.94-1.02 of where it was then
#define DM32_KNEE_PM	920u
static inline uint16_t dm32_knee_drive(uint16_t floor)
{
	return (uint16_t)((uint32_t)floor * DM32_KNEE_PM / 1000u);
}

// A level's drive on the held rows at a TX frequency
static inline uint16_t dm32_level_drive(const bf_cal_power_points_t *rows, uint32_t hz, uint8_t level)
{
	uint16_t floor = dm32_floor_drive(rows, hz);
	if (level == 0u) {
		return floor;
	}
	uint8_t i = (uint8_t)((level < DM32_POWER_LEVELS ? level : DM32_POWER_LEVELS - 1u) - 1u);
	uint16_t drive = dm32_row_drive(rows, hz, i);
	return drive > floor ? drive : floor;	// rows out of order: never under the lowest level
}

// A level's drive at a TX frequency on this radio's held rows (bf_cal_power_held). Without calibration the levels take
// the rows of the radio the levels were set on (its held rows at 440 and 155 MHz) but never more than the fallback
// drive (11.3, about 2 W), the most an uncalibrated radio was given before: 500 mW and 1 W stay under it, 2.5 W and up
// are the fallback. A row the band's levels use (UHF: only the high row) reading 0 at the TX frequency counts as
// uncalibrated, so the PA is never keyed dark
static inline uint16_t dm32_level_drive_at(uint32_t hz, uint8_t level)
{
	static const bf_cal_power_points_t typical_uhf = { .low = 1389, .mid = 1981, .high = 2912 };
	static const bf_cal_power_points_t typical_vhf = { .low = 1360, .mid = 1840, .high = 3024 };
	bf_cal_power_points_t rows;
	if (bf_cal_power_held(hz, &rows) && rows.high != 0u &&
	    (hz >= DM32_UHF_FROM_HZ || (rows.low != 0u && rows.mid != 0u))) {
		return dm32_level_drive(&rows, hz, level);
	}
	uint16_t drive = dm32_level_drive(hz < DM32_UHF_FROM_HZ ? &typical_vhf : &typical_uhf, hz, level);
	return drive < BF_CAL_FALLBACK_DAC ? drive : BF_CAL_FALLBACK_DAC;
}

// The PA ramps (hardware-dm32.md 11.4): DAC B in two parts on the shared APC ramp's curve, with the PA selected. The
// crawl runs between a part of the knee and the knee (dm32_knee_drive, or the level's own drive when lower): the PA's
// turn-on lies between them. The rise runs between the knee and the level's drive. Under about 0.5 W the PA loop
// follows the drive over milliseconds: on a shorter crawl the control winds up while the PA is dark and the carrier
// then comes up in 0.1-0.2 ms, which put the adjacent channel 17-30 dB under the carrier at the top of the UHF band.
// The key-up crawls 15 ms from 90 % of the knee (from 80 % the first part is dark and the edge came later and harder),
// then rises in 3 ms: 18 ms in all, under the 25 ms attack time of ETSI EN 300 113 clause 7.7.3. The key-up's start
// sits at or under the PA's turn-on at every swept frequency. The key-down rises down in 4 ms and crawls down in 6 ms
// to 80 % of the knee, then goes on to 0 in 2 ms: at the bottom of the UHF band 80 % of the knee was still lit, and a
// step to 0 from there put the adjacent channel 45 dB under the carrier. 12 ms in all, under the 20 ms release time of
// clause 7.8.3
#define DM32_UP_START_PCT	90u
#define DM32_UP_CRAWL_STEPS	60u
#define DM32_UP_CRAWL_US	250u	// 15 ms
#define DM32_UP_RISE_STEPS	30u
#define DM32_UP_RISE_US		100u	// 3 ms
#define DM32_DOWN_END_PCT	80u
#define DM32_DOWN_RISE_STEPS	40u
#define DM32_DOWN_RISE_US	100u	// 4 ms
#define DM32_DOWN_CRAWL_STEPS	60u
#define DM32_DOWN_CRAWL_US	100u	// 6 ms
#define DM32_DOWN_TAIL_STEPS	20u
#define DM32_DOWN_TAIL_US	100u	// 2 ms
// A DMR burst ends inside the 1.5 ms the burst's power mask (ETSI TS 102 361-1 clause 10.2.3.1.1) leaves, too short
// for the loop to follow a ramp. The drive goes to 0 with the PA still selected, and the loop takes the carrier down
// on its own, fast at 1 W and under and slower at the top levels (hardware-dm32.md 11.4); then the PA select goes off.
// A ramp of the drive in that time left the carrier 1-3 dB down, and the PA select's cut then fell 60 dB in 20 us. The
// fall starts DM32_DMR_OFF_AFTER_US after the last symbol's point (8.5)
#define DM32_DMR_OFF_AFTER_US	300u
#define DM32_DMR_FALL_US	800u

// The ramp's start: pct of the knee
static inline uint16_t dm32_ramp_start(uint16_t drive, uint16_t floor, uint8_t pct)
{
	uint16_t knee = floor < drive ? floor : drive;
	return (uint16_t)((uint32_t)knee * pct / 100u);
}

// DAC B at step i of crawl + rise steps up from the start (step 0, pct of the knee) to the drive (the last)
static inline uint16_t dm32_ramp_level(uint16_t drive, uint16_t floor, uint8_t pct, uint16_t i, uint16_t crawl,
				       uint16_t rise)
{
	uint16_t knee = floor < drive ? floor : drive;
	uint16_t start = dm32_ramp_start(drive, floor, pct);
	if (i <= crawl) {
		return (uint16_t)(start + apc_ramp_level((uint16_t)(knee - start), i, crawl));
	}
	return (uint16_t)(knee + apc_ramp_level((uint16_t)(drive - knee), (uint16_t)(i - crawl), rise));
}

// DAC B at step i of the key-down's tail, from the crawl's end (step 0, end) to 0 (the last)
static inline uint16_t dm32_tail_level(uint16_t end, uint16_t i)
{
	return (uint16_t)(end - apc_ramp_level(end, i, DM32_DOWN_TAIL_STEPS));
}

#endif
