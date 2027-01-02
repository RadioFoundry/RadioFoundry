// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// BK48xx register map engine, for the BK4819, BK4829 and every chip that shares their register map, independent of
// the board (docs/spec/rf-bk48xx.md). Each chip part owns its immutable sequences (bk48xx_chip_t in
// rf/bk4819/bk4819_setup.h, rf/bk4829/bk4829_setup.h). A board supplies a const bk48xx_setup_t pointing to the chip
// and setting only the radio-specific tuning it overrides (0 / NULL = chip default).
//
// The chip has a three-wire serial port; the board gives the driver its register bus (rf/rfbus/rfbus.h, rfbus_3w_t),
// whose frames run inside the board's critical section so that the modem interrupts (DMR per-burst RX/TX switching)
// can use the same port.
#ifndef BK48XX_H
#define BK48XX_H

#include <stdint.h>
#include <stdbool.h>
#include "rf/bk48xx/bk48xx_io.h"
#include "config.h"

// Where squelch levels 1, 5 and 9 open on the noise reading (0x65 bits 7:0) under one receive filter width: each opens
// on a reading under its value (bk48xx_noise_dev). l1 0: none
typedef struct {
	uint8_t l1, l5, l9;
} bk48xx_sq_cal_t;
// One row of a board's receive band table: from this frequency up, FM and DMR receive take this 0x13 word. The noise
// reading reads lower at the weak-signal filter width (weak_rssi set) than at the normal one, so each has its own
// calibration
typedef struct {
	uint16_t mhz;
	uint16_t word;
	bk48xx_sq_cal_t weak, normal;
} bk48xx_rx_band_t;

// Immutable per-chip sequences and defaults, owned by the chip driver (packed for minimal const flash)
typedef struct {
	const bk48xx_regval_t *init;		// power-on table, the soft reset first
	const bk48xx_regval_t *post_init;	// after init: receiver parked, AF muted
	const bk48xx_regval_t *fm;		// Enter FM
	const bk48xx_regval_t *dmr;		// Enter DMR; NULL where the chip has no DMR table
	const bk48xx_regval_t *rx;		// from idle into RX, the last write sets 0x30
	const bk48xx_regval_t *tx;		// from idle into TX
	const bk48xx_regval_t *fm_tx_prepare;	// before the switch to TX, FM only
	// DMR per-burst switch straight from the other state, no idle on the way and no bandwidth write; NULL = idle, then
	// rx / tx (the default)
	const bk48xx_regval_t *burst_rx;
	const bk48xx_regval_t *burst_tx;
	// Default P25/NXDN session words (BK48XX_AIR_WORDS at most, not 0x30 or 0x43) and AM entry order
	const bk48xx_regval_t *air;
	const bk48xx_regval_t *am;
	// Band words for a frequency in 10 Hz units: *r1a == 0 leaves 0x1A alone; false writes neither. NULL = none
	bool (*band_words)(uint32_t freq_10hz, uint16_t *r1a, uint16_t *r40);
	uint32_t park_10hz;			// where post_init leaves the synthesizer, 0 if it doesn't tune
	uint16_t bw_fm_25k, bw_fm_12k5, bw_dmr;	// 0x43 values
	uint16_t bw_c4fm, bw_air;		// default 0x43 in P25 Phase 1 / other air sessions (0 = bw_dmr)
	uint16_t dc_air, dc_dmr;		// 0x7E in an air session and back in DMR (0x7E bits 10:6 don't read back)
	uint16_t idle;				// 0x30 idle, 0x0000 on most
	// bk48xx_rx_sleep's 0x37 words: asleep in FM, asleep in DMR, awake. 0 = the default's (0x1D11, 0x1D00, then
	// 0x1F1F and 0x1F0F)
	uint16_t sleep_fm, sleep_dmr, sleep_wake;
	uint16_t r40_tx;			// FM transmit 0x40: this plus the band's calibration byte (bk48xx_fm_tx_cal)
	uint8_t init_n, post_init_n, fm_n, dmr_n, rx_n, tx_n, fm_tx_prepare_n;
	uint8_t burst_rx_n, burst_tx_n, air_n, am_n;
} bk48xx_chip_t;

// Board configuration for a BK48xx chip: points to the chip's defaults and overrides only what this radio needs
// (0 / NULL keeps the chip default). Lives in const flash; bk48xx_t holds only a pointer to it.
typedef struct {
	const bk48xx_chip_t *chip;		// chip sequences & defaults (required)
	// Receive gain (0x13) and squelch calibration by frequency, rows rising, the first from 0; NULL = none
	const bk48xx_rx_band_t *rx_band;
	// P25 / NXDN session receive words (BK48XX_AIR_WORDS at most); NULL = chip->air (unless no_air is true)
	const bk48xx_regval_t *air;
	// bk48xx_set_am's entry writes in order (0x47, 0x13, 0x4A); NULL = chip->am, else engine default order
	const bk48xx_regval_t *am;
	// Extra writes appended after chip->fm or chip->dmr (e.g. per-mode AFC word); NULL = none
	const bk48xx_regval_t *fm_extra;
	const bk48xx_regval_t *dmr_extra;
	// Per-mode semantic register overrides (0 = keep chip table's value; never replaces an opening 0x47 = 0 mute)
	uint16_t fm_af;				// 0x47 in FM
	uint16_t dmr_af;			// 0x47 in DMR
	uint16_t dmr_vol;			// 0x48 in DMR (AF level into the modem)
	uint16_t dmr_dc;			// 0x7E in DMR (AGC / TX DC filter)
	uint16_t bw_c4fm, bw_air;		// 0x43 in P25 Phase 1 / other air sessions (0 = chip default)
	uint8_t rx_band_n;
	uint8_t air_n;
	uint8_t am_n;
	uint8_t fm_extra_n;
	uint8_t dmr_extra_n;
	bool no_air;				// true = write no air words even if chip->air is non-NULL
} bk48xx_setup_t;

// Pairs a register 0x00 chip ID with its board set-up for bk48xx_detect_id
typedef struct {
	uint16_t id;
	const bk48xx_setup_t *setup;
} bk48xx_part_t;

// The AM receiver's gain loop (bk48xx_am_status): an index into the 0x13 gain table, the hold before the gain goes up
// again, and the last 0x67 reading
typedef struct {
	uint8_t idx;
	uint8_t hold;
	uint16_t prev;
} bk48xx_agc_t;

// What the modem receives in DMR mode: DMR, or a P25 or NXDN session on the same set-up
typedef enum { BK48XX_AIR_OFF, BK48XX_AIR_C4FM, BK48XX_AIR_OTHER } bk48xx_air_t;
#define BK48XX_AIR_WORDS	5u

typedef struct {
	rfbus_t *bus;
	const bk48xx_setup_t *setup;
	uint32_t freq_10hz;	// last frequency written, 10 Hz units (0 = none)
	uint16_t bw_reg;	// last 0x43 value
	uint16_t state;		// last 0x30 value
	uint16_t r24;		// 0x24 as it was before FM transmit cleared it, written back at the next RX state
#if CONFIG_AIR
	uint16_t air_saved[BK48XX_AIR_WORDS];	// the set-up's air words' registers before it
#endif
#if CONFIG_AM_RX
	uint16_t r13, r4a;	// 0x13 and 0x4A as they were before AM, written back when AM ends
	bk48xx_agc_t agc;
	uint8_t am_noise_off;	// bk48xx_am_noise's offset, from the set-up's 0x4F
	bool am;		// the AM set-up is on (bk48xx_set_am)
#endif
#if CONFIG_AIR
	uint8_t air;		// bk48xx_air_t in force
#endif
	bool tx_muted;		// bk48xx_tx_audio(false) last: the state mute keys every TX muted
	bool r24_held;		// 0x24 is cleared and r24 holds the receive word
} bk48xx_t;

// The default 0x43 bandwidths; bk48xx_chip_t holds each chip's
#define BK48XX_BW_FM_25K	0x3028u
#define BK48XX_BW_FM_12K5	0x4008u
#define BK48XX_BW_DMR		0x4048u
// AM: the narrowest receive filter (firlpf_bw 14:12 = 0, about 1.7 kHz; weak-signal bandwidth 0; narrow, bit 5 = 0)
#define BK48XX_BW_AM		0x0048u

// 0x47 AF output words. Bits 11:8 pick the demodulator whose audio the output carries: type 1 is FM, type 7 is AM
#define BK48XX_AF_FM		0x0140u
#define BK48XX_AF_AM		0x6740u
#define BK48XX_AF_TYPE		0x0F00u	// bits 11:8; 0 = no demodulator on the output (muted)
#define BK48XX_GAIN_AM_FULL	0x03FFu
#define BK48XX_AM_4A		0x5450u

typedef enum { BK48XX_MODE_FM, BK48XX_MODE_DMR } bk48xx_mode_t;

// --- Pure helpers (register-level helpers are in bk48xx_io.h) ---

// The core's level 1, 5 and 9 lines (radio_squelch.h). A band with a squelch calibration maps the raw reading so its
// l1, l5 and l9 values land on those lines, straight between them and on past the ends, rounded down
#define BK48XX_NOISE_L1		64
#define BK48XX_NOISE_L5		52
#define BK48XX_NOISE_L9		40
// The noise for the core's squelch at the tuned frequency, from 0x65 and 0x0C: the band's calibration for the filter
// width in use in FM and DMR receive, bk48xx_noise where there is none and in AM
uint8_t bk48xx_noise_dev(const bk48xx_t *dev, uint16_t r65, uint16_t r0c);
// The mapping itself, for a calibration with l1 > l5 > l9
uint8_t bk48xx_noise_map(bk48xx_sq_cal_t cal, uint8_t raw);

static inline const bk48xx_chip_t *bk48xx_chip(const bk48xx_t *dev) { return dev->setup->chip; }

// --- Register access (one frame each, inside the critical section) ---

void bk48xx_attach_setup(bk48xx_t *dev, rfbus_t *bus, const bk48xx_setup_t *setup);
void bk48xx_write(bk48xx_t *dev, uint8_t reg, uint16_t val);
uint16_t bk48xx_read(bk48xx_t *dev, uint8_t reg);
// The debug link's CHIP_REG (board_t.chip_reg) for a board whose chip 0 is this chip: page 0, registers 0x00-0x7F.
// Straight on the bus: the driver's copies of the state and bandwidth words don't follow a write, and its next set-up
// overwrites it. False: another chip or page, out of range, or not attached yet
bool bk48xx_chip_reg(bk48xx_t *dev, uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write);
// RSSI (0x67), noise (0x65) and sub-audio status (0x0C), in that order
void bk48xx_status(bk48xx_t *dev, uint16_t *r67, uint16_t *r65, uint16_t *r0c);
// The AF output level word (0x48)
void bk48xx_set_volume(bk48xx_t *dev, uint16_t word);
// 0x7D: bits 12:8 the receive digital gain, the low byte the analog microphone step
void bk48xx_set_rx_gain_mic(bk48xx_t *dev, uint16_t word);
// GPIO 5 as an output function (0..15): 0x33 bits 9 and 1 cleared, 0x34 bits 7:4 = fn, each read and written back
void bk48xx_gpio5_function(bk48xx_t *dev, uint8_t fn);

// --- Sequences ---

// Power-on table, then the post-init writes (receiver parked, AF muted). Task level
void bk48xx_init(bk48xx_t *dev);
// The FM or DMR register set. Leaves the chip in RX. DMR also turns the sub-audio off (bk48xx_set_rx_tone NONE)
void bk48xx_set_mode(bk48xx_t *dev, bk48xx_mode_t mode);
// Mute (0x30 = idle), band select, frequency. The state stays idle: set_state next
void bk48xx_set_freq(bk48xx_t *dev, uint32_t hz);
// The frequency words alone (0x38, 0x39), in whatever state the chip is in
void bk48xx_write_freq(bk48xx_t *dev, uint32_t hz);
void bk48xx_set_bandwidth(bk48xx_t *dev, uint16_t bw_reg);
// The set-up's receive words for a session (after bk48xx_set_mode(DMR)), or the DMR table's back. The caller writes
// 0x43 (bk48xx_dmr_bw). bk48xx_set_mode ends it first
void bk48xx_set_air(bk48xx_t *dev, bk48xx_air_t air);
// 0x43 for DMR mode receive with the session in force. Transmit keeps the chip's bw_dmr
uint16_t bk48xx_dmr_bw(const bk48xx_t *dev);
// The receive band row for a frequency in 10 Hz units, or NULL when the set-up has no table
const bk48xx_rx_band_t *bk48xx_rx_band(const bk48xx_setup_t *v, uint32_t freq_10hz);
// The receive 0x13 gain word for a frequency in 10 Hz units; false when the set-up has no table
bool bk48xx_rx_gain_word(const bk48xx_setup_t *v, uint32_t freq_10hz, uint16_t *word);
// Poll 0x0C bit 9 until the synthesizer stays locked (BK48XX_LOCK_READS consecutive reads, 1 ms apart), or timeout_ms
// elapses
#define BK48XX_LOCK_READS	3u
#define BK48XX_DETECT_RETRY	3u	// earlier set-up's retry wait, times timeout_ms
bool bk48xx_pll_locked(bk48xx_t *dev, uint32_t timeout_ms);
// Try each set-up in order (attach, init, FM, tune to hz, RX) and return the index of the first whose synthesizer
// locks within timeout_ms (an earlier set-up gets a longer retry before a later one is taken). None locked: leaves
// set-up 0 attached and initialized in FM, returns n
uint8_t bk48xx_detect(bk48xx_t *dev, rfbus_t *bus, const bk48xx_setup_t *const *v, uint8_t n, uint32_t hz,
		      uint32_t timeout_ms);
// Pick the set-up for register 0x00 id from parts[0..n-1] and check that its synthesizer locks on hz within
// timeout_ms; return its index. An idle bus (0x0000 or 0xFFFF) falls back to bk48xx_detect(). An unlisted id, or one
// whose set-up doesn't lock, leaves parts[0] attached and initialized in FM and returns n
uint8_t bk48xx_detect_id(bk48xx_t *dev, rfbus_t *bus, uint16_t id, const bk48xx_part_t *parts, uint8_t n,
			 uint32_t hz, uint32_t timeout_ms);
// Always through idle between RX and TX
void bk48xx_set_state(bk48xx_t *dev, uint16_t state);
// Before TX in FM: the chip's fm_tx_prepare table, plus 0x24 = 0 (saved and restored at the next RX state)
void bk48xx_fm_tx_prepare(bk48xx_t *dev);
// The band's FM transmit 0x40 calibration word: chip->r40_tx + cal
void bk48xx_fm_tx_cal(bk48xx_t *dev, uint8_t cal);
// Transmit audio (0x50 bit 15, or the TX state's microphone ADC bit): muted in DMR so the microphone path doesn't leak
// onto the modem's 4FSK, unmuted for FM voice
#define BK48XX_MUTE_TX_AUDIO	0u
#define BK48XX_MUTE_STATE	1u
extern volatile uint8_t bk48xx_mute_method;
void bk48xx_tx_audio(bk48xx_t *dev, bool on);
// Transmit CTCSS in Hz x 10 (0 = off): 0x07 rounded, 0x51 = 0x9045
void bk48xx_set_tx_ctcss(bk48xx_t *dev, uint16_t hz_x10);
// Receive sub-audio: CTCSS (value = Hz x 10), DCS normal or inverted (value = 9-bit code), or off
void bk48xx_set_rx_tone(bk48xx_t *dev, bk48xx_tone_t type, uint16_t value);
bool bk48xx_rx_tone_ok(bk48xx_t *dev, bk48xx_tone_t type);
// A 9-bit DCS code's word in 0x08: the low 12 bits, then the high 12 marked by bit 15
void bk48xx_dcs_code(bk48xx_t *dev, uint16_t code);
#if CONFIG_AM_RX
void bk48xx_set_am(bk48xx_t *dev, bool am);
bool bk48xx_am_status(bk48xx_t *dev, uint16_t r65, uint16_t r67, int16_t *rssi_dbm, uint8_t *noise);
#endif
// FM receive's AF output off (bits 11:8 cleared) or back on (BK48XX_AF_FM, or BK48XX_AF_AM in AM)
void bk48xx_af_mute(bk48xx_t *dev, bool mute);
static inline bool bk48xx_am_on(const bk48xx_t *dev)
{
#if CONFIG_AM_RX
	return dev->am;
#else
	(void)dev;
	return false;
#endif
}

// --- AM gain loop and squelch (pure) ---

#define BK48XX_AGC_TARGET	142u
#define BK48XX_AGC_HOLD		30u
void bk48xx_agc_reset(bk48xx_agc_t *a);
bool bk48xx_agc_step(bk48xx_agc_t *a, uint16_t r67);
uint16_t bk48xx_agc_word(const bk48xx_agc_t *a);
uint8_t bk48xx_agc_atten_db(const bk48xx_agc_t *a);
#define BK48XX_SQL_OPEN_L1	64u
static inline uint8_t bk48xx_am_noise_offset(uint16_t r4f)
{
	uint8_t th = (uint8_t)(r4f & 0x7Fu);
	return th < BK48XX_SQL_OPEN_L1 ? (uint8_t)(BK48XX_SQL_OPEN_L1 - th) : 0u;
}
static inline uint8_t bk48xx_am_noise(uint16_t r65, uint8_t offset) { return bk48xx_noise_plus(r65, offset); }
// Receiver power saving: sleep = idle + low-power 0x37; wake = receive 0x37, state stays idle
void bk48xx_rx_sleep(bk48xx_t *dev, bool sleep, bk48xx_mode_t mode);
// From an interrupt: DMR per-burst RX/TX switch
void bk48xx_dmr_burst(bk48xx_t *dev, bool tx, uint16_t rx_bw);
// Split-channel DMR per-burst switch: retunes synthesizer first if hz changed
void bk48xx_dmr_burst_at(bk48xx_t *dev, bool tx, uint16_t rx_bw, uint32_t hz);

#endif
