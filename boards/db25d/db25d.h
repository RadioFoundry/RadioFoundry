// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Internal interfaces between the DB25-D board files
#ifndef DB25D_H
#define DB25D_H

#include "radio/sql_rssi.h"

#include <stdint.h>
#include <stdbool.h>
#include "board.h"
#include "flash/nand_sectors/nand_sectors.h"
#include "dmr_rfburst_timing.h"

// Ops each board file provides
extern const hal_display_t db25d_display;
extern const hal_input_t db25d_input;
extern const hal_radio_t db25d_radio;
extern const hal_power_t db25d_power;
extern const hal_audio_t db25d_audio;	// radio_db25d.c: the platform's PCM audio and the amplifier hang

// Physical key bits returned by db25d_input.scan(): the front keys (matrix positions found on the radio,
// hardware-db25d.md 3.3) and the hand mic's 16 keys (3.4)
enum {
	KEY_P1, KEY_P2, KEY_P3, KEY_VOL, KEY_TONE, KEY_BE, KEY_ENC_PUSH,
	KEY_MIC_0, KEY_MIC_1, KEY_MIC_2, KEY_MIC_3, KEY_MIC_4, KEY_MIC_5, KEY_MIC_6, KEY_MIC_7, KEY_MIC_8, KEY_MIC_9,
	KEY_MIC_STAR, KEY_MIC_HASH, KEY_MIC_P4, KEY_MIC_P5, KEY_MIC_P6, KEY_MIC_P7,
	KEY_PTT,
	KEY_COUNT
};

// --- Radio (radio_db25d.c) ---
typedef struct {
	uint16_t main_id, lo_id;	// register 0 of each RF chip (0x4819 on the PRO)
	char variant[4];		// the batch code they give: "DBB", "D64", "D66", "D6T" (rfchip_db25d.c)
	uint16_t rssi_raw, noise_raw;	// main chip 0x67 / 0x65 from the last status poll
	uint16_t css_raw;		// and its sub-audio status, 0x0C
	uint32_t rf_writes;
	uint32_t hz;			// the tuned frequency
	uint16_t pa_low, pa_high;	// the PA drive a transmission there would use, after the drive scale (0: TX refused)
	bool transmitting;
} db25d_radio_diag_t;
void db25d_radio_diag(db25d_radio_diag_t *d);

// --- Factory calibration (calibration_db25d.c, hardware-db25d.md 6) ---
#define DB25D_CAL_LEN		0x800u
#define DB25D_CAL_POINTS	8u
#define DB25D_CAL_FLASH_ADDR	0x031FE000u	// the program-flash copy, memory-mapped
#define DB25D_CAL_NAND_ADDR	0x280000u	// the NAND copy (block 20)
typedef enum { DB25D_CAL_NONE, DB25D_CAL_FLASH, DB25D_CAL_NAND } db25d_cal_source_t;
// Which copy the stock rule picks: "TUNE" and the higher save counter. Either pointer may be NULL; only the first 8
// bytes are read
db25d_cal_source_t db25d_cal_choose(const uint8_t *flash_copy, const uint8_t *nand_copy);
// Reads NAND main-area bytes (db25d_nand_read_factory)
typedef bool (*db25d_cal_read_fn)(uint32_t addr, void *buf, uint32_t len);
// Copy the chosen page (DB25D_CAL_LEN bytes) into RAM. Either argument may be NULL. A NAND copy that wins on its header
// but can't be read whole gives way to the flash copy. False if neither copy is usable
bool db25d_cal_load(const uint8_t *flash_copy, db25d_cal_read_fn nand_read);
bool db25d_cal_valid(void);
db25d_cal_source_t db25d_cal_source(void);
uint32_t db25d_cal_counter(void);
// Per-frequency values, interpolated between the 8 points of the band. 0 when there's no page or the value isn't one
uint16_t db25d_cal_pa(uint32_t hz, bool high);		// DAC B at the top of the ramp
uint16_t db25d_cal_rx_tune(uint32_t hz);		// DAC A while receiving
uint8_t db25d_cal_mod(uint32_t hz);			// modcal for hrc7000_mod_bias_dc
uint8_t db25d_cal_pa_gain(uint32_t hz);			// 0..15, the FD6818 main chip's PA gain (15 without a page)
void db25d_cal_tx_delays(uint32_t hz, uint16_t *on_us, uint16_t *off_us);
uint8_t db25d_cal_tx_center(void);			// 128 without a page
// What a transmission at hz needs from the page. high = the stock's power level 1 (table 0x045), else the other table
// (0x056). drive_pct (1..100) scales the PA drive, for a cautious first test. False, with *p untouched: no page, no
// usable PA value for hz, or a bad percentage. The delays are 0 where the page has none
typedef struct {
	uint16_t pa;		// DAC B at the top of the ramp
	uint16_t on_us;		// after tuning, before the PA is selected
	uint16_t off_us;	// at TX end, before the ramp down
} db25d_tx_plan_t;
bool db25d_cal_tx_plan(uint32_t hz, bool high, uint8_t drive_pct, db25d_tx_plan_t *p);
// The PA ramp: DAC B at step 0..DB25D_APC_STEPS of a ramp to target (smooth start and end; the stock's shaping table
// isn't reproduced). Ramping down runs the steps backwards
#define DB25D_APC_STEPS		180u
#define DB25D_APC_STEP_US	4u
uint16_t db25d_apc_level(uint16_t target, uint16_t step);
// Squelch open threshold for level 0..9, in dB below 0 dBm at the main chip (bk4819_squelch_rssi(-v, 2))
uint8_t db25d_cal_squelch_db(uint32_t hz, uint8_t level);
// The open threshold in dBm at the main chip for levels 1..9, as radio_sql_rssi_levels takes them. False without a page
// or with entries that aren't thresholds
bool db25d_cal_squelch_open_dbm(uint32_t hz, bool fd6818, int16_t open_dbm[RADIO_SQUELCH_MAX]);
// The signal strength at the antenna from the main chip's RSSI at the IF: the front end's gain for hz's band taken out
int16_t db25d_rssi_antenna_dbm(uint32_t hz, int16_t chip_dbm);

// --- DMR burst timing (hardware-db25d.md 4.5; the arithmetic is platform/hrc7000/dmr_rfburst_timing.h) ---
// The PA's point (pa_us, the key-up rule's) comes after the TX on sequence: the main chip's tune and the LO off end
// up to DB25D_DMR_TUNE_US after the RF TX interrupt (the task's wake, 50 us, the RF bus writes), or at the page's
// TX-on delay if that is later, then 200 us to the TX supply. The lead has the sequence done by the PA's point, so the
// rule's points are on time; with the PA's point counted from the end of the sequence instead, a low level's boost
// came after its hold point and was lost. Measured: the sequence ends 1.33-1.42 ms after the interrupt (TX-on delay 0)
#define DB25D_DMR_SYMBOL_AFTER_LEAD_US	HRC_RFBURST_SYMBOL_AFTER_LEAD_US
#define DB25D_DMR_TUNE_US		1250u
#define DB25D_DMR_SUPPLY_US		200u
// The PA select this far ahead of the first drive (radio_db25d.c, db25d_burst_on)
#define DB25D_DMR_SELECT_US		30u
// The PA's point before the first symbol with no boost: the ramp (0.72 ms) and the loop have the PA within 1 dB
// 0.2 ms ahead of it at 1.8 W and up (4.5)
#define DB25D_DMR_PA_UP_US		1000u
// The VHF PA comes up faster (4.5)
#define DB25D_DMR_PA_UP_VHF_US		1250u
static inline uint8_t db25d_dmr_rf_tx_lead(uint16_t pa_us, uint16_t on_us)
{
	uint32_t seq = (on_us > DB25D_DMR_TUNE_US ? on_us : DB25D_DMR_TUNE_US) + DB25D_DMR_SUPPLY_US;
	return hrc_rfburst_lead((uint32_t)pa_us + seq);
}
static inline uint32_t db25d_dmr_off_at_us(uint8_t lead)
{
	return hrc_rfburst_off_at_us(lead);
}

// --- SPI NAND (nand_db25d.c, hardware-db25d.md 6.5) ---
// RadioFoundry's own block ranges, the only blocks it programs or erases (hardware-db25d.md 6.6): the ID database's
// (nand-blocks.md), 144 blocks, then the sector layer's 32 blocks (4 MB) ending 96 blocks below the end of the chip,
// above the factory data and below the factory scratch blocks at the top. Counted from the top, not from block 0: the
// radios are fitted with either a 1 Gbit NAND (1024 blocks) or a 2 Gbit one (2048), and a fixed first block that suits
// one is off the end of the other. The store works the first block out once the part is known
// (spi_nand_t.write_from_top): 1776-1919 and 1920-1951 on a 2 Gbit radio, 752-895 and 896-927 on a 1 Gbit one
#define DB25D_NAND_IDDB_BLOCKS		144u
#define DB25D_NAND_IDDB_LOGICAL		128u	// logical blocks: 16 MB, the rest spares for wear and bad blocks
#define DB25D_NAND_RFOUNDRY_FROM_TOP	128u	// the sector layer's first block, below the end of the chip
#define DB25D_NAND_FROM_TOP		(DB25D_NAND_RFOUNDRY_FROM_TOP + DB25D_NAND_IDDB_BLOCKS)	// the window's: 272
#define DB25D_NAND_RFOUNDRY_BLOCKS	32u
// The lock, the reads and the core's storage (board.flash = nand_store_flash, hardware-db25d.md 6.6) are the shared
// store's (drivers/flash/nand_store); this file sets the bus up and gives it the geometry and the map
#include "flash/nand_store/nand_store.h"
bool db25d_nand_init(void);
// Factory data at its logical NAND address: through the factory block map when block 0 holds one, else as given
bool db25d_nand_read_factory(uint32_t addr, void *buf, uint32_t len);
uint32_t db25d_nand_corrected(void);	// pages read with corrected bit errors
uint16_t db25d_nand_first_block(void);	// the ID database's first block, worked out from the part fitted (0 before init)

// --- Diagnostics (diag_db25d.c) ---
uint32_t db25d_input_raw(void);		// the last key scan before debouncing
// The mic connector's lines PTA9 and PTC11 as the 10 ms scan sees them: levels (bit 0 PTA9, bit 1 PTC11) and how many
// times each changed, to find out how the hand mic signals its keys
uint8_t db25d_mic_lines(uint16_t *a9_changes, uint16_t *c11_changes);
void db25d_mic_lines_reset(void);
uint32_t db25d_input_ptt_ignored(void);	// key scans with PTA9 low that the shared-line gate took for serial data
bool db25d_radio_transmitting(void);	// the radio is keyed (the shared PTT line's gate)
uint8_t db25d_input_ptt_armed(void);	// bit 0: PTA9, bit 1: PTC11 has idled high since power-on, so a low on it is a press (3.3)
// The hand mic's key held now (its key number, 0xFF for none; mic_db25d.c)
uint8_t db25d_mic_key(void);
// The hand mic's frames as the host UART receives them (miccap_db25d.c, CONFIG_DIAG builds)
void db25d_miccap_init(void);
void db25d_miccap_byte(uint8_t b, bool error, uint32_t now_us);
void db25d_miccap_arm(void);
uint8_t db25d_miccap_last(uint8_t *b, uint8_t max);
uint16_t db25d_miccap_count(void);
bool db25d_diag_line(uint8_t i, char *buf, uint8_t len);
void db25d_diag_reset(void);

#endif
