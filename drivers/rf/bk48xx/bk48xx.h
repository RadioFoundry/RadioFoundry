// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// BK48xx register map engine, for the BK4819, BK4829 and every chip that shares their register map, independent of
// the board (docs/spec/rf-bk48xx.md). The sequences run from a set-up table set (bk48xx_setup_t): each chip part
// gives its own set-ups (rf/bk4819/bk4819_setup.h, rf/bk4829/bk4829_setup.h), so a radio that may carry either chip
// switches tables, not drivers. Register values are the ones measured to work on the radios.
//
// The chip has a three-wire serial port; the board gives the driver its register bus (rf/rfbus/rfbus.h, rfbus_3w_t),
// whose frames run inside the board's critical section so that the modem interrupts (DMR per-burst RX/TX switching)
// can use the same port.
#ifndef BK48XX_H
#define BK48XX_H

#include <stdint.h>
#include <stdbool.h>
#include "rf/rfbus/rfbus.h"
#include "config.h"


typedef rfbus_regval_t bk48xx_regval_t;

// Where squelch levels 1, 5 and 9 open on the noise reading (0x65 bits 7:0) under one receive filter width: each opens
// on a reading under its value (bk48xx_noise_dev). l1 0: none
typedef struct {
	uint8_t l1, l5, l9;
} bk48xx_sq_cal_t;
// One row of a set-up's receive band table: from this frequency up, FM and DMR receive take this 0x13 word. The noise
// reading reads lower at the weak-signal filter width (weak_rssi set) than at the normal one, so each has its own
// calibration
typedef struct {
	uint16_t mhz;
	uint16_t word;
	bk48xx_sq_cal_t weak, normal;
} bk48xx_rx_band_t;

// What differs between chip set-ups: the register tables, the 0x30 sequences and the band words. Each chip part
// defines its set-ups, and the board passes one to bk48xx_attach_setup
typedef struct {
	const bk48xx_regval_t *init;		// power-on table, the soft reset first
	uint16_t init_n;
	const bk48xx_regval_t *post_init;	// after init: receiver parked, AF muted
	uint16_t post_init_n;
	const bk48xx_regval_t *fm;		// Enter FM
	uint16_t fm_n;
	const bk48xx_regval_t *dmr;		// Enter DMR; NULL where the board has no DMR set-up yet
	uint16_t dmr_n;
	const bk48xx_regval_t *rx;		// from idle into RX, the last write sets 0x30
	uint16_t rx_n;
	const bk48xx_regval_t *tx;		// from idle into TX
	uint16_t tx_n;
	const bk48xx_regval_t *fm_tx_prepare;	// before the switch to TX, FM only
	uint16_t fm_tx_prepare_n;
	// DMR per-burst switch straight from the other state, no idle on the way and no bandwidth write; NULL = idle, then
	// rx / tx (the default)
	const bk48xx_regval_t *burst_rx;
	uint16_t burst_rx_n;
	const bk48xx_regval_t *burst_tx;
	uint16_t burst_tx_n;
	uint16_t bw_fm_25k, bw_fm_12k5, bw_dmr;	// 0x43 values
	uint16_t idle;				// 0x30 idle, 0x0000 on most
	uint32_t park_10hz;			// where post_init leaves the synthesizer, 0 if it doesn't tune
	// bk48xx_rx_sleep's 0x37 words: asleep in FM, asleep in DMR, awake. 0 = the default's (0x1D11, 0x1D00, then
	// 0x1F1F and 0x1F0F)
	uint16_t sleep_fm, sleep_dmr, sleep_wake;
	// Band words for a frequency in 10 Hz units: *r1a == 0 leaves 0x1A alone; false writes neither. NULL = none
	bool (*band_words)(uint32_t freq_10hz, uint16_t *r1a, uint16_t *r40);
	// bk48xx_set_am's entry writes in order (0x47, 0x13, 0x4A at their AM words); NULL = the default's order. A board
	// whose set-up B has no table has no AM worked out there
	const bk48xx_regval_t *am;
	uint16_t am_n;
	uint16_t r40_tx;			// FM transmit 0x40: this plus the band's calibration byte (bk48xx_fm_tx_cal)
	// Receive gain (0x13) and squelch calibration by frequency, rows rising, the first from 0; NULL = the tables' own
	// word everywhere and bk48xx_noise
	const bk48xx_rx_band_t *rx_band;
	uint8_t rx_band_n;
	// Receive in a P25 or NXDN session (bk48xx_set_air): 0x43 for P25 Phase 1 (C4FM) and for the others, 0 = bw_dmr,
	// and the words that replace the DMR table's while it lasts (BK48XX_AIR_WORDS at most, not 0x30 or 0x43)
	uint16_t bw_c4fm, bw_air;
	const bk48xx_regval_t *air;
	uint8_t air_n;
	// 0x7E in such a session and after it, for a set-up that hasn't it in those words: it doesn't read back as written,
	// so the word saved before the session isn't the DMR table's. 0 = left alone
	uint16_t dc_air, dc_dmr;
} bk48xx_setup_t;

// The set-ups are in rf/bk4819/bk4819_setup.h and rf/bk4829/bk4829_setup.h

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
	bool tx_muted;		// bk48xx_tx_audio(false) last: the state mute keys every TX muted
	uint16_t r24;		// 0x24 as it was before FM transmit cleared it, written back at the next RX state
	bool r24_held;		// 0x24 is cleared and r24 holds the receive word
#if CONFIG_AIR
	uint8_t air;		// bk48xx_air_t in force
	uint16_t air_saved[BK48XX_AIR_WORDS];	// the set-up's air words' registers before it
#endif
#if CONFIG_AM_RX
	bool am;		// the AM set-up is on (bk48xx_set_am)
	uint8_t am_noise_off;	// bk48xx_am_noise's offset, from the set-up's 0x4F
	uint16_t r13, r4a;	// 0x13 and 0x4A as they were before AM, written back when AM ends
	bk48xx_agc_t agc;
#endif
} bk48xx_t;

// Registers with a known meaning
#define BK48XX_REG_CTCSS_FREQ	0x07
#define BK48XX_REG_DCS_CODE	0x08	// DCS word, low then high 12 bits (bit 15 marks the high half)
#define BK48XX_REG_CSS_STATUS	0x0C	// b10 CTCSS, b14 DCS normal, b15 DCS inverted detected; b9 synthesizer locked
#define BK48XX_CSS_PLL_LOCK	0x0200u
#define BK48XX_CSS_WEAK		0x0080u	// weak_rssi: the receive filter is at its weak-signal width (0x43 bits 11:9)
#define BK48XX_REG_BAND_A	0x1A
#define BK48XX_REG_STATE	0x30
// Receiver gain: the set-up sets it in FM and DMR; in AM the gain loop uses its table (bk48xx_am_status).
#define BK48XX_REG_GAIN		0x13
#define BK48XX_REG_POWER	0x37	// block enables: 0x1F0F receive, 0x1D11 / 0x1D00 receiver asleep (FM / DMR)
#define BK48XX_REG_FREQ_LO	0x38	// 10 Hz units, low 16 bits
#define BK48XX_REG_FREQ_HI	0x39
#define BK48XX_REG_DEC_IN	0x24	// the chip's tone decoders' input selects; 0 while transmitting FM, back at RX
#define BK48XX_REG_BAND_B	0x40
#define BK48XX_REG_BANDWIDTH	0x43
#define BK48XX_REG_AF		0x47	// AF output: 0x6042 = muted in FM, BK48XX_AF_FM / BK48XX_AF_AM below
#define BK48XX_REG_VOLUME	0x48
#define BK48XX_REG_AM_4A	0x4A	// BK48XX_AM_4A in AM, else the set-up's init word (if any); meaning not known
#define BK48XX_REG_AFC		0x73
#define BK48XX_REG_DC_FILTER	0x7E	// the DC filters; bits 10:6 don't read back as written (hardware-dm32.md 8.2)
#define BK48XX_AFC_OFF		0x0010u	// 0x73 bit 4: the AFC off
#define BK48XX_REG_SQ_NOISE	0x4F	// squelch noise thresholds: noise_sq_th_out 14:8, noise_sq_th_in 6:0 (squelch)
#define BK48XX_REG_TX_AUDIO	0x50	// TX audio: b15 mute, b9:0 the limit (bk48xx_tx_audio)
#define BK48XX_REG_SUBAUDIO	0x51
#define BK48XX_REG_CSS_THRESH	0x52
#define BK48XX_REG_NOISE	0x65
#define BK48XX_REG_RSSI		0x67
#define BK48XX_REG_GLITCH	0x6A	// glitch count, low byte (bk48xx_sql_carrier)
#define BK48XX_REG_TONE1	0x71

// 0x30 states: always through idle between RX and TX (8.3). RX and TX are requests to bk48xx_set_state: the set-up's
// sequence ends in these words but may write more before them. dev->state holds the last word written
#define BK48XX_STATE_IDLE	0x0000u
#define BK48XX_STATE_RX		0xBFF1u
#define BK48XX_STATE_TX		0xC1FEu
// The default 0x43 bandwidths; bk48xx_setup_t holds each board's
#define BK48XX_BW_FM_25K	0x3028u
#define BK48XX_BW_FM_12K5	0x4008u
#define BK48XX_BW_DMR		0x4048u
// AM: the narrowest receive filter (firlpf_bw 14:12 = 0, about 1.7 kHz; weak-signal bandwidth 0; narrow, bit 5 = 0)
#define BK48XX_BW_AM		0x0048u

// 0x47 AF output words. Bits 11:8 pick the demodulator whose audio the output carries, as on the BK4819 class of chips
// (docs/spec/airband-and-broadcast.md 3.3): type 1 is FM, type 7 is AM. BK48XX_AF_FM is the word the FM and DMR tables
// write (checked on the radio). BK48XX_AF_AM is the radio's own air band word (hardware-dm32.md 8.7)
#define BK48XX_AF_FM		0x0140u
#define BK48XX_AF_AM		0x6740u
#define BK48XX_AF_TYPE		0x0F00u	// bits 11:8; 0 = no demodulator on the output (muted)
// The rest of the radio's own AM set-up (hardware-dm32.md 8.7): 0x13 at full gain (the top of the gain loop's table)
// and 0x4A
#define BK48XX_GAIN_AM_FULL	0x03FFu
#define BK48XX_AM_4A		0x5450u

typedef enum { BK48XX_MODE_FM, BK48XX_MODE_DMR } bk48xx_mode_t;
typedef enum { BK48XX_TONE_NONE, BK48XX_TONE_CTCSS, BK48XX_TONE_DCS, BK48XX_TONE_DCS_INV } bk48xx_tone_t;

// --- Pure helpers ---

// CTCSS frequency register: subaudio_ctcss_word(), rounded (the old port truncated the tone to whole tens of Hz first,
// hardware-dm32.md 16 #3)
// Whether a 0x0C reading shows the tone the receiver was set up for (none: always true)
bool bk48xx_tone_found(uint16_t r0c, bk48xx_tone_t type);
// RSSI raw value from reg 0x67 (bits 8:0, halved: 1 dB steps)
static inline uint16_t bk48xx_rssi_raw(uint16_t r67) { return (uint16_t)((r67 & 0x1FFu) >> 1); }
// RSSI in dBm: reg 0x67 bits 8:0 / 2 - 160 (reg 0x2C's external LNA gain is already taken off by the chip)
static inline int16_t bk48xx_rssi_dbm(uint16_t r67) { return (int16_t)((int16_t)bk48xx_rssi_raw(r67) - 160); }
// A board corrects it by frequency (rf/rssi_cal): the formula above reads 20-40 dB high behind a radio's front end
// Noise for the core's squelch (hal_radio_t status, larger = more noise): reg 0x65 bits 7:0 plus an offset. Without a
// signal the raw value reads 43-63 (UHF 43-51 on most channels, VHF and 420 MHz 57-63), and a strong carrier reads 8
// (on the SDR bench). The core's levels open below 64 (loosest) down to 40 (tightest), so the raw floor
// sits inside that range and every level opens on noise. The offset lifts the floor above 64 and keeps a strong
// carrier at 33
#define BK48XX_NOISE_OFFSET	25u
// Reg 0x65 bits 7:0 plus offset, capped at 255 (FM and AM differ only in the offset)
static inline uint8_t bk48xx_noise_plus(uint16_t r65, uint8_t offset)
{
	uint16_t n = (uint16_t)((r65 & 0xFFu) + offset);
	return n > 255u ? 255u : (uint8_t)n;
}
static inline uint8_t bk48xx_noise(uint16_t r65) { return bk48xx_noise_plus(r65, BK48XX_NOISE_OFFSET); }
// The core's level 1, 5 and 9 lines (radio_squelch.h). A band with a squelch calibration maps the raw reading so its
// l1, l5 and l9 values land on those lines, straight between them and on past the ends, rounded down: a level opens
// exactly on a reading under the straight line, so no rounding merges two levels
#define BK48XX_NOISE_L1		64
#define BK48XX_NOISE_L5		52
#define BK48XX_NOISE_L9		40
// The noise for the core's squelch at the tuned frequency, from 0x65 and 0x0C: the band's calibration for the filter
// width in use in FM and DMR receive, bk48xx_noise where there is none and in AM
uint8_t bk48xx_noise_dev(const bk48xx_t *dev, uint16_t r65, uint16_t r0c);
// The mapping itself, for a calibration with l1 > l5 > l9
uint8_t bk48xx_noise_map(bk48xx_sq_cal_t cal, uint8_t raw);
// The chip's own carrier limits for a squelch that opens on signal strength: the glitch count (0x6A low byte) at most
// 140 on a 12.5 kHz or digital channel, 120 on a 25 kHz one, and the noise (0x65 low byte) at most
// 82.5 - 0.38 x the RSSI raw value (0x67 bits 8:0), capped at 45 and floored at 41 (narrow) or 39 (wide). False: no
// carrier, however strong the signal (docs/spec/hardware-db25d.md, squelch)
bool bk48xx_sql_carrier(uint16_t r65, uint16_t r6a, uint16_t r67, bool wide);

// --- Register access (one frame each, inside the critical section) ---

void bk48xx_attach_setup(bk48xx_t *dev, rfbus_t *bus, const bk48xx_setup_t *setup);
void bk48xx_write(bk48xx_t *dev, uint8_t reg, uint16_t val);
uint16_t bk48xx_read(bk48xx_t *dev, uint8_t reg);
// The debug link's CHIP_REG (board_t.chip_reg) for a board whose chip 0 is this FD6818: page 0, registers 0x00-0x7F.
// Straight on the bus: the driver's copies of the state and bandwidth words don't follow a write, and its next set-up
// overwrites it. False: another chip or page, out of range, or not attached yet
bool bk48xx_chip_reg(bk48xx_t *dev, uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write);
// The status words every BK48xx-map and FD6818 main reads at the same address: RSSI 0x67, then noise 0x65
static inline void bk48xx_read_status(rfbus_t *bus, uint16_t *r67, uint16_t *r65)
{
	*r67 = rfbus_read(bus, 0x67);
	*r65 = rfbus_read(bus, 0x65);
}
// The glitch count word (0x6A), the same address on the FD6818
static inline uint16_t bk48xx_read_glitch(rfbus_t *bus) { return rfbus_read(bus, BK48XX_REG_GLITCH); }
// RSSI (0x67), noise (0x65) and sub-audio status (0x0C), in that order
void bk48xx_status(bk48xx_t *dev, uint16_t *r67, uint16_t *r65, uint16_t *r0c);
// The AF output level word (0x48)
void bk48xx_set_volume(bk48xx_t *dev, uint16_t word);
// 0x7D: bits 12:8 the receive digital gain, the low byte the analog microphone step
void bk48xx_set_rx_gain_mic(bk48xx_t *dev, uint16_t word);
// GPIO 5 as an output function (0..15): 0x33 bits 9 and 1 cleared, 0x34 bits 7:4 = fn, each read and written back
void bk48xx_gpio5_function(bk48xx_t *dev, uint8_t fn);

// --- Sequences ---

// Power-on table, then the post-init writes (receiver at 144.000 MHz, AF muted). Task level
void bk48xx_init(bk48xx_t *dev);
// The FM or DMR register set (8.2 "Enter FM" / "Enter DMR"). Leaves the chip in RX. DMR also turns the sub-audio
// off (bk48xx_set_rx_tone NONE)
void bk48xx_set_mode(bk48xx_t *dev, bk48xx_mode_t mode);
// Mute (0x30 = idle), band select, frequency (8.3 order). The state stays idle: set_state next
void bk48xx_set_freq(bk48xx_t *dev, uint32_t hz);
// The frequency words alone (0x38, 0x39), in whatever state the chip is in
void bk48xx_write_freq(bk48xx_t *dev, uint32_t hz);
void bk48xx_set_bandwidth(bk48xx_t *dev, uint16_t bw_reg);
// The set-up's receive words for a session (after bk48xx_set_mode(DMR)), or the DMR table's back. The caller writes
// 0x43 (bk48xx_dmr_bw). bk48xx_set_mode ends it first
void bk48xx_set_air(bk48xx_t *dev, bk48xx_air_t air);
// 0x43 for DMR mode receive with the session in force. Transmit keeps the set-up's bw_dmr
uint16_t bk48xx_dmr_bw(const bk48xx_t *dev);
// The set-up's receive gain word at hz (10 Hz units); false where it has no table. A pure function of the two
bool bk48xx_rx_gain_word(const bk48xx_setup_t *v, uint32_t freq_10hz, uint16_t *word);
// The set-up's band row at hz (10 Hz units); NULL where it has no table
const bk48xx_rx_band_t *bk48xx_rx_band(const bk48xx_setup_t *v, uint32_t freq_10hz);
void bk48xx_set_state(bk48xx_t *dev, uint16_t state);
// Polls 0x0C bit 9 for up to timeout_ms after a tune; true once the synthesizer is locked (BK48XX_LOCK_READS reads
// in a row, 1 ms apart)
#define BK48XX_LOCK_READS	3u
bool bk48xx_pll_locked(bk48xx_t *dev, uint32_t timeout_ms);
// Which of n set-ups (variants) the RF section takes: each attached in turn, tuned to hz in RX, the first whose
// synthesizer locks within timeout_ms. A later one can also lock a section an earlier one is right for, so when one
// after the first locks, the earlier ones are tried again with BK48XX_DETECT_RETRY times the wait. Returns the index,
// the chip left on that set-up in RX; n when none locks, the chip left on v[0] in FM receive
#define BK48XX_DETECT_RETRY	3u
uint8_t bk48xx_detect(bk48xx_t *dev, rfbus_t *bus, const bk48xx_setup_t *const *v, uint8_t n, uint32_t hz,
		      uint32_t timeout_ms);
// The set-up for the chip's ID (register 0x00, read by the caller): v[i] for ids[i], its synthesizer's lock checked
// at hz. An ID of 0x0000 or 0xFFFF (the chip didn't answer) falls back to bk48xx_detect over v. Returns the index, n
// for an ID not in ids or no lock, the chip then left on v[0] in FM receive
uint8_t bk48xx_detect_id(bk48xx_t *dev, rfbus_t *bus, uint16_t id, const uint16_t *ids, const bk48xx_setup_t *const *v,
			 uint8_t n, uint32_t hz, uint32_t timeout_ms);
// Analog TX preparation writes before switching to TX (the set-up's table, then 0x24 = 0; FM only). The next
// bk48xx_set_state(RX) puts 0x24 back, so the receive tone detector hears the demodulated audio again
void bk48xx_fm_tx_prepare(bk48xx_t *dev);
// FM transmit 0x40: the set-up's r40_tx plus the band's calibration byte, after bk48xx_fm_tx_prepare
void bk48xx_fm_tx_cal(bk48xx_t *dev, uint8_t cal);
// 0x50 TX audio: unmuted after each switch to TX (FM and every DMR burst), muted when the transmission ends
void bk48xx_tx_audio(bk48xx_t *dev, bool on);
// How bk48xx_tx_audio mutes: 0x50 bit 15 (the default), or in a TX state the microphone ADC off (0x30 = 0xC3FA: bit 2
// clear, AF DAC bit 9 set, as in the superhet set-up's tone transmit; 0x50 left on). A global so that the bench can
// compare the two on one image with a debug link memory write (CONFIG_DEBUG_MEM)
#define BK48XX_MUTE_TX_AUDIO	0u
#define BK48XX_MUTE_STATE	1u
extern volatile uint8_t bk48xx_mute_method;
// TX CTCSS from the FD6818 (hz_x10 = 0: sub-audio off)
void bk48xx_set_tx_ctcss(bk48xx_t *dev, uint16_t hz_x10);
// Sub-audio detect for receive: CTCSS (value = Hz x 10), DCS normal or inverted (value = the 9-bit code), or off.
// The chip detects on its own demodulated audio; the result is polled from 0x0C (bk48xx_rx_tone_ok). Bit 15 of 0x51
// also turns the chip's sub-audio transmitter on, so a radio that makes its tones elsewhere sets NONE before TX
void bk48xx_set_rx_tone(bk48xx_t *dev, bk48xx_tone_t type, uint16_t value);
bool bk48xx_rx_tone_ok(bk48xx_t *dev, bk48xx_tone_t type);
// A 9-bit DCS code's word in 0x08: the low 12 bits, then the high 12 marked by bit 15
void bk48xx_dcs_code(bk48xx_t *dev, uint16_t code);
#if CONFIG_AM_RX
// The air band AM set-up (true) or back to FM (false), the radio's own sequence (hardware-dm32.md 8.7). On: 0x47 to
// the AM output, 0x13 to full gain, 0x4A to its AM word (in the set-up's am order) and the gain loop reset. The caller
// tunes as for FM receive with BK48XX_BW_AM in 0x43, calls this on every FM-mode tune (am false outside the air band),
// and bk48xx_am_status on each status reading. Leaving AM restores 0x47 (FM output) and the saved 0x13 and 0x4A.
// Outside AM it writes nothing. bk48xx_set_mode ends AM first
void bk48xx_set_am(bk48xx_t *dev, bool am);
// In AM, one status reading (0x65, 0x67): rssi_dbm gets the gain the loop took off added back, noise the AM squelch
// value (bk48xx_am_noise), and the gain loop takes its step (writing 0x13 when the gain changes). Outside AM it changes
// nothing and returns false
bool bk48xx_am_status(bk48xx_t *dev, uint16_t r65, uint16_t r67, int16_t *rssi_dbm, uint8_t *noise);
#endif
// FM receive's AF output off (bits 11:8 cleared) or back on (BK48XX_AF_FM, or BK48XX_AF_AM in AM), for a board that
// keeps it muted while the speaker isn't playing receive audio. Not for DMR, whose tables write their own 0x47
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

// The gain loop keeps a signal's 0x67 reading just under BK48XX_AGC_TARGET: a reading (averaged with the one before)
// 1 to 9 dB above it takes the gain down one entry; 10 dB or more takes it down at once by the excess less 8 dB. A
// reading 6 dB or more below it raises the gain one entry per reading once BK48XX_AGC_HOLD readings have passed since
// the last cut or the last reading 6 dB under or above. A steady station settles 0-7 dB under the target (0x67
// 129-143); without the one-entry cut it sat 3-8 dB over, overdriving the AM demodulator (hardware-dm32.md 8.7).
// An empty channel reads up to about 8 dB over the target at full gain, so noise takes a few dB off; the squelch
// doesn't use 0x67 (bk48xx_am_noise)
#define BK48XX_AGC_TARGET	142u
#define BK48XX_AGC_HOLD		30u
void bk48xx_agc_reset(bk48xx_agc_t *a);
bool bk48xx_agc_step(bk48xx_agc_t *a, uint16_t r67);	// true: the 0x13 word changed
uint16_t bk48xx_agc_word(const bk48xx_agc_t *a);	// 0x13
uint8_t bk48xx_agc_atten_db(const bk48xx_agc_t *a);	// gain taken off, dB (0 = full gain)
// The core's squelch value in AM (radio_status_t.noise): the chip's noise indicator, as in FM, with its own offset. The
// chip's squelch is two thresholds: RSSI 0x67 over 0x78 and noise_sq (0x65 bits
// 7:0, 1 dB/step) under noise_sq_th_in (0x4F bits 6:0). In AM the gain loop holds 0x67 near its target with or without
// a signal, so the RSSI half passes on noise and only noise_sq tells a carrier from an empty channel (59-72 without a
// signal on the bench, lower as a carrier rises). The offset puts the core's level 1 (opens below
// BK48XX_SQL_OPEN_L1) at the chip's own noise_sq_th_in, as the board's tables set 0x4F; each level is 3 dB more
#define BK48XX_SQL_OPEN_L1	64u	// the core's level 1 (radio_sm.h RADIO_SQL_OPEN_L1)
static inline uint8_t bk48xx_am_noise_offset(uint16_t r4f)
{
	uint8_t th = (uint8_t)(r4f & 0x7Fu);
	return th < BK48XX_SQL_OPEN_L1 ? (uint8_t)(BK48XX_SQL_OPEN_L1 - th) : 0u;
}
static inline uint8_t bk48xx_am_noise(uint16_t r65, uint8_t offset) { return bk48xx_noise_plus(r65, offset); }
// Receiver power saving (8.8, the radio's own sequence): sleep = idle, then 0x37 to its low-power word (FM 0x1D11,
// DMR 0x1D00); wake = 0x37 back to the receive word (0x1F1F, then 0x1F0F) with the state still idle: the caller
// retunes and sets the RX state next (bk48xx_set_freq, bk48xx_set_state)
void bk48xx_rx_sleep(bk48xx_t *dev, bool sleep, bk48xx_mode_t mode);
// From an interrupt: idle then TX, or straight to RX with the bandwidth (DMR per-burst switching, 8.5); a set-up with
// burst tables writes only those
void bk48xx_dmr_burst(bk48xx_t *dev, bool tx, uint16_t rx_bw);
// The same switch for a split channel (RX and TX frequencies differ, a repeater or duplex hotspot): the synthesizer is
// retuned to hz first, so the receiver listens on the RX frequency between bursts and a burst goes out on the TX
// frequency. hz already tuned (simplex): no extra frames
void bk48xx_dmr_burst_at(bk48xx_t *dev, bool tx, uint16_t rx_bw, uint32_t hz);

#endif
