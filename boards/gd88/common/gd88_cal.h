// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// GD-88 factory calibration (calibration_gd88.c), shared by both SoCs' builds. The page
// has the layout of hardware-db25d.md 6: two halves (UHF, VHF at +0x400), 8 points a band.
#ifndef GD88_CAL_H
#define GD88_CAL_H

#include <stdint.h>
#include <stdbool.h>
#include "dmr_rfburst_timing.h"

#define GD88_CAL_LEN		0x800u
#define GD88_CAL_POINTS		8u
#define GD88_CAL_FLASH_ADDR	0x031FE000u	// the program-flash copy, memory-mapped
#define GD88_CAL_NAND_ADDR	0x280000u	// the NAND copy, a logical address (spi-nand-lut.md)
typedef enum { GD88_CAL_NONE, GD88_CAL_FLASH, GD88_CAL_NAND } gd88_cal_source_t;
// Which copy wins: "TUNE" and the higher save counter. Either pointer may be NULL; only the first 8 bytes are read
gd88_cal_source_t gd88_cal_choose(const uint8_t *flash_copy, const uint8_t *nand_copy);
// Reads NAND main-area bytes (gd88_nand_read_factory)
typedef bool (*gd88_cal_read_fn)(uint32_t addr, void *buf, uint32_t len);
// Copy the chosen page (GD88_CAL_LEN bytes) into RAM. Either argument may be NULL. A NAND copy that wins on its header
// but can't be read whole gives way to the flash copy. False if neither copy is usable
bool gd88_cal_load(const uint8_t *flash_copy, gd88_cal_read_fn nand_read);
bool gd88_cal_valid(void);
gd88_cal_source_t gd88_cal_source(void);
uint32_t gd88_cal_counter(void);
// Per-frequency values, interpolated between the 8 points of the band. 0 when there's no page or the value isn't one
uint16_t gd88_cal_pa(uint32_t hz, bool high);		// a factory row: item 0x045 (high) or 0x056 (low)
uint16_t gd88_cal_rx_tune(uint32_t hz);			// DAC A while receiving
uint8_t gd88_cal_mod(uint32_t hz);			// modcal for hrc7000_mod_bias_dc
#define GD88_CAL_TX_DELAY_MAX_US	2000u			// the longest delay the page can give
void gd88_cal_tx_delays(uint32_t hz, uint16_t *on_us, uint16_t *off_us);
uint8_t gd88_cal_tx_center(void);			// 128 without a page
// The power levels (docs/testing/power-calibration.md), one table per band. Each level is a place on the line through
// the page's two rows, per mille from the low row (0) to the high row (1000), at each calibration point and
// interpolated between them; below the low row it is negative. The rows follow the PA across the band, and the PA's
// low end moves with them: a fixed drive for a low level was off by up to 30 dB across UHF. zero is the drive where
// the output reaches about 20 mW, the key-up's anchor for the dead zone (radio/pa_keyup.h), on the same scale
#define GD88_POWER_LEVELS	5u
typedef struct {
	int16_t zero[GD88_CAL_POINTS];
	int16_t level[GD88_POWER_LEVELS][GD88_CAL_POINTS];
} gd88_power_band_t;
extern const gd88_power_band_t gd88_tx_levels[2];	// [VHF, UHF]
// A drive per mille along the rows (pure): low_row + (high_row - low_row) x permille / 1000, rounded. 0 for rows that
// aren't usable (0, or the low row over the high) or a drive outside 1..4095
uint16_t gd88_power_drive(int32_t permille, uint16_t low_row, uint16_t high_row);
// What a transmission at hz needs: the level's drive and the page's delays. False, with *p untouched: no page, no
// usable PA rows for hz, or no such level. The delays are 0 where the page has none
typedef struct {
	uint16_t pa;		// DAC B at the top of the ramp
	uint16_t on_us;		// after tuning, before the PA is selected
	uint16_t off_us;	// at TX end, before the ramp down
} gd88_tx_plan_t;
bool gd88_cal_tx_plan(uint32_t hz, uint8_t level, gd88_tx_plan_t *p);
// The band's zero point at hz (the key-up's anchor); 0 without a page
uint16_t gd88_cal_zero(uint32_t hz);
// The PA ramp: DAC B at step 0..GD88_APC_STEPS of a ramp to target (smooth start and end). Ramping down runs the
// steps backwards
#define GD88_APC_STEPS		180u
#define GD88_APC_STEP_US	4u
uint16_t gd88_apc_level(uint16_t target, uint16_t step);
// An FD6818-family main chip's PA gain (0..15) at hz: the page's byte for the calibration point at or below hz (a step
// at each point, no interpolation), clamped to GD88_MAIN_PA_MAX; that top without a page
#define GD88_MAIN_PA_MAX	15u
uint8_t gd88_cal_main_pa(uint32_t hz);
// Squelch open threshold for level 0..9, in dB below 0 dBm at the main chip (bk4819_squelch_rssi(-v, 2))
uint8_t gd88_cal_squelch_db(uint32_t hz, uint8_t level);
// The signal strength at the antenna from the main chip's RSSI: the front end's gain taken out
int16_t gd88_rssi_antenna_dbm(int16_t chip_dbm);
// An FD6818-family main chip's readings as a noise value on the squelch's scale (radio_squelch.h). Its noise reading
// spans too little for the noise levels, so a level opens on RSSI (0x67) at or above that level's calibrated
// threshold (9 - gd88_cal_squelch_db dBm, in 0x67's 0.5 dB steps), and only while noise (0x65) and glitch (0x6A)
// stay under their limits; else 0x7F. The value is just under the highest level met, so a level holds down to the one
// below it, and level 1 down to 3 dB under its own. wide: 25 kHz
uint8_t gd88_fd_squelch_noise(uint32_t hz, uint16_t r67, uint16_t r65, uint16_t r6a, bool wide);
// The page's items at 0x602 (4 bytes), 0x606, 0x607 (1 each), 0x608 and 0x60B (3 each): both bench radios have them
// unwritten (0xFF), so they aren't used
#define GD88_CAL_OFF_EXTRA	0x602u

// DMR keying: the shortest lead that has the PA up for the first symbol. From the RF TX interrupt to
// the PA within 1 dB: A's task wake, B's edge, its 50 us and the page's TX-on delay, PA select, 200 us, supply, the ramp
#define GD88_DMR_PA_UP_US	2400u
static inline uint8_t gd88_dmr_rf_tx_lead(uint16_t on_us)
{
	return hrc_rfburst_lead(GD88_DMR_PA_UP_US + on_us);
}
// A's bursts by the key-up rule (radio/pa_keyup.h): B steps the drive at the rule's points instead of ramping it. The
// ramp took 0.75-0.85 ms, so the drive started that long before the PA was up; the rest of the
// 2.4 ms is the sequence before it: A's TX line edge, B's wake on it, its 50 us, PA select, 200 us, supply, with room.
// The lead for a key-up whose first point is first_us before the first symbol: the same 2.4 ms at GD88_DMR_DRIVE_US
#define GD88_DMR_DRIVE_US	800u
#define GD88_DMR_SEQ_US		(GD88_DMR_PA_UP_US - GD88_DMR_DRIVE_US)
static inline uint8_t gd88_dmr_key_rf_tx_lead(uint16_t first_us, uint16_t on_us)
{
	return hrc_rfburst_lead(GD88_DMR_SEQ_US + (uint32_t)on_us + first_us);
}
// B's own transmitter (an SFR's repeat): the sequence runs one step after the other on B, its chip tuned first, where
// on A's bursts the tune and B's PA sequence overlap. With A's lead the first four symbols of every burst were lost
#define GD88_DMR_OWN_PA_UP_US	(GD88_DMR_PA_UP_US + 900u)
static inline uint8_t gd88_dmr_own_rf_tx_lead(uint16_t on_us)
{
	return hrc_rfburst_lead(GD88_DMR_OWN_PA_UP_US + on_us);
}
// The ramp down starts with the burst's last symbol, with no page TX-off delay: that delay held the carrier 0.75 ms
// past the data. A's TX line falls this long before the last symbol's end (hrc_rfburst_board_t.off_ahead_us). B
// takes the edge at once: with 150 us the VHF carrier was 4.9 dB down at the symbol's end (UHF 0.4 dB)
#define GD88_DMR_OFF_AHEAD_US	0u

#endif
