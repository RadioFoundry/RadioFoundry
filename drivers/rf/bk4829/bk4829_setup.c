// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// BK4829 set-ups for the bk48xx.h engine, "set-up B" in the hardware pages (docs/spec/hardware-dm1801pro.md 5,
// hardware-dm32.md 8.10): the RF sections whose synthesizer doesn't lock on set-up A's tables. 0x37 has bit 15 set,
// the 0x30 sequences an extra 0x0200 step and there is no band-word table. Three set-ups, which differ in the FM
// output gating, the DMR receive words and the air band entry; which board takes which is in its radio file. The
// 12.5 kHz word is the one hardware-dm1801pro.md 5.2 lists second
#include <stddef.h>
#include "bk4829_setup.h"

#define TBL_N(t)	(uint16_t)(sizeof(t) / sizeof((t)[0]))

// 5.3 power-on order; the 0x09 table that follows is the other HR_C7000 boards'
static const bk48xx_regval_t init_table[] = {
	{ 0x00, 0x8000 }, { 0x00, 0x0000 }, { 0x37, 0x9D1F }, { 0x13, 0x03DF }, { 0x12, 0x03DB }, { 0x11, 0x033A },
	{ 0x10, 0x0318 }, { 0x14, 0x0210 }, { 0x19, 0x1041 }, { 0x1C, 0x0422 }, { 0x1D, 0x2AAB }, { 0x1E, 0x4C58 },
	{ 0x1F, 0x165A }, { 0x25, 0x6DBA }, { 0x28, 0x0A40 }, { 0x29, 0xAA00 }, { 0x2A, 0x6600 }, { 0x2C, 0x0022 },
	{ 0x2F, 0x9890 }, { 0x3A, 0x9A7C }, { 0x3E, 0x94C6 }, { 0x3F, 0x07FE }, { 0x40, 0x34F0 }, { 0x46, 0x6050 },
	{ 0x48, 0xB386 }, { 0x49, 0x2A32 }, { 0x4A, 0x5430 }, { 0x4D, 0xA015 }, { 0x4F, 0x2A28 }, { 0x53, 0x2028 },
	{ 0x73, 0x6681 }, { 0x77, 0x88EF }, { 0x7B, 0x73DC }, { 0x7E, 0x303E }, { 0x4C, 0xE520 }, { 0x4E, 0x1F10 },
	{ 0x36, 0x003F },
	{ 0x09, 0x006F }, { 0x09, 0x106B }, { 0x09, 0x2067 }, { 0x09, 0x3062 }, { 0x09, 0x4050 }, { 0x09, 0x5047 },
	{ 0x09, 0x603A }, { 0x09, 0x702C }, { 0x09, 0x8041 }, { 0x09, 0x9037 }, { 0x09, 0xA025 }, { 0x09, 0xB017 },
	{ 0x09, 0xC0E4 }, { 0x09, 0xD0CB }, { 0x09, 0xE0B5 }, { 0x09, 0xF09F },
	{ 0x21, 0x06D8 }, { 0x24, 0x8C7E },
};

// 0x73 bit 4 turns the chip's AFC off (hardware-dm1801pro.md 5.7); the power-on word above has it on
#define AFC_ON		0x6681u
#define AFC_OFF		0x6691u

// The gated FM output begins muted. The other set-ups enter FM with the output open. The gated table is the partner of
// the DMR table that turns the AFC off, so it turns it back on
#define FM_WORDS(af) \
	{ 0x30, 0x0000 }, { 0x32, 0x0244 }, { 0x47, (af) }, { 0x48, 0xB386 }, { 0x7E, 0x302E }, { 0x2B, 0xC000 }
static const bk48xx_regval_t fm_table[] = { FM_WORDS(BK48XX_AF_FM) };
static const bk48xx_regval_t fm_gated[] = { FM_WORDS(0x6042), { 0x73, AFC_ON } };

// 5.3: DMR is these five registers (0x28 is its power-on value, written again), then 0x3F = 0: the radio writes it
// in every DMR receive set-up and at every burst end (5.4), so in DMR it never has the power-on 07FE
static const bk48xx_regval_t dmr_table[] = {
	{ 0x47, 0x0140 }, { 0x48, 0xB2F5 }, { 0x7E, 0xB03F }, { 0x2B, 0x0700 }, { 0x28, 0x0A40 }, { 0x3F, 0x0000 },
};

// 0x7E in DMR on the two variants below: the TX DC filter at 120 Hz (bits 5:3 = 100). 15 Hz (B03F) flipped bits in every
// burst's first voice frame on the default set-up, which takes 30 Hz (hardware-dm32.md 8.2). Not measured on set-up B
#define DMR_7E		0xB027u

// The second variant's DMR words (hardware-dm32.md 8.10): on an RF section where the table above gave the modem no DMR
// signal (no sync ticks), 0x47 = 6943 and 0x48 = B2FD sync.
// 0x48 b3:0 (AF level into the modem) at 0xF, its top: 0xD gave no sync from a hotspot's MS bursts (8.10)
static const bk48xx_regval_t dmr_table_6943[] = {
	{ 0x47, 0x6943 }, { 0x48, 0xB2FF }, { 0x7E, DMR_7E }, { 0x2B, 0x0700 }, { 0x28, 0x0A40 }, { 0x3F, 0x0000 },
};

// 0x48 = B2F8: a lower DMR level into the HR_C7000, for a board where B2FD (the table above) overdrives its AF input. On
// such a board (its hardware page) B2FD decoded about 70% of the voice bursts and no header; B2F6-B2F8 decoded every
// burst and the headers (B2F9 every burst, headers on some calls); B2F5 and below lost sync. B2F8 keeps two steps from
// that edge. The AFC is off: with no signal it rests at one of its limits, and the gaps of a burst-mode call pull it
// back there. Resting at one limit that board decoded such calls, at the other it lost their openings and voice frames
// at every offset, and which limit changed through a day on the bench. Off, a burst-mode call decodes the same every
// time (within about 500 Hz of the receiver's center) and a continuous carrier as well as with the AFC on (its
// hardware page has the counts)
static const bk48xx_regval_t dmr_table_b2f8[] = {
	{ 0x47, 0x6943 }, { 0x48, 0xB2F8 }, { 0x7E, DMR_7E }, { 0x2B, 0x0700 }, { 0x28, 0x0A40 }, { 0x3F, 0x0000 },
	{ 0x73, AFC_OFF },
};

// 5.4: 0x37 first, the other HR_C7000 boards' 0x30 steps with a 0x0200 between idle and the final word
static const bk48xx_regval_t rx_seq[] = { { 0x37, 0x9D1F }, { 0x30, 0x0200 }, { 0x30, 0xBFF1 } };
static const bk48xx_regval_t tx_seq[] = { { 0x37, 0x9D1F }, { 0x52, 0x028F }, { 0x30, 0x0200 }, { 0x30, 0xC1FE } };

// DMR bursts switch straight between the two final words (hardware-dm1801pro.md 5.6). Through idle, as the radio's
// own handlers go (5.4), the first inbound burst after each of ours came back about 400 Hz off and lost sync; 0x37
// keeps its 9D1F from the sequences above
static const bk48xx_regval_t burst_rx[] = { { 0x30, 0xBFF1 } };
static const bk48xx_regval_t burst_tx[] = { { 0x52, 0x028F }, { 0x30, 0xC1FE } };

// Air band entry for this set-up with B2F8 (the radio's hardware page, 108-136 MHz
// receive): after 0x43 = 0x0048 (the caller's BK48XX_BW_AM), the same three AM words as the default's, 0x4A before 0x13.
// No 0x48 write
static const bk48xx_regval_t am_b2f8[] = {
	{ BK48XX_REG_AF, BK48XX_AF_AM }, { BK48XX_REG_AM_4A, BK48XX_AM_4A }, { BK48XX_REG_GAIN, BK48XX_GAIN_AM_FULL },
};

// 5.2: no 0x1A word. 0x40 is 0x3480 plus a calibration byte: the power-on 0x70 here, the band's byte in FM transmit
// (r40_tx, bk48xx_fm_tx_cal)
static bool band_words(uint32_t freq_10hz, uint16_t *r1a, uint16_t *r40)
{
	(void)freq_10hz;
	*r1a = 0;
	*r40 = 0x34F0;
	return true;
}

// P25 and NXDN receive. The DMR filter split an off-frequency P25 call into several, so C4FM takes the 25 kHz FM one
// (hardware-dm36.md 8.5). With dmr_table_6943 the discriminator came out too hot and with the AFC pulling at it:
// a lower AF level into the modem, full receive gain, the squelch's noise thresholds up and the AFC off
// (hardware-dm32.md 8.10)
#define BW_WIDE		0x3028u
// The TX DC filter back at 15 Hz: P25 and NXDN are continuous, and their transmit path was measured with it
#define AIR_7E		0xB03Fu
static const bk48xx_regval_t air_6943[] = {
	{ BK48XX_REG_VOLUME, 0xB2F2 }, { BK48XX_REG_GAIN, 0x03FF }, { BK48XX_REG_SQ_NOISE, 0x3630 },
	{ BK48XX_REG_AFC, AFC_OFF }, { 0x7E, AIR_7E },
};
static const bk48xx_regval_t air_b2f8[] = { { 0x7E, AIR_7E } };
_Static_assert(sizeof(air_6943) / sizeof(air_6943[0]) <= BK48XX_AIR_WORDS, "more air words than bk48xx_t saves");

#define SETUP_B(fm_tbl, dmr_tbl) \
	.init = init_table, .init_n = TBL_N(init_table), \
	.fm = fm_tbl, .fm_n = TBL_N(fm_tbl), \
	.dmr = dmr_tbl, .dmr_n = TBL_N(dmr_tbl), \
	.rx = rx_seq, .rx_n = TBL_N(rx_seq), \
	.tx = tx_seq, .tx_n = TBL_N(tx_seq), \
	.burst_rx = burst_rx, .burst_rx_n = TBL_N(burst_rx), \
	.burst_tx = burst_tx, .burst_tx_n = TBL_N(burst_tx), \
	/* Two words only: 12.5 kHz FM shares the DMR word (5.2) */ \
	.bw_fm_25k = BW_WIDE, .bw_fm_12k5 = 0x3048u, .bw_dmr = 0x3048u, \
	/* hardware-dm32.md 8.10: the receiver's sleep words */ \
	.sleep_fm = 0x9D17u, .sleep_dmr = 0x9D00u, .sleep_wake = 0x9D1Fu, \
	.band_words = band_words, \
	.r40_tx = 0x3480u

const bk48xx_setup_t bk4829_setup = { SETUP_B(fm_table, dmr_table) };
const bk48xx_setup_t bk4829_setup_dmr6943 = {
	SETUP_B(fm_table, dmr_table_6943), .bw_c4fm = BW_WIDE, .bw_air = BW_WIDE, .air = air_6943, .air_n = TBL_N(air_6943)
};
const bk48xx_setup_t bk4829_setup_dmr_b2f8 = {
	SETUP_B(fm_gated, dmr_table_b2f8), .am = am_b2f8, .am_n = TBL_N(am_b2f8), .bw_c4fm = BW_WIDE,
	.air = air_b2f8, .air_n = TBL_N(air_b2f8)
};
