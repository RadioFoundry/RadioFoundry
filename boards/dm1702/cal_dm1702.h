// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// DM-1702 factory calibration: the stock codeplug's block 0x02 (hardware-dm1702.md 8.1, 15.14), read where the stock
// firmware keeps it and never written. Only the transmit fields are decoded, and a block that is missing, erased or
// implausible gives no calibration at all: the stock firmware checks nothing and would key a blank block at full
// power (15.14), so the radio refuses to transmit instead. Pure: the radio reads the bytes (radio_dm1702.c).
#ifndef CAL_DM1702_H
#define CAL_DM1702_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define DM1702_CAL_SIZE		4096u
#define DM1702_CAL_ID		0x02u	// the block ID, the last byte of its 4 KB sector (11.2)

enum { DM1702_CAL_VHF, DM1702_CAL_UHF };

typedef struct {
	uint32_t lo_khz[2], hi_khz[2];	// each band's calibration range [VHF, UHF]
	uint8_t power[2][2][5];		// PA drive (DAC1, 0-255) [band][0 low, 1 high] at five points across the range
	uint8_t mod[2][5];		// HR_C6000 0x45 / 0x46 at five points, unscaled
	uint8_t dev[2][3];		// HR_C6000 0x35 at the range's low end, middle and high end
	uint16_t bias;			// HR_C6000 0x47 (low byte) and 0x48 bits 1-0
	uint8_t offset;			// HR_C6000 0x02 / 0x04: the stored byte + 1
	uint8_t sub_dev[2];		// AT1846S 0x59 bits 5-0 with a sub-audio tone [CTCSS, DCS]
	uint8_t at11_tx;		// AT1846S 0x11 bits 9-5 in transmit
} dm1702_cal_t;

// Decode a block's transmit fields. False, with why set, when any of them is erased (0xFF) or a band's range doesn't
// decode to a plausible span inside its band; c is then not to be used
bool dm1702_cal_parse(const uint8_t *blk, dm1702_cal_t *c, const char **why);

// The band of a transmit frequency (DM1702_CAL_VHF or _UHF); -1 outside both calibration ranges' bands
int dm1702_cal_band(uint32_t hz);

// PA drive for a frequency: linear between the five points, the frequency clamped into the range, truncated (15.14)
uint8_t dm1702_cal_power(const dm1702_cal_t *c, int band, bool high, uint32_t hz);
// HR_C6000 0x45 / 0x46 for FM: the five-point value scaled x1.5 at 25 kHz, x0.8 at 12.5 kHz UHF, x0.7 at 12.5 kHz VHF,
// at most 255 (15.14)
uint8_t dm1702_cal_mod_fm(const dm1702_cal_t *c, int band, bool wide, uint32_t hz);
// HR_C6000 0x45 / 0x46 for DMR: the five-point value unscaled (15.16)
uint8_t dm1702_cal_mod_dmr(const dm1702_cal_t *c, int band, uint32_t hz);
// HR_C6000 0x35: linear between the range's low end, middle and high end
uint8_t dm1702_cal_dev(const dm1702_cal_t *c, int band, uint32_t hz);

#endif
