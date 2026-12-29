// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// FD6818 driver: band words, CTCSS word, and the bit-banged frames against a fake chip that samples the data line on
// rising clock edges while CS is low (docs/spec/hardware-dm32.md 8.1-8.4)
#include <stdio.h>
#include <string.h>
#include "rf/bk48xx/bk48xx.h"
#include "rf/bk48xx/bk48xx_id.h"
#include "rf/bk4819/bk4819_setup.h"
#include "rf/bk4829/bk4829_setup.h"

// Synthetic board set-ups exercising bk48xx_setup_t overrides on top of the chip defaults
static const bk48xx_rx_band_t test_rx_band[] = {
	{ 0, 0x037E, { 52, 42, 28 }, { 65, 59, 52 } },
	{ 300, 0x037E, { 52, 44, 31 }, { 65, 59, 52 } },
	{ 761, 0x03FF, { 52, 42, 28 }, { 65, 59, 52 } },
};
static const bk48xx_setup_t test_bk4819_cal = {
	.chip = &bk4819_chip_direct,
	.rx_band = test_rx_band, .rx_band_n = 3,
};
static const bk48xx_regval_t test_air_full[] = {
	{ BK48XX_REG_VOLUME, 0xB2F2 }, { BK48XX_REG_GAIN, 0x03FF }, { BK48XX_REG_SQ_NOISE, 0x3630 },
	{ BK48XX_REG_AFC, BK4829_AFC_OFF }, { BK48XX_REG_DC_FILTER, 0xB03Fu },
};
static const bk48xx_setup_t test_b_air = {
	.chip = &bk4829_chip,
	.dmr_vol = 0xB2FFu,
	.bw_air = 0x3028u,
	.air = test_air_full, .air_n = 5,
};
static const bk48xx_regval_t test_fm_afc[] = { { BK48XX_REG_AFC, BK4829_AFC_ON } };
static const bk48xx_regval_t test_dmr_afc[] = { { BK48XX_REG_AFC, BK4829_AFC_OFF } };
static const bk48xx_regval_t test_am_order[] = {
	{ BK48XX_REG_AF, BK48XX_AF_AM }, { BK48XX_REG_AM_4A, BK48XX_AM_4A }, { BK48XX_REG_GAIN, BK48XX_GAIN_AM_FULL },
};
static const bk48xx_setup_t test_b_gated = {
	.chip = &bk4829_chip,
	.fm_af = 0x6042u,
	.fm_extra = test_fm_afc, .fm_extra_n = 1,
	.dmr_extra = test_dmr_afc, .dmr_extra_n = 1,
	.am = test_am_order, .am_n = 3,
};
static const bk48xx_setup_t test_b_plain = {
	.chip = &bk4829_chip,
	.dmr_af = 0x0140u, .dmr_vol = 0xB2F5u, .dmr_dc = 0xB03Fu,
	.no_air = true,
};
#include "rf/subaudio/subaudio.h"
#include "radio/radio_squelch.h"


static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// --- Fake chip on the three wires ---

typedef struct {
	uint8_t reg;
	uint16_t val;
} frame_t;

static struct {
	bool cs, clk, data, driving;
	uint32_t shift;
	int bits;
	bool reading;
	uint16_t out;		// value the chip shifts out in a read
	int out_bits;
	frame_t log[256];
	int n;
	int crit_depth, crit_max;
	int protocol_errors;
	uint16_t regs[256];
	uint16_t (*css)(void);	// set: what 0x0C reads (the lock bit by set-up and time)
} chip;

static void fake_cs(bool level)
{
	if (!chip.cs && level) {	// end of a frame
		if (!chip.reading) {
			if (chip.bits != 24) {
				chip.protocol_errors++;
			} else if (chip.n < 256) {
				chip.log[chip.n].reg = (uint8_t)(chip.shift >> 16);
				chip.log[chip.n].val = (uint16_t)chip.shift;
				chip.regs[(chip.shift >> 16) & 0xFF] = (uint16_t)chip.shift;
				chip.n++;
			}
		}
		chip.reading = false;
	}
	if (chip.cs && !level) {
		chip.driving = true;
		chip.shift = 0;
		chip.bits = 0;
		chip.reading = false;
	}
	chip.cs = level;
}

static void fake_clk(bool level)
{
	bool rising = !chip.clk && level;
	chip.clk = level;
	if (!rising || chip.cs) {
		return;
	}
	// A read is an address with bit 7 set followed by the MCU letting go of the data line; an address with bit 7
	// set that the MCU keeps driving is a write (the init table's 0xB3 / 0xB4 / 0xC7 entries)
	if (!chip.driving) {
		if (!chip.reading) {
			if (chip.bits != 8 || (chip.shift & 0x80u) == 0) {
				chip.protocol_errors++;
			}
			chip.reading = true;
			chip.out = chip.regs[chip.shift & 0x7Fu];
			if ((chip.shift & 0x7Fu) == BK48XX_REG_CSS_STATUS && chip.css) {
				chip.out = chip.css();
			}
			chip.out_bits = 0;
		}
		chip.out_bits++;
		return;
	}
	chip.shift = (chip.shift << 1) | (chip.data ? 1u : 0u);
	chip.bits++;
}

static void fake_data_out(bool level)
{
	chip.data = level;
	chip.driving = true;
}

static void fake_release(void)
{
	chip.driving = false;
}

static bool fake_data_in(void)
{
	// Bit n (from the MSB) is on the line while the clock is high after the n-th rising edge of the read
	int n = chip.out_bits - 1;
	if (n < 0 || n > 15) {
		return false;
	}
	return (chip.out >> (15 - n)) & 1u;
}

static void fake_delay(uint32_t us)
{
	(void)us;
}

static uint32_t fake_enter(void)
{
	if (++chip.crit_depth > chip.crit_max) {
		chip.crit_max = chip.crit_depth;
	}
	return 0;
}

static void fake_exit(uint32_t s)
{
	(void)s;
	chip.crit_depth--;
}

static const rfbus_3w_pins_t pins = {
	.cs = fake_cs, .clk = fake_clk, .data_out = fake_data_out, .data_release = fake_release,
	.data_in = fake_data_in, .delay_us = fake_delay, .crit_enter = fake_enter, .crit_exit = fake_exit,
	.delay_ms = fake_delay,
};

static rfbus_3w_t bus3;

// A fresh bus per attach: its write count starts at 0
static rfbus_t *bus(void)
{
	rfbus_3w_attach(&bus3, &pins);
	return &bus3.bus;
}

static void reset_chip(void)
{
	memset(&chip, 0, sizeof chip);
	chip.cs = true;
}

static int find_last(uint8_t reg)
{
	for (int i = chip.n - 1; i >= 0; i--) {
		if (chip.log[i].reg == reg) {
			return i;
		}
	}
	return -1;
}

static void test_helpers(void)
{
	uint16_t a, b;
	CHECK(bk4819_band_words(14400000u, &a, &b) && a == 0 && b == 0x375C);	// 144 MHz: >= 124 MHz row; no 0x1A
	CHECK(bk4819_band_words(43500000u, &a, &b) && a == 0 && b == 0x39F0);	// 435 MHz: >= 370 MHz row
	CHECK(bk4819_band_words(18500000u, &a, &b) && b == 0x38F0);		// 185 MHz
	CHECK(bk4819_band_words(18499999u, &a, &b) && b == 0x38F0);		// the row's own boundary value
	CHECK(bk4819_band_words(18499998u, &a, &b) && b == 0x375C);
	CHECK(!bk4819_band_words(1500000u, &a, &b));					// below 16 MHz: nothing
	CHECK(subaudio_ctcss_word(885, true) == 1827);	// 88.5 Hz x 20.64888 (the old port's integer division gave 1651)
	CHECK(subaudio_ctcss_word(1000, true) == 2065);
	CHECK(subaudio_ctcss_word(2541, true) == 5247);
	CHECK(bk48xx_rssi_raw(0x01FF) == 0xFF && bk48xx_rssi_raw(0xFE00) == 0);
	CHECK(bk48xx_rssi_dbm(100) == -110 && bk48xx_rssi_dbm(0xFE00) == -160);	// reg / 2 - 160
	CHECK(bk48xx_noise(0xAB08) == 33 && bk48xx_noise(0x00FF) == 255);	// low byte only, capped
	// the measured floor (43) stays shut at the loosest squelch level (opens below 64), a strong carrier (8) opens the
	// tightest (below 40): core/radio/radio_sm.h RADIO_SQL_*
	CHECK(bk48xx_noise(43) >= 64 && bk48xx_noise(8) < 40);

	// The carrier limits: glitch over 140 narrow / 120 wide is no carrier
	CHECK(bk48xx_sql_carrier(30, 140, 100, false));
	CHECK(!bk48xx_sql_carrier(30, 141, 100, false));
	CHECK(!bk48xx_sql_carrier(30, 121, 100, true));
	CHECK(bk48xx_sql_carrier(30, 0xAB78, 100, true));	// the glitch count's low byte only
	// Noise: 82.5 - 0.38 x raw (raw 100, -110 dBm: 44), at most 45, at least 41 narrow / 39 wide
	CHECK(bk48xx_sql_carrier(44, 0, 100, false));
	CHECK(!bk48xx_sql_carrier(45, 0, 100, false));
	// Raw 104: 42.98, so 43 is over. Raw 105 (an odd raw, half a dB): 42.6
	CHECK(bk48xx_sql_carrier(42, 0, 104, false));
	CHECK(!bk48xx_sql_carrier(43, 0, 104, false));
	CHECK(!bk48xx_sql_carrier(43, 0, 105, false));
	CHECK(bk48xx_sql_carrier(45, 0, 40, false));
	CHECK(!bk48xx_sql_carrier(46, 0, 40, false));
	CHECK(bk48xx_sql_carrier(41, 0, 220, false));
	CHECK(!bk48xx_sql_carrier(42, 0, 220, false));
	CHECK(bk48xx_sql_carrier(39, 0, 220, true));
	CHECK(!bk48xx_sql_carrier(40, 0, 220, true));
	// All 8 bits of the noise: a reading of 136 is noise, not 8
	CHECK(!bk48xx_sql_carrier(136, 0, 100, false));
	CHECK(bk48xx_sql_carrier(0xFF08, 0, 100, false));
}

static void test_frames(void)
{
	bk48xx_t dev;
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &bk4819_setup_direct);
	bk48xx_write(&dev, 0x30, 0xBFF1);
	CHECK(chip.n == 1 && chip.log[0].reg == 0x30 && chip.log[0].val == 0xBFF1);
	CHECK(chip.protocol_errors == 0);
	CHECK(dev.state == 0xBFF1 && dev.bus->writes == 1);
	CHECK(chip.crit_depth == 0 && chip.crit_max == 1);
	// Bit 7 of the address is the read flag: the bus never sets it in a write (the sequences never ask it to)
	bk48xx_write(&dev, 0xB3, 0xFE00);
	CHECK(chip.n == 2 && chip.log[1].reg == 0x33 && chip.log[1].val == 0xFE00);
	CHECK(chip.protocol_errors == 0);

	chip.regs[0x67] = 0x0123;
	uint16_t v = bk48xx_read(&dev, 0x67);
	CHECK(v == 0x0123);
	CHECK(chip.protocol_errors == 0);
	CHECK(chip.n == 2);	// a read logs no write
	chip.regs[0x65] = 0xA55A;
	CHECK(bk48xx_read(&dev, 0x65) == 0xA55A);
}

static void test_sequences(void)
{
	bk48xx_t dev;
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &bk4819_setup_direct);
	bk48xx_init(&dev);
	CHECK(chip.n == 54 + 20);
	CHECK(chip.log[0].reg == 0x00 && chip.log[0].val == 0x8000);	// soft reset first
	CHECK(chip.log[2].reg == BK4819_REG_XTAL && chip.log[2].val == 0x5850);	// the crystal word, once
	CHECK(chip.log[53].reg == 0x09 && chip.log[53].val == 0xF09F);	// last init entry
	for (int i = 0; i < chip.n; i++) {
		CHECK(chip.log[i].reg < 0x80);	// no read cycle disguised as a write (the earlier 0xB3 / 0xB4 entries)
	}
	CHECK(chip.log[73].reg == 0x48 && chip.log[73].val == 0xBBBF);	// last post-init entry
	CHECK(chip.protocol_errors == 0);

	chip.n = 0;
	bk48xx_set_freq(&dev, 144000000u);
	CHECK(chip.n == 4);
	CHECK(chip.log[0].reg == 0x30 && chip.log[0].val == 0);			// idle first
	CHECK(chip.log[1].reg == 0x40 && chip.log[1].val == 0x375C);		// no 0x1A band word
	CHECK(chip.log[2].reg == 0x38 && chip.log[2].val == 0xBA00);
	CHECK(chip.log[3].reg == 0x39 && chip.log[3].val == 0x00DB);		// 144.000 MHz = 0x00DBBA00
	CHECK(dev.freq_10hz == 14400000u);

	// RX -> TX goes through idle; idle -> RX doesn't add an extra write (no rx_band on default chip setup)
	chip.n = 0;
	bk48xx_set_state(&dev, BK48XX_STATE_RX);
	CHECK(chip.n == 1 && chip.log[0].val == BK48XX_STATE_RX);
	chip.n = 0;
	bk48xx_set_state(&dev, BK48XX_STATE_TX);
	CHECK(chip.n == 2 && chip.log[0].val == BK48XX_STATE_IDLE && chip.log[1].val == BK48XX_STATE_TX);

	chip.n = 0;
	bk48xx_dmr_burst(&dev, false, BK48XX_BW_DMR);
	CHECK(chip.n == 2 && chip.log[0].reg == 0x43 && chip.log[0].val == 0x4048 && chip.log[1].val == BK48XX_STATE_RX);
	chip.n = 0;
	bk48xx_dmr_burst(&dev, true, BK48XX_BW_DMR);
	CHECK(chip.n == 2 && chip.log[0].val == 0 && chip.log[1].val == BK48XX_STATE_TX);

	chip.n = 0;
	bk48xx_set_mode(&dev, BK48XX_MODE_DMR);
	int i = find_last(0x43);
	CHECK(i >= 0 && chip.log[i].val == 0x4048);
	i = find_last(0x47);
	CHECK(i >= 0 && chip.log[i].val == 0x0140);
	i = find_last(0x51);
	CHECK(i >= 0 && chip.log[i].val == 0);	// sub-audio off (test_dmr_tone_off)
	for (int k = 0; k < chip.n; k++) {
		CHECK(chip.log[k].reg < 0x80);	// the earlier 0xC7 entry was a read cycle
	}
	CHECK(chip.regs[0x73] == 0x4682);	// AFC on in DMR, as before (issue #701 changed FM only)
	chip.n = 0;
	bk48xx_set_mode(&dev, BK48XX_MODE_FM);
	i = find_last(0x43);
	CHECK(i >= 0 && chip.log[i].val == 0x3028);
	// AFC off in FM, before the receiver restarts: on, it follows a CTCSS tone and buzzes (issue #701)
	i = find_last(0x73);
	CHECK(i >= 0 && chip.log[i].val == 0x4692 && i < find_last(0x30));

	chip.n = 0;
	bk48xx_set_tx_ctcss(&dev, 885);
	CHECK(chip.n == 2 && chip.log[0].reg == 0x07 && chip.log[0].val == 1827 && chip.log[1].val == 0x9045);
}

// Receiver power saving in the radio's own order: idle, then 0x37 low; waking puts 0x37 back and leaves the state idle
static void test_rx_sleep(void)
{
	bk48xx_t dev;
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &bk4819_setup_direct);
	bk48xx_rx_sleep(&dev, true, BK48XX_MODE_FM);
	CHECK(chip.n == 2 && chip.log[0].reg == 0x30 && chip.log[0].val == 0 && chip.log[1].reg == 0x37 &&
		chip.log[1].val == 0x1D11);
	CHECK(dev.state == BK48XX_STATE_IDLE);
	chip.n = 0;
	bk48xx_rx_sleep(&dev, true, BK48XX_MODE_DMR);
	CHECK(chip.n == 2 && chip.log[1].val == 0x1D00);
	chip.n = 0;
	bk48xx_rx_sleep(&dev, false, BK48XX_MODE_FM);
	CHECK(chip.n == 2 && chip.log[0].reg == 0x37 && chip.log[0].val == 0x1F1F && chip.log[1].val == 0x1F0F);

	// set-up B: its own words, one on waking
	bk48xx_attach_setup(&dev, bus(), &test_b_air);
	chip.n = 0;
	bk48xx_rx_sleep(&dev, true, BK48XX_MODE_FM);
	CHECK(chip.n == 2 && chip.log[0].reg == 0x30 && chip.log[0].val == 0 && chip.log[1].val == 0x9D17);
	chip.n = 0;
	bk48xx_rx_sleep(&dev, true, BK48XX_MODE_DMR);
	CHECK(chip.n == 2 && chip.log[1].val == 0x9D00);
	chip.n = 0;
	bk48xx_rx_sleep(&dev, false, BK48XX_MODE_FM);
	CHECK(chip.n == 1 && chip.log[0].reg == 0x37 && chip.log[0].val == 0x9D1F);
}

// AM receive: one AF word, the FM word with the AM demodulator type; FM gives the tables' word back
static void test_am(void)
{
	bk48xx_t dev;
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &bk4819_setup_direct);
	// Outside AM, "off" writes nothing
	bk48xx_set_am(&dev, false);
	CHECK(chip.n == 0);
	// On: the AM output, full gain, 0x4A's AM word (hardware-dm32.md 8.7). 0x4A isn't in the default tables: its value
	// before AM is read from the chip
	chip.regs[BK48XX_REG_AM_4A] = 0x1234;
	bk48xx_set_am(&dev, true);
	CHECK(chip.n == 4);
	CHECK(chip.log[0].reg == BK48XX_REG_AF && chip.log[0].val == 0x6740);
	CHECK(chip.log[1].reg == BK48XX_REG_GAIN && chip.log[1].val == 0x03FF);
	CHECK(chip.log[2].reg == BK48XX_REG_AM_4A && chip.log[2].val == 0x5450);
	// The AFC on in AM, as before the FM table turned it off (issue #701)
	CHECK(chip.log[3].reg == BK48XX_REG_AFC && chip.log[3].val == 0x4682);
	CHECK((BK48XX_AF_AM & 0x0F00u) == 0x0700u && (BK48XX_AF_FM & 0x0F00u) == 0x0100u);
	CHECK(BK48XX_BW_AM == 0x0048u);
	// Again (a new AM channel): the same writes, 0x4A's saved value kept
	bk48xx_set_am(&dev, true);
	CHECK(chip.n == 8 && chip.log[6].val == 0x5450);
	// Off: FM's AF word, the FM table's 0x13, 0x4A as it was
	bk48xx_set_am(&dev, false);
	int i = find_last(BK48XX_REG_GAIN);
	CHECK(i >= 0 && chip.log[i].val == 0x037E);
	i = find_last(BK48XX_REG_AF);
	CHECK(i >= 0 && chip.log[i].val == 0x0140);
	i = find_last(BK48XX_REG_AM_4A);
	CHECK(i >= 0 && chip.log[i].val == 0x1234);
	i = find_last(BK48XX_REG_AFC);
	CHECK(i >= 0 && chip.log[i].val == 0x4692);	// FM's AFC off again
	// A mode change from AM ends AM first: 0x4A comes back although the mode tables don't write it
	bk48xx_set_am(&dev, true);
	chip.n = 0;
	bk48xx_set_mode(&dev, BK48XX_MODE_FM);
	i = find_last(BK48XX_REG_AM_4A);
	CHECK(i >= 0 && chip.log[i].val == 0x1234 && !dev.am);
	i = find_last(BK48XX_REG_AF);
	CHECK(i >= 0 && chip.log[i].val == BK48XX_AF_FM);
	// Outside AM a status reading changes nothing and the gain loop doesn't run
	chip.n = 0;
	int16_t rssi = -90;
	uint8_t noise = 77;
	CHECK(!bk48xx_am_status(&dev, 0x0010, 400, &rssi, &noise));
	CHECK(chip.n == 0 && rssi == -90 && noise == 77);
	CHECK(chip.protocol_errors == 0);

	// In AM: the squelch value is noise_sq plus the offset from the default tables' 0x4F = 0x302F (noise_sq_th_in 47):
	// level 1 (opens below 64) at 47. A strong reading cuts the gain (0x13 written) after the reading is taken
	bk48xx_set_am(&dev, true);
	CHECK(dev.am_noise_off == 17);
	chip.n = 0;
	rssi = -60;
	CHECK(bk48xx_am_status(&dev, 0x4B00u | 46u, 222, &rssi, &noise));
	CHECK(noise == 63 && rssi == -60);
	CHECK(chip.n == 1 && chip.log[0].reg == BK48XX_REG_GAIN && chip.log[0].val == 0x0BF);
	// The next reading's RSSI gets the 32 dB the loop took off added back
	rssi = -92;
	CHECK(bk48xx_am_status(&dev, 70, 150, &rssi, &noise));
	CHECK(rssi == -60 && noise == 87);
	bk48xx_set_am(&dev, false);

	// A set-up whose tables set 0x13 and 0x4A (the DM-1801 Pro's init: 0x03DF, 0x5430) gets those back, no read
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &bk4829_setup);
	chip.regs[BK48XX_REG_GAIN] = 0x1111;
	chip.regs[BK48XX_REG_AM_4A] = 0x2222;
	bk48xx_set_am(&dev, true);
	CHECK(dev.am_noise_off == 24);	// its 0x4F = 0x2A28: noise_sq_th_in 40 is its level 1
	bk48xx_set_am(&dev, false);
	i = find_last(BK48XX_REG_GAIN);
	CHECK(i >= 0 && chip.log[i].val == 0x03DF);
	i = find_last(BK48XX_REG_AM_4A);
	CHECK(i >= 0 && chip.log[i].val == 0x5430);
	CHECK(find_last(BK48XX_REG_AFC) < 0);	// its FM table doesn't write 0x73: AM leaves the AFC alone
	CHECK(chip.protocol_errors == 0);
}

// Set-up B's air band entry (bk4829_setup_dmr_b2f8, hardware-dm36.md 8.4): after the caller's 0x43 = 0x0048,
// 0x47 = 0x6740, 0x4A = 0x5450, 0x13 = 0x03FF in that order, no 0x48; leaving it gives back set-up B's own 0x13 / 0x4A.
// The other set-up B variants have no entry (the boards refuse AM there) and keep the default order
static void test_am_setup_b(void)
{
	bk48xx_t dev;
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &test_b_gated);
	bk48xx_set_bandwidth(&dev, BK48XX_BW_AM);
	bk48xx_set_am(&dev, true);
	CHECK(chip.n == 4);
	CHECK(chip.log[0].reg == BK48XX_REG_BANDWIDTH && chip.log[0].val == 0x0048);
	CHECK(chip.log[1].reg == BK48XX_REG_AF && chip.log[1].val == 0x6740);
	CHECK(chip.log[2].reg == BK48XX_REG_AM_4A && chip.log[2].val == 0x5450);
	CHECK(chip.log[3].reg == BK48XX_REG_GAIN && chip.log[3].val == 0x03FF);
	CHECK(find_last(BK48XX_REG_VOLUME) < 0);
	CHECK(bk48xx_agc_word(&dev.agc) == 0x03FF);	// the gain loop starts where the entry left 0x13
	chip.n = 0;
	bk48xx_set_am(&dev, false);
	CHECK(chip.n == 3);
	int i = find_last(BK48XX_REG_GAIN);
	CHECK(i >= 0 && chip.log[i].val == 0x03DF);
	i = find_last(BK48XX_REG_AM_4A);
	CHECK(i >= 0 && chip.log[i].val == 0x5430);
	i = find_last(BK48XX_REG_AF);
	CHECK(i >= 0 && chip.log[i].val == 0x6142);
	CHECK(bk4829_setup.am == NULL && test_b_air.am == NULL && bk4819_setup_direct.am == NULL);
	CHECK(chip.protocol_errors == 0);
}

// The FM AF output's mute (bk48xx_af_mute): bits 11:8 cleared, back to the FM word, or in AM to the AM word
static void test_af_mute(void)
{
	bk48xx_t dev;
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &test_b_gated);
	bk48xx_set_mode(&dev, BK48XX_MODE_FM);
	CHECK(chip.regs[BK48XX_REG_AF] == 0x6042);
	chip.n = 0;
	bk48xx_af_mute(&dev, true);
	bk48xx_af_mute(&dev, false);
	CHECK(chip.n == 2 && chip.log[0].reg == BK48XX_REG_AF && chip.log[0].val == 0x6042);
	CHECK(chip.log[1].reg == BK48XX_REG_AF && chip.log[1].val == 0x6142);
#if CONFIG_AM_RX
	bk48xx_set_am(&dev, true);
	chip.n = 0;
	bk48xx_af_mute(&dev, true);
	bk48xx_af_mute(&dev, false);
	CHECK(chip.n == 2 && chip.log[0].val == 0x6040 && chip.log[1].val == 0x6740);
#endif
	CHECK(chip.protocol_errors == 0);
}

// The AM gain loop: a reading 1-9 dB over the target steps the gain down one entry, 10 dB or more cuts at once by the
// excess less 8 dB, 6 dB or more under raises one entry per reading after the hold. A steady station settles just under
// the target (hardware-dm32.md 8.7: over it the AM demodulator is overdriven)
static int agc_settle(int full_gain_reading)	// the reading a steady station settles at; 2 counts per dB of gain cut
{
	bk48xx_agc_t a;
	bk48xx_agc_reset(&a);
	int r = 0;
	for (int k = 0; k < 400; k++) {
		r = full_gain_reading - 2 * bk48xx_agc_atten_db(&a);
		(void)bk48xx_agc_step(&a, (uint16_t)(r < 0 ? 0 : r));
	}
	return r;
}

static void test_am_agc(void)
{
	bk48xx_agc_t a;
	bk48xx_agc_reset(&a);
	CHECK(bk48xx_agc_word(&a) == 0x03FF && bk48xx_agc_atten_db(&a) == 0);
	// Boundary: 143 is 0.5 dB over, read as 0: nothing changes; full gain can't rise
	for (int k = 0; k < 20; k++) {
		CHECK(!bk48xx_agc_step(&a, 143));
		CHECK(!bk48xx_agc_step(&a, 60));
	}
	CHECK(bk48xx_agc_word(&a) == 0x03FF);
	// 144 is 1 dB over: one entry down per reading (-2 dB, then -4 dB)
	bk48xx_agc_reset(&a);
	CHECK(bk48xx_agc_step(&a, 144));
	CHECK(bk48xx_agc_word(&a) == 0x3DF && bk48xx_agc_atten_db(&a) == 2);
	CHECK(bk48xx_agc_step(&a, 144));
	CHECK(bk48xx_agc_word(&a) == 0x3BF && bk48xx_agc_atten_db(&a) == 4);
	// 0x67 = 222: 40 dB over the target, the gain goes down at once by 32 dB: -32 dB is 0x0BF
	bk48xx_agc_reset(&a);
	CHECK(bk48xx_agc_step(&a, 222));
	CHECK(bk48xx_agc_word(&a) == 0x0BF && bk48xx_agc_atten_db(&a) == 32);
	// The reading is averaged with the one before: 222 then 142 is 182, 20 dB over, 12 dB down from -32: -45 dB (0x05E)
	CHECK(bk48xx_agc_step(&a, 142));
	CHECK(bk48xx_agc_word(&a) == 0x05E && bk48xx_agc_atten_db(&a) == 45);
	// At the target: holds
	for (int k = 0; k < 50; k++) {
		CHECK(!bk48xx_agc_step(&a, 142));
	}
	// The signal goes: 0x67 = 100 is 21 dB under. The hold runs out after 30 readings (the first one counts it down),
	// then the gain rises one entry per reading to full gain
	int steps = 0, first = -1;
	for (int k = 0; k < 60; k++) {
		if (bk48xx_agc_step(&a, 100)) {
			steps++;
			if (first < 0) {
				first = k;
			}
		}
	}
	CHECK(first == 29);
	CHECK(steps == 20 && bk48xx_agc_atten_db(&a) == 0);
	// Steady stations settle just under the target (129-143), not over it, from just over to 58 dB over at full gain
	for (int full = 146; full <= 258; full += 7) {
		int r = agc_settle(full);
		CHECK(r >= 129 && r <= 143);
	}
	// The top of the table: never above full gain, never below the lowest entry
	bk48xx_agc_reset(&a);
	for (int k = 0; k < 5; k++) {
		(void)bk48xx_agc_step(&a, 511);
	}
	CHECK(bk48xx_agc_atten_db(&a) == 93 && bk48xx_agc_word(&a) == 0x000);
	// The bits above 8:0 aren't part of the reading
	bk48xx_agc_reset(&a);
	CHECK(!bk48xx_agc_step(&a, 0xFE00u | 142u));
}

// The AM squelch scale: noise_sq (0x65 bits 7:0) plus an offset that puts level 1 (opens below 64) at the chip's own
// noise threshold (0x4F bits 6:0). The DM-32's empty-channel floor (59 and up) stays shut at every level; the high
// byte (rssi_rel) is ignored
static void test_am_noise(void)
{
	uint8_t off = bk48xx_am_noise_offset(0x302F);
	CHECK(off == 17 && bk48xx_am_noise_offset(0x2A28) == 24);
	CHECK(bk48xx_am_noise_offset(0x7F7F) == 0 && bk48xx_am_noise_offset(0x0000) == 64);
	CHECK(bk48xx_am_noise(46, off) < 64 && bk48xx_am_noise(47, off) == 64);
	CHECK(bk48xx_am_noise(59, off) > 64 + 3);	// above level 1 and its hysteresis
	CHECK(bk48xx_am_noise(23, off) == 40);	// level 9 opens below 40: at 22
	CHECK(bk48xx_am_noise(0x4B00u | 31u, off) == 48);
	CHECK(bk48xx_am_noise(0xFFu, off) == 255 && bk48xx_am_noise(240, off) == 255);
}

// RX sub-audio set-up in the radio's own order, and the 0x0C detect bits
static void test_rx_tones(void)
{
	bk48xx_t dev;
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &bk4819_setup_direct);

	bk48xx_set_rx_tone(&dev, BK48XX_TONE_CTCSS, 1000);	// 100.0 Hz
	CHECK(chip.n == 4);
	CHECK(chip.log[0].reg == 0x07 && chip.log[0].val == 0x0811);
	CHECK(chip.log[1].reg == 0x07 && chip.log[1].val == 0x21CE);
	CHECK(chip.log[2].reg == 0x52 && chip.log[2].val == 0x028F);
	CHECK(chip.log[3].reg == 0x51 && chip.log[3].val == 0x9045);

	chip.n = 0;
	bk48xx_set_rx_tone(&dev, BK48XX_TONE_DCS, 023);	// DCS 023: word 0x763813
	CHECK(chip.n == 4);
	CHECK(chip.log[0].reg == 0x07 && chip.log[0].val == 0x0AD7);
	CHECK(chip.log[1].reg == 0x08 && chip.log[1].val == 0x0813);
	CHECK(chip.log[2].reg == 0x08 && chip.log[2].val == 0x8763);
	CHECK(chip.log[3].reg == 0x51 && chip.log[3].val == 0x8045);

	chip.n = 0;
	bk48xx_set_rx_tone(&dev, BK48XX_TONE_DCS_INV, 023);
	CHECK(chip.n == 4 && chip.log[3].reg == 0x51 && chip.log[3].val == 0xA045);

	chip.n = 0;
	bk48xx_set_rx_tone(&dev, BK48XX_TONE_NONE, 0);
	CHECK(chip.n == 3);
	CHECK(chip.log[0].reg == 0x07 && chip.log[0].val == 0x0470);
	CHECK(chip.log[1].reg == 0x07 && chip.log[1].val == 0x21CE);
	CHECK(chip.log[2].reg == 0x51 && chip.log[2].val == 0);

	CHECK(bk48xx_tone_found(0x0000, BK48XX_TONE_NONE));
	CHECK(bk48xx_tone_found(0x0400, BK48XX_TONE_CTCSS) && !bk48xx_tone_found(0xC000, BK48XX_TONE_CTCSS));
	CHECK(bk48xx_tone_found(0x4000, BK48XX_TONE_DCS) && !bk48xx_tone_found(0x8400, BK48XX_TONE_DCS));
	CHECK(bk48xx_tone_found(0x8000, BK48XX_TONE_DCS_INV) && !bk48xx_tone_found(0x4400, BK48XX_TONE_DCS_INV));

	chip.regs[0x0C] = 0x4000;
	CHECK(bk48xx_rx_tone_ok(&dev, BK48XX_TONE_DCS) && !bk48xx_rx_tone_ok(&dev, BK48XX_TONE_CTCSS));
	CHECK(bk48xx_rx_tone_ok(&dev, BK48XX_TONE_NONE));
}

// The DM-1801 Pro set (docs/spec/hardware-dm1801pro.md 5): its own tables, the 0x0200 step, no 0x1A word
static void test_dm1801pro(void)
{
	bk48xx_t dev;
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &bk4829_setup);
	bk48xx_init(&dev);
	CHECK(chip.log[0].reg == 0x00 && chip.log[0].val == 0x8000);
	CHECK(chip.log[chip.n - 1].reg == 0x24 && chip.log[chip.n - 1].val == 0x8C7E);
	CHECK(dev.freq_10hz == 0);
	CHECK(chip.protocol_errors == 0);

	chip.n = 0;
	bk48xx_set_freq(&dev, 446000000u);
	CHECK(chip.n == 4);
	CHECK(chip.log[0].reg == 0x30 && chip.log[0].val == 0);
	CHECK(chip.log[1].reg == 0x40 && chip.log[1].val == 0x34F0);	// no 0x1A write
	CHECK(chip.log[2].reg == 0x38 && chip.log[2].val == 0x8AC0);
	CHECK(chip.log[3].reg == 0x39 && chip.log[3].val == 0x02A8);	// 446.000 MHz = 0x02A88AC0

	chip.n = 0;
	bk48xx_set_state(&dev, BK48XX_STATE_RX);
	CHECK(chip.n == 3 && chip.log[0].reg == 0x37 && chip.log[1].val == 0x0200 && chip.log[2].val == 0xBFF1);
	chip.n = 0;
	bk48xx_set_state(&dev, BK48XX_STATE_TX);
	CHECK(chip.n == 5 && chip.log[0].val == BK48XX_STATE_IDLE && chip.log[1].reg == 0x37 && chip.log[2].reg == 0x52 &&
		chip.log[3].val == 0x0200 && chip.log[4].val == 0xC1FE);
	CHECK(dev.state == 0xC1FE);
	chip.n = 0;
	bk48xx_set_state(&dev, BK48XX_STATE_IDLE);
	CHECK(chip.n == 1 && dev.state == 0);

	// DMR is the five mode registers and 0x3F = 0; going back to FM restores 0x48 and ends on the 0x2B mode word
	chip.n = 0;
	bk48xx_set_mode(&dev, BK48XX_MODE_DMR);
	CHECK(chip.n == 6 + 3 && chip.log[0].reg == 0x47 && chip.log[0].val == 0x6943 && chip.log[1].reg == 0x48 &&
		chip.log[1].val == 0xB2F8 && chip.log[2].reg == 0x7E && chip.log[2].val == 0xB027 &&
		chip.log[3].reg == 0x2B && chip.log[3].val == 0x0700);
	CHECK(chip.log[5].reg == 0x3F && chip.log[5].val == 0x0000);
	CHECK(chip.log[8].reg == 0x51 && chip.log[8].val == 0);	// then the sub-audio off
	chip.n = 0;
	bk48xx_set_mode(&dev, BK48XX_MODE_FM);
	CHECK(chip.n == 6 && chip.log[3].reg == 0x48 && chip.log[3].val == 0xB386 && chip.log[5].reg == 0x2B &&
		chip.log[5].val == 0xC000);

	// A DMR burst switches straight between the final words: no idle, no bandwidth
	chip.n = 0;
	bk48xx_dmr_burst(&dev, true, dev.setup->chip->bw_dmr);
	CHECK(chip.n == 2 && chip.log[0].reg == 0x52 && chip.log[1].reg == 0x30 && chip.log[1].val == 0xC1FE);
	chip.n = 0;
	bk48xx_dmr_burst(&dev, false, dev.setup->chip->bw_dmr);
	CHECK(chip.n == 1 && chip.log[0].reg == 0x30 && chip.log[0].val == 0xBFF1);
	CHECK(chip.protocol_errors == 0);
}

// Issue 685: an FM channel's receive tone left 0x51 = 0x9045 after the change to DMR. Bit 15 also keys the chip's
// sub-audio transmitter, so the tone rode on the 4FSK and no burst decoded. Entering DMR turns the sub-audio off on
// every set-up, whatever tone the FM channel had
static void test_dmr_tone_off(void)
{
	static const bk48xx_setup_t *const set_ups[] = {
		&bk4819_setup_direct, &bk4829_setup, &test_b_air, &test_b_gated,
	};
	static const struct { bk48xx_tone_t type; uint16_t value; } tones[] = {
		{ BK48XX_TONE_CTCSS, 2336 }, { BK48XX_TONE_DCS, 023 }, { BK48XX_TONE_DCS_INV, 0754 },
	};
	for (size_t v = 0; v < sizeof set_ups / sizeof set_ups[0]; v++) {
		for (size_t t = 0; t < sizeof tones / sizeof tones[0]; t++) {
			bk48xx_t dev;
			reset_chip();
			bk48xx_attach_setup(&dev, bus(), set_ups[v]);
			bk48xx_init(&dev);
			bk48xx_set_mode(&dev, BK48XX_MODE_FM);
			bk48xx_set_rx_tone(&dev, tones[t].type, tones[t].value);
			CHECK((chip.regs[0x51] & 0x8000u) != 0);
			bk48xx_set_mode(&dev, BK48XX_MODE_DMR);
			CHECK(chip.regs[0x51] == 0);
			CHECK(chip.protocol_errors == 0);
		}
	}
}

// A set-up with burst tables switches straight between the two states: only the table, no idle, no bandwidth
static void test_burst_tables(void)
{
	static const bk48xx_regval_t brx[] = { { 0x30, 0xBFF1 } };
	static const bk48xx_regval_t btx[] = { { 0x52, 0x028F }, { 0x30, 0xC1FE } };
	bk48xx_chip_t vc = bk4829_chip;
	vc.burst_rx = brx;
	vc.burst_rx_n = 1;
	vc.burst_tx = btx;
	vc.burst_tx_n = 2;
	bk48xx_setup_t v = { .chip = &vc };
	bk48xx_t dev;
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &v);
	chip.n = 0;
	bk48xx_dmr_burst(&dev, true, vc.bw_dmr);
	CHECK(chip.n == 2 && chip.log[0].reg == 0x52 && chip.log[0].val == 0x028F && chip.log[1].reg == 0x30 &&
		chip.log[1].val == 0xC1FE);
	chip.n = 0;
	bk48xx_dmr_burst(&dev, false, vc.bw_dmr);
	CHECK(chip.n == 1 && chip.log[0].reg == 0x30 && chip.log[0].val == 0xBFF1);
	CHECK(chip.protocol_errors == 0);
	// The DM-32UV's set has none: idle first
	bk48xx_attach_setup(&dev, bus(), &bk4819_setup_direct);
	chip.n = 0;
	bk48xx_dmr_burst(&dev, true, BK48XX_BW_DMR);
	CHECK(chip.n >= 2 && chip.log[0].reg == 0x30 && chip.log[0].val == 0);
}

// The AF level into the modem (0x48) in DMR, per set: 8 in bits 3:0 for the default set (BK4819_DMR_AF_LEVEL), the
// set-B tables' own words, and each set's FM word back on leaving DMR
static void test_dmr_af_level(void)
{
	static const struct { const bk48xx_setup_t *v; uint16_t dmr, fm; } sets[] = {
		{ &bk4819_setup_direct, 0xBBB8, 0xBBBF },
		{ &bk4829_setup, 0xB2F8, 0xB386 },
		{ &test_b_plain, 0xB2F5, 0xB386 },
		{ &test_b_air, 0xB2FF, 0xB386 },
	};
	for (size_t i = 0; i < sizeof sets / sizeof sets[0]; i++) {
		bk48xx_t dev;
		reset_chip();
		bk48xx_attach_setup(&dev, bus(), sets[i].v);
		bk48xx_init(&dev);
		bk48xx_set_mode(&dev, BK48XX_MODE_DMR);
		CHECK(chip.regs[0x48] == sets[i].dmr);
		bk48xx_set_mode(&dev, BK48XX_MODE_FM);
		CHECK(chip.regs[0x48] == sets[i].fm);
	}
}

// The TX DC filter (0x7E bits 5:3) in DMR, never 15 Hz (111), which flipped bits of each burst's first voice frame, nor
// bypassed (000). The default set takes 30 Hz (110), as a repeater lost symbols after its own bursts at 120 Hz (100). The
// two set-up B radios take 120 Hz, not measured there against 30 Hz. FM keeps its own word (hardware-dm32.md 8.2)
static void test_dmr_tx_dc_filter(void)
{
	bk48xx_t dev;
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &bk4819_setup_direct);
	bk48xx_init(&dev);
	bk48xx_set_mode(&dev, BK48XX_MODE_DMR);
	CHECK(((chip.regs[0x7E] >> 3) & 7u) == 6u);
	CHECK(chip.regs[0x7E] == 0xB037);
	bk48xx_set_mode(&dev, BK48XX_MODE_FM);
	CHECK(chip.regs[0x7E] == 0x302E);
	const bk48xx_setup_t *b[] = { &test_b_air, &test_b_gated };
	for (int i = 0; i < 2; i++) {
		bk48xx_attach_setup(&dev, bus(), b[i]);
		bk48xx_set_mode(&dev, BK48XX_MODE_DMR);
		CHECK(chip.regs[0x7E] == 0xB027);
		bk48xx_set_mode(&dev, BK48XX_MODE_FM);
		CHECK(chip.regs[0x7E] == 0x302E);
	}
}

// A split DMR channel (RX 443.700 / TX 448.700): the burst switch moves the synthesizer to the TX frequency for a
// burst and back to the RX frequency after it. Simplex: no frequency frames (issue 72: the radio stayed on the TX
// frequency between bursts and never heard the hotspot's downlink)
static void test_burst_split(void)
{
	const bk48xx_setup_t *vars[] = { &bk4819_setup_direct, &bk4829_setup };
	for (unsigned i = 0; i < 2; i++) {
		bk48xx_t dev;
		reset_chip();
		bk48xx_attach_setup(&dev, bus(), vars[i]);
		bk48xx_set_freq(&dev, 443700000u);
		chip.n = 0;
		bk48xx_dmr_burst_at(&dev, true, BK48XX_BW_DMR, 448700000u);
		CHECK(chip.regs[0x38] == (uint16_t)(44870000u & 0xFFFFu) && chip.regs[0x39] == (44870000u >> 16));
		CHECK(chip.log[0].reg == 0x30 && chip.log[0].val == 0);	// idle first, then the frequency
		CHECK(chip.log[chip.n - 1].reg == 0x30 || chip.log[chip.n - 1].reg == 0x52);
		chip.n = 0;
		bk48xx_dmr_burst_at(&dev, false, BK48XX_BW_DMR, 443700000u);
		CHECK(chip.regs[0x38] == (uint16_t)(44370000u & 0xFFFFu) && chip.regs[0x39] == (44370000u >> 16));
		// Already on that frequency (simplex, or the second burst of a pair on one frequency): only the switch
		int n_switch = chip.n;
		chip.n = 0;
		bk48xx_dmr_burst_at(&dev, false, BK48XX_BW_DMR, 443700000u);
		CHECK(chip.n > 0 && chip.n < n_switch);
		for (int k = 0; k < chip.n; k++) {
			CHECK(chip.log[k].reg != 0x38 && chip.log[k].reg != 0x39);
		}
		// hz 0: never retunes
		chip.n = 0;
		bk48xx_dmr_burst_at(&dev, true, BK48XX_BW_DMR, 0);
		for (int k = 0; k < chip.n; k++) {
			CHECK(chip.log[k].reg != 0x38 && chip.log[k].reg != 0x39);
		}
		CHECK(chip.protocol_errors == 0);
	}
}

// The lock poll (0x0C bit 9) and set-up B's two DMR word sets: the newer DM-32UV RF section's differs from the DM-1801
// Pro's only in 0x47 / 0x48 (hardware-dm32.md 8.10)
static void test_setup_b(void)
{
	bk48xx_t dev;
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &test_b_air);
	chip.regs[0x0C] = 0x0280;
	CHECK(bk48xx_pll_locked(&dev, 0));
	chip.regs[0x0C] = 0x0080;
	CHECK(!bk48xx_pll_locked(&dev, 3));
	chip.regs[0x0C] = 0x0200;
	CHECK(bk48xx_pll_locked(&dev, 3));
	chip.regs[0x0C] = 0xFFFF;		// an idle bus, not a lock
	CHECK(!bk48xx_pll_locked(&dev, 3));
	chip.regs[0x0C] = 0x0200;

	// 0x48's AF level nibble at its top: at B2FD a hotspot's MS bursts gave the modem no sync (bk4829_setup.c)
	bk48xx_set_mode(&dev, BK48XX_MODE_DMR);
	CHECK(chip.regs[0x47] == 0x6943 && chip.regs[0x48] == 0xB2FF);
	// Back to FM: the FM table's own 0x48, so the DMR level never reaches FM receive
	bk48xx_set_mode(&dev, BK48XX_MODE_FM);
	CHECK(chip.regs[0x48] == 0xB386);
	bk48xx_attach_setup(&dev, bus(), &test_b_plain);
	bk48xx_set_mode(&dev, BK48XX_MODE_DMR);
	CHECK(chip.regs[0x47] == 0x0140 && chip.regs[0x48] == 0xB2F5);
	bk48xx_attach_setup(&dev, bus(), &test_b_gated);
	bk48xx_set_mode(&dev, BK48XX_MODE_DMR);
	CHECK(chip.regs[0x47] == 0x6943 && chip.regs[0x48] == 0xB2F8);	// the lower DMR level
	CHECK(chip.regs[0x73] == 0x6691);	// and the AFC off in DMR, on again in FM
	bk48xx_set_mode(&dev, BK48XX_MODE_FM);
	CHECK(chip.regs[0x73] == 0x6681);
	CHECK(test_b_plain.chip == &bk4829_chip && test_b_gated.chip == &bk4829_chip && test_b_air.chip == &bk4829_chip);
	CHECK(chip.protocol_errors == 0);
}

#if CONFIG_AIR
// A P25 or NXDN session's receive words (bk48xx_set_air): over the DMR table while it lasts, what was there back after
// it, a mode change ending it, and 0x43 by set-up and kind (hardware-dm32.md 8.10, hardware-dm36.md 8.5)
static void test_air_words(void)
{
	static const uint8_t reg[5] = { 0x48, 0x13, 0x4F, 0x73, 0x7E };
	static const uint16_t air[5] = { 0xB2F2, 0x03FF, 0x3630, 0x6691, 0xB03F };
	static const uint16_t dmr[5] = { 0xB2FF, 0x03DF, 0x2A28, 0x6681, 0xB027 };
	bk48xx_t dev;
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &test_b_air);
	bk48xx_init(&dev);
	bk48xx_set_mode(&dev, BK48XX_MODE_DMR);
	CHECK(bk48xx_dmr_bw(&dev) == 0x3048);
	bk48xx_set_air(&dev, BK48XX_AIR_OFF);	// none open: nothing to write
	for (int i = 0; i < 5; i++) {
		CHECK(chip.regs[reg[i]] == dmr[i]);
	}
	bk48xx_set_air(&dev, BK48XX_AIR_C4FM);
	for (int i = 0; i < 5; i++) {
		CHECK(chip.regs[reg[i]] == air[i]);
	}
	CHECK(bk48xx_dmr_bw(&dev) == 0x3028);
	// Another kind, a retune and a burst's switches keep them; the saved words stay the DMR table's
	bk48xx_set_air(&dev, BK48XX_AIR_OTHER);
	CHECK(bk48xx_dmr_bw(&dev) == 0x3028);
	bk48xx_set_freq(&dev, 438500000u);
	bk48xx_set_state(&dev, BK48XX_STATE_RX);
	bk48xx_dmr_burst(&dev, true, bk48xx_dmr_bw(&dev));
	bk48xx_dmr_burst(&dev, false, bk48xx_dmr_bw(&dev));
	for (int i = 0; i < 5; i++) {
		CHECK(chip.regs[reg[i]] == air[i]);
	}
	bk48xx_set_air(&dev, BK48XX_AIR_OFF);
	for (int i = 0; i < 5; i++) {
		CHECK(chip.regs[reg[i]] == dmr[i]);
	}
	bk48xx_set_air(&dev, BK48XX_AIR_OTHER);
	bk48xx_set_mode(&dev, BK48XX_MODE_FM);
	CHECK(chip.regs[0x48] == 0xB386 && chip.regs[0x13] == 0x03DF && chip.regs[0x4F] == 0x2A28 && chip.regs[0x73] == 0x6681);
	CHECK(bk48xx_dmr_bw(&dev) == 0x3048);
	CHECK(chip.protocol_errors == 0);

	// The lower DMR level's set-up keeps its receive words: the filter only for C4FM, and the TX DC filter
	bk48xx_attach_setup(&dev, bus(), &test_b_gated);
	bk48xx_set_mode(&dev, BK48XX_MODE_DMR);
	bk48xx_set_air(&dev, BK48XX_AIR_C4FM);
	CHECK(chip.regs[0x48] == 0xB2F8 && chip.regs[0x7E] == 0xB03F && bk48xx_dmr_bw(&dev) == 0x3028);
	bk48xx_set_air(&dev, BK48XX_AIR_OTHER);
	CHECK(chip.regs[0x48] == 0xB2F8 && bk48xx_dmr_bw(&dev) == 0x3048);
	bk48xx_set_air(&dev, BK48XX_AIR_OFF);
	CHECK(chip.regs[0x7E] == 0xB027);
	// Set-up A: the TX DC filter alone, and the DMR receive filter
	bk48xx_attach_setup(&dev, bus(), &bk4819_setup_direct);
	bk48xx_set_mode(&dev, BK48XX_MODE_DMR);
	CHECK(chip.regs[0x7E] == 0xB037);
	chip.regs[0x7E] = 0xB7F7;	// as it reads after 0xB037: the table's word comes back, not this one
	for (bk48xx_air_t a = BK48XX_AIR_C4FM; a <= BK48XX_AIR_OTHER; a++) {
		bk48xx_set_air(&dev, a);
		CHECK(chip.regs[0x7E] == 0xB03F && chip.regs[0x48] == 0xBBB8 && bk48xx_dmr_bw(&dev) == 0x4048);
	}
	bk48xx_set_air(&dev, BK48XX_AIR_OFF);
	CHECK(chip.regs[0x7E] == 0xB037);
	chip.n = 0;
	// A board with no_air = true suppresses the chip's default air words and C4FM filter
	bk48xx_attach_setup(&dev, bus(), &test_b_plain);
	bk48xx_set_air(&dev, BK48XX_AIR_C4FM);
	CHECK(chip.n == 0 && bk48xx_dmr_bw(&dev) == bk4829_setup.chip->bw_dmr);
}
#endif

// bk48xx_detect against a section that locks on some set-ups only, after some reads of 0x0C
static bk48xx_t det_dev;
static const bk48xx_setup_t *det_locks[2];	// the set-ups that lock this section
static const bk48xx_setup_t *det_last;
static unsigned det_reads, det_slow;		// reads since the set-up changed; reads before det_locks[0] locks
static const uint16_t *det_seq;			// set: 0x0C reads in turn (a bit that flickers)

static uint16_t det_css(void)
{
	if (det_seq) {
		return *det_seq++;
	}
	if (det_dev.setup != det_last) {
		det_last = det_dev.setup;
		det_reads = 0;
	}
	det_reads++;
	bool ok = (det_dev.setup == det_locks[0] && det_reads > det_slow) || det_dev.setup == det_locks[1];
	return ok ? BK48XX_CSS_PLL_LOCK : 0;
}

static uint8_t detect(const bk48xx_setup_t *l0, const bk48xx_setup_t *l1, unsigned slow)
{
	static const bk48xx_setup_t *const v[] = { &bk4819_setup_direct, &test_b_air };
	reset_chip();
	chip.css = det_css;
	det_locks[0] = l0;
	det_locks[1] = l1;
	det_last = NULL;
	det_slow = slow;
	uint8_t i = bk48xx_detect(&det_dev, bus(), v, 2, 145000000u, 20);
	CHECK(chip.protocol_errors == 0);
	return i;
}

// By the chip's ID: the listed set-up when it locks, the lock detection when the ID didn't read, none for another ID
static uint8_t detect_id_slow(uint16_t id, const bk48xx_setup_t *l0, const bk48xx_setup_t *l1, unsigned slow)
{
	static const bk48xx_part_t parts[] = {
		{ 0x4819, &bk4819_setup_direct },
		{ 0x4829, &test_b_air },
	};
	reset_chip();
	chip.css = det_css;
	det_locks[0] = l0;
	det_locks[1] = l1;
	det_last = NULL;
	det_slow = slow;
	uint8_t i = bk48xx_detect_id(&det_dev, bus(), id, parts, 2, 145000000u, 20);
	CHECK(chip.protocol_errors == 0);
	return i;
}

static uint8_t detect_id(uint16_t id, const bk48xx_setup_t *l0, const bk48xx_setup_t *l1)
{
	return detect_id_slow(id, l0, l1, 0);
}

static void test_detect_id(void)
{
	const bk48xx_setup_t *a = &bk4819_setup_direct, *b = &test_b_air;
	// Both set-ups lock the section: the ID picks, not the order
	CHECK(detect_id(0x4829, a, b) == 1 && det_dev.setup == b);
	CHECK(detect_id(0x4819, a, b) == 0 && det_dev.setup == a);
	// The ID's set-up doesn't lock: none, left on the first, receive only
	CHECK(detect_id(0x4829, a, NULL) == 2 && det_dev.setup == a && chip.regs[BK48XX_REG_STATE] != BK48XX_STATE_TX);
	// Slow to lock at power-on: a longer wait, still the ID's set-up
	CHECK(detect_id_slow(0x4819, a, b, 30) == 0 && det_dev.setup == a);
	// An ID no set-up is listed for: none, whatever locks
	CHECK(detect_id(0x6818, a, b) == 2 && det_dev.setup == a);
	// No answer: the lock detection, as before
	CHECK(detect_id(0xFFFF, NULL, b) == 1 && det_dev.setup == b);
	CHECK(detect_id(0x0000, a, b) == 0 && det_dev.setup == a);
	chip.css = NULL;
}

static void test_detect(void)
{
	const bk48xx_setup_t *a = &bk4819_setup_direct, *b = &test_b_air;
	// Both lock the classic section, so the default is taken; only B locks the newer one; neither: none, left on A
	CHECK(detect(a, b, 0) == 0 && det_dev.setup == a);
	CHECK(detect(b, NULL, 0) == 1 && det_dev.setup == b);
	CHECK(detect(NULL, NULL, 0) == 2 && det_dev.setup == a && chip.regs[BK48XX_REG_STATE] != BK48XX_STATE_TX);
	// The default locks only after the first wait: B locks too, so A gets a longer try and is taken
	CHECK(detect(a, b, 25) == 0 && det_dev.setup == a);
	// Slower than the longer try as well: taken as B
	CHECK(detect(a, b, 70) == 1 && det_dev.setup == b);
	// A lock bit set once while settling is no lock
	static const uint16_t flicker[] = { BK48XX_CSS_PLL_LOCK, 0, 0, 0, 0 };
	reset_chip();
	chip.css = det_css;
	det_seq = flicker;
	bk48xx_attach_setup(&det_dev, bus(), &bk4819_setup_direct);
	CHECK(!bk48xx_pll_locked(&det_dev, 2));
	static const uint16_t settle[] = { BK48XX_CSS_PLL_LOCK, 0, BK48XX_CSS_PLL_LOCK, BK48XX_CSS_PLL_LOCK,
					   BK48XX_CSS_PLL_LOCK };
	det_seq = settle;
	CHECK(bk48xx_pll_locked(&det_dev, 2));
	det_seq = NULL;
	chip.css = NULL;
}

// FM transmit on both set-ups: 0x24 = 0 after the set-up's table, 0x40 from the set-up's base plus the calibration
// byte, and the 0x50 TX audio words
static void test_fm_tx(void)
{
	bk48xx_t dev;
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &bk4819_setup_direct);
	chip.regs[0x24] = 0x8C7E;
	bk48xx_fm_tx_prepare(&dev);
	CHECK(chip.log[chip.n - 1].reg == 0x24 && chip.regs[0x24] == 0);
	bk48xx_fm_tx_cal(&dev, 0xE9);
	CHECK(chip.regs[0x40] == 0x34E9);
	bk48xx_tx_audio(&dev, true);
	CHECK(chip.regs[0x50] == 0x3B18);
	bk48xx_tx_audio(&dev, false);
	CHECK(chip.regs[0x50] == 0xBB18);

	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &bk4829_setup);
	chip.regs[0x24] = 0x8C7E;
	bk48xx_fm_tx_prepare(&dev);
	CHECK(chip.n == 1 && chip.regs[0x24] == 0);	// set-up B has no table of its own
	bk48xx_fm_tx_cal(&dev, 0x90);
	CHECK(chip.regs[0x40] == 0x3510);		// 0x3480 + 0x90: a sum, the carry reaches bit 8
	CHECK(test_b_air.chip->r40_tx == bk4829_setup.chip->r40_tx);
	// A second key-up before any receive keeps the receive word; the RX state puts it back, once
	bk48xx_set_state(&dev, BK48XX_STATE_TX);
	bk48xx_fm_tx_prepare(&dev);
	bk48xx_set_state(&dev, BK48XX_STATE_RX);
	CHECK(chip.regs[0x24] == 0x8C7E);
	int n = chip.n;
	bk48xx_set_state(&dev, BK48XX_STATE_RX);
	bool rewritten = false;
	for (int i = n; i < chip.n; i++) {
		rewritten |= chip.log[i].reg == 0x24;
	}
	CHECK(!rewritten);
	CHECK(chip.protocol_errors == 0);
}

// The receive gain table (hardware-dm32.md 8.4): set-up A's word by frequency, written at every entry to RX and every
// mode change, back after FM TX and after AM; AM's own loop keeps 0x13 in AM. Set-up B has no table and writes none
static uint16_t gain_written(int from)
{
	for (int i = chip.n - 1; i >= from; i--) {
		if (chip.log[i].reg == BK48XX_REG_GAIN) {
			return chip.log[i].val;
		}
	}
	return 0;
}

static void test_rx_gain(void)
{
	uint16_t w = 0;
	CHECK(!bk48xx_rx_gain_word(&bk4819_setup_direct, 92725000u, &w));
	const bk48xx_setup_t *a = &test_bk4819_cal;
	CHECK(bk48xx_rx_gain_word(a, 0, &w) && w == 0x037E);
	CHECK(bk48xx_rx_gain_word(a, 14653500u, &w) && w == 0x037E);
	CHECK(bk48xx_rx_gain_word(a, 43028750u, &w) && w == 0x037E);
	CHECK(bk48xx_rx_gain_word(a, 76099999u, &w) && w == 0x037E);
	CHECK(bk48xx_rx_gain_word(a, 76100000u, &w) && w == 0x03FF);
	CHECK(bk48xx_rx_gain_word(a, 92725000u, &w) && w == 0x03FF);
	CHECK(bk48xx_rx_gain_word(a, 112000000u, &w) && w == 0x03FF);
	for (uint8_t i = 1; i < a->rx_band_n; i++) {
		CHECK(a->rx_band[i].mhz > a->rx_band[i - 1].mhz);
	}
	CHECK(a->rx_band[0].mhz == 0);
	w = 0x1234;
	CHECK(!bk48xx_rx_gain_word(&bk4829_setup, 92725000u, &w) && w == 0x1234);
	CHECK(!bk48xx_rx_gain_word(&test_b_air, 92725000u, &w));
	CHECK(!bk48xx_rx_gain_word(&test_b_gated, 92725000u, &w));

	bk48xx_t dev;
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &test_bk4819_cal);
	bk48xx_init(&dev);
	bk48xx_set_mode(&dev, BK48XX_MODE_FM);
	// Tune into the hot band, then out of it
	int n = chip.n;
	bk48xx_set_freq(&dev, 927250000u);
	bk48xx_set_state(&dev, BK48XX_STATE_RX);
	CHECK(gain_written(n) == 0x03FF && chip.regs[BK48XX_REG_GAIN] == 0x03FF);
	n = chip.n;
	bk48xx_set_freq(&dev, 430287500u);
	bk48xx_set_state(&dev, BK48XX_STATE_RX);
	CHECK(gain_written(n) == 0x037E);
	// A mode change: the DMR and FM tables write the normal word, the table's follows
	bk48xx_set_freq(&dev, 927250000u);
	bk48xx_set_state(&dev, BK48XX_STATE_RX);
	bk48xx_set_mode(&dev, BK48XX_MODE_DMR);
	CHECK(chip.regs[BK48XX_REG_GAIN] == 0x03FF);
	bk48xx_set_mode(&dev, BK48XX_MODE_FM);
	CHECK(chip.regs[BK48XX_REG_GAIN] == 0x03FF);
	// FM TX doesn't need the word; the next RX state has it again
	bk48xx_fm_tx_prepare(&dev);
	bk48xx_set_state(&dev, BK48XX_STATE_TX);
	chip.regs[BK48XX_REG_GAIN] = 0;
	bk48xx_set_state(&dev, BK48XX_STATE_RX);
	CHECK(chip.regs[BK48XX_REG_GAIN] == 0x03FF);
	// DMR per-burst switching writes no gain word
	n = chip.n;
	bk48xx_dmr_burst_at(&dev, true, BK48XX_BW_DMR, 927250000u);
	bk48xx_dmr_burst_at(&dev, false, BK48XX_BW_DMR, 927250000u);
	CHECK(gain_written(n) == 0);
#if CONFIG_AM_RX
	// AM: full gain and its loop; none of the table's writes reach 0x13 meanwhile
	bk48xx_set_freq(&dev, 120000000u);
	bk48xx_set_state(&dev, BK48XX_STATE_RX);
	bk48xx_set_am(&dev, true);
	CHECK(chip.regs[BK48XX_REG_GAIN] == BK48XX_GAIN_AM_FULL);
	n = chip.n;
	bk48xx_set_freq(&dev, 925000000u);
	bk48xx_set_state(&dev, BK48XX_STATE_RX);
	CHECK(gain_written(n) == 0);
	// Leaving AM gives the table's word for where it is, not the tables' normal one
	bk48xx_set_am(&dev, false);
	CHECK(chip.regs[BK48XX_REG_GAIN] == 0x03FF);
#endif
	CHECK(chip.protocol_errors == 0);

	// Set-up B: the tables' own word (init's 0x03DF) everywhere
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &test_b_air);
	bk48xx_init(&dev);
	bk48xx_set_mode(&dev, BK48XX_MODE_FM);
	n = chip.n;
	bk48xx_set_freq(&dev, 927250000u);
	bk48xx_set_state(&dev, BK48XX_STATE_RX);
	CHECK(gain_written(n) == 0 && chip.regs[BK48XX_REG_GAIN] == 0x03DF);
}

// The quietest no-signal reading seen on set-up A (hardware-dm32.md 8.4): level 1 must neither open nor hold there
#define IDLE_NOISE_MIN	57

// The highest raw reading a level opens on under a calibration: the core opens on a mapped reading under the level's
// line (radio_squelch.h)
static int open_raw(bk48xx_sq_cal_t c, uint8_t level, uint8_t extra)
{
	int top = -1;
	for (int raw = 0; raw < 256; raw++) {
		if (bk48xx_noise_map(c, (uint8_t)raw) < radio_squelch_open_below(level) + extra) {
			top = raw;
		}
	}
	return top;
}

// The squelch calibration (bk48xx_noise_dev, hardware-dm32.md 8.4): the readings levels 1, 5 and 9 open under land on
// the core's lines, every level opens on a lower reading than the one before (two never share a reading), and level 1
// holds at least 3 counts under the quietest no-signal reading, for whichever filter width the chip reports
// (weak_rssi); a band without one, AM and set-up B keep the fixed offset
static void test_squelch_cal(void)
{
	CHECK(BK48XX_NOISE_L1 == radio_squelch_open_below(1) && BK48XX_NOISE_L5 == radio_squelch_open_below(5));
	CHECK(BK48XX_NOISE_L9 == radio_squelch_open_below(9));
	const bk48xx_setup_t *a = &test_bk4819_cal;
	for (uint8_t i = 0; i < a->rx_band_n; i++) {
		const bk48xx_rx_band_t *row = &a->rx_band[i];
		const bk48xx_sq_cal_t *cals[2] = { &row->weak, &row->normal };
		for (int k = 0; k < 2; k++) {
			bk48xx_sq_cal_t c = *cals[k];
			if (c.l1 == 0) {
				continue;
			}
			CHECK(c.l1 > c.l5 && c.l5 > c.l9);
			CHECK(bk48xx_noise_map(c, c.l1) == BK48XX_NOISE_L1 && bk48xx_noise_map(c, c.l1 - 1) < BK48XX_NOISE_L1);
			CHECK(bk48xx_noise_map(c, c.l5) == BK48XX_NOISE_L5 && bk48xx_noise_map(c, c.l5 - 1) < BK48XX_NOISE_L5);
			CHECK(bk48xx_noise_map(c, c.l9) == BK48XX_NOISE_L9 && bk48xx_noise_map(c, c.l9 - 1) < BK48XX_NOISE_L9);
			uint8_t last = 0;
			for (int raw = 0; raw < 256; raw++) {
				uint8_t v = bk48xx_noise_map(c, (uint8_t)raw);
				CHECK(v >= last);
				last = v;
			}
			CHECK(bk48xx_noise_map(c, 0) < radio_squelch_open_below(9));
			CHECK(bk48xx_noise_map(c, 255) == 255);
			CHECK(open_raw(c, 1, 0) == c.l1 - 1);
			for (uint8_t lv = 2; lv <= 9; lv++) {
				CHECK(open_raw(c, lv, 0) < open_raw(c, lv - 1, 0));
			}
			if (k == 0) {
				CHECK(open_raw(c, 1, RADIO_SQL_HYST_DB) + 3 <= IDLE_NOISE_MIN);
			}
		}
	}
	// A hand-made calibration: each segment straight, rounded down, and carried on past its ends
	bk48xx_sq_cal_t c = { 52, 42, 28 };
	CHECK(bk48xx_noise_map(c, 51) == 62);		// 52 + 12 x 9 / 10 = 62.8
	CHECK(bk48xx_noise_map(c, 47) == 58);		// 52 + 12 x 5 / 10
	CHECK(bk48xx_noise_map(c, 41) == 51);		// 52 - 12 / 14 = 51.14
	CHECK(bk48xx_noise_map(c, 62) == 76);		// 10 counts over level 1's reading: 12 over its line
	CHECK(bk48xx_noise_map(c, 27) == 39);		// 40 - 12 / 14 = 39.14
	CHECK(bk48xx_noise_map(c, 14) == 28);		// 14 counts under level 9's reading: 12 under its line
	CHECK(open_raw(c, 1, 0) == 51 && open_raw(c, 2, 0) == 49 && open_raw(c, 3, 0) == 46);

	// The width in use picks the calibration; AM and a band without one keep the offset
	bk48xx_t dev;
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &test_bk4819_cal);
	bk48xx_init(&dev);
	bk48xx_set_mode(&dev, BK48XX_MODE_FM);
	bk48xx_set_freq(&dev, 430287500u);
	bk48xx_set_state(&dev, BK48XX_STATE_RX);
	const bk48xx_rx_band_t *row = bk48xx_rx_band(a, 43028750u);
	CHECK(row != NULL && row->weak.l1 != 0 && row->normal.l1 != 0);
	CHECK(bk48xx_noise_dev(&dev, row->weak.l1, BK48XX_CSS_WEAK) == BK48XX_NOISE_L1);
	CHECK(bk48xx_noise_dev(&dev, row->normal.l9, 0) == BK48XX_NOISE_L9);
	CHECK(bk48xx_noise_dev(&dev, 0xAB00u | row->weak.l9, BK48XX_CSS_WEAK | BK48XX_CSS_PLL_LOCK) == BK48XX_NOISE_L9);
	bk48xx_t b;
	reset_chip();
	bk48xx_attach_setup(&b, bus(), &bk4829_setup);
	bk48xx_init(&b);
	bk48xx_set_freq(&b, 430287500u);
	CHECK(bk48xx_noise_dev(&b, 40, BK48XX_CSS_WEAK) == bk48xx_noise(40));
#if CONFIG_AM_RX
	bk48xx_set_freq(&dev, 120000000u);
	bk48xx_set_state(&dev, BK48XX_STATE_RX);
	bk48xx_set_am(&dev, true);
	CHECK(bk48xx_noise_dev(&dev, 40, BK48XX_CSS_WEAK) == bk48xx_noise(40));
	bk48xx_set_am(&dev, false);
#endif
}

// The chip identity: names by register 0x00, every part accepted without a board list, the support line's text
static void test_chip_id(void)
{
	CHECK(strcmp(bk48xx_id_name(0x4819), "BK4819") == 0 && strcmp(bk48xx_id_name(0x4829), "BK4829") == 0);
	CHECK(strcmp(bk48xx_id_name(0x6818), "FD6818") == 0 && bk48xx_id_name(0x1234) == NULL);
	CHECK(bk48xx_id_accepted(0x4819) && bk48xx_id_accepted(0x4829) && bk48xx_id_accepted(0x6818));
	CHECK(!bk48xx_id_accepted(0x0000) && !bk48xx_id_accepted(0xFFFF));
	char t[BK48XX_ID_TEXT];
	bk48xx_id_text(t, (bk48xx_id_t){ 0x4819, 0x0006 });
	CHECK(strcmp(t, "BK4819 id 4819 rev 0006") == 0);
	bk48xx_id_text(t, (bk48xx_id_t){ 0xFFFF, 0xFFFF });
	CHECK(strcmp(t, "unknown id FFFF rev FFFF") == 0 && strlen(t) + 1u == BK48XX_ID_TEXT);
}

// The two mute methods: 0x50 bit 15, or the tone generator's TX state with 0x50 left on (only in TX)
static void test_mute_method(void)
{
	bk48xx_t dev;
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &bk4829_setup);
	bk48xx_set_state(&dev, BK48XX_STATE_TX);
	bk48xx_tx_audio(&dev, false);
	CHECK(chip.regs[BK48XX_REG_TX_AUDIO] == 0xBB18 && chip.regs[BK48XX_REG_STATE] == BK48XX_STATE_TX);
	bk48xx_mute_method = BK48XX_MUTE_STATE;
	bk48xx_tx_audio(&dev, false);
	CHECK(chip.regs[BK48XX_REG_TX_AUDIO] == 0x3B18 && chip.regs[BK48XX_REG_STATE] == 0xC3FA);
	bk48xx_tx_audio(&dev, true);
	CHECK(chip.regs[BK48XX_REG_TX_AUDIO] == 0x3B18 && chip.regs[BK48XX_REG_STATE] == BK48XX_STATE_TX);
	bk48xx_set_state(&dev, BK48XX_STATE_IDLE);
	bk48xx_tx_audio(&dev, false);	// out of TX: the state stays
	CHECK(chip.regs[BK48XX_REG_STATE] == BK48XX_STATE_IDLE);
	// A mute set outside TX holds: the next key-up and each DMR burst key muted, until the unmute
	bk48xx_set_state(&dev, BK48XX_STATE_TX);
	CHECK(chip.regs[BK48XX_REG_STATE] == 0xC3FA);
	bk48xx_dmr_burst_at(&dev, false, dev.setup->chip->bw_dmr, 43850000u);
	bk48xx_dmr_burst_at(&dev, true, dev.setup->chip->bw_dmr, 43850000u);
	CHECK(chip.regs[BK48XX_REG_STATE] == 0xC3FA);
	bk48xx_tx_audio(&dev, true);	// the unmute from the muted TX state (APRS end)
	CHECK(chip.regs[BK48XX_REG_STATE] == BK48XX_STATE_TX);
	bk48xx_set_state(&dev, BK48XX_STATE_IDLE);
	bk48xx_mute_method = BK48XX_MUTE_TX_AUDIO;
}

// The crystal word is written once at init and no tune changes it
static void test_xtal_word(void)
{
	bk48xx_t dev;
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &bk4819_setup_direct);
	bk48xx_init(&dev);
	CHECK(chip.regs[BK4819_REG_XTAL] == BK4819_XTAL_WORD);
	chip.n = 0;
	bk48xx_set_freq(&dev, 438500000u);
	bk48xx_set_freq(&dev, 145100000u);
	for (int i = 0; i < chip.n; i++)
		CHECK(chip.log[i].reg != BK4819_REG_XTAL);
	CHECK(chip.regs[BK4819_REG_XTAL] == BK4819_XTAL_WORD);
}


// Synthetic board config: verifies every bk48xx_setup_t override takes effect and omitted fields keep defaults,
// and that dmr_af never overwrites an opening 0x47 = 0x0000 mute write.
static void test_synthetic_overrides(void)
{
	static const bk48xx_regval_t custom_fm_extra[] = { { 0x73, 0x6691 } };
	static const bk48xx_regval_t custom_dmr_extra[] = { { 0x73, 0x6681 } };
	static const bk48xx_setup_t bk19_ovr = {
		.chip = &bk4819_chip_direct,
		.dmr_af = 0x6943u,
		.dmr_vol = 0xBBBCu,
		.dmr_dc = 0xB027u,
	};
	bk48xx_t dev;
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &bk19_ovr);
	bk48xx_set_mode(&dev, BK48XX_MODE_DMR);
	// First write of BK4819 dmr_table is { 0x47, 0x0000 } (mute) — must remain 0x0000, not 0x6943!
	CHECK(chip.log[0].reg == 0x47 && chip.log[0].val == 0x0000);
	CHECK(chip.regs[0x47] == 0x6943 && chip.regs[0x48] == 0xBBBC && chip.regs[0x7E] == 0xB027);
#if CONFIG_AIR
	bk48xx_set_air(&dev, BK48XX_AIR_C4FM);
	CHECK(chip.regs[0x7E] == 0xB03F);
	bk48xx_set_air(&dev, BK48XX_AIR_OFF);
	CHECK(chip.regs[0x7E] == 0xB027);	// restores board's dmr_dc, not chip default 0xB037
#endif

	static const bk48xx_setup_t bk29_ovr = {
		.chip = &bk4829_chip,
		.fm_af = 0x6042u,
		.fm_extra = custom_fm_extra, .fm_extra_n = 1,
		.dmr_vol = 0xB2F4u,
		.dmr_extra = custom_dmr_extra, .dmr_extra_n = 1,
		.no_air = true,
	};
	reset_chip();
	bk48xx_attach_setup(&dev, bus(), &bk29_ovr);
	bk48xx_set_mode(&dev, BK48XX_MODE_FM);
	CHECK(chip.regs[0x47] == 0x6042 && chip.regs[0x73] == 0x6691);
	bk48xx_af_mute(&dev, false);
	CHECK(chip.regs[0x47] == 0x6142);	// unmutes preserving board's fm_af base bits
	bk48xx_set_mode(&dev, BK48XX_MODE_DMR);
	CHECK(chip.regs[0x47] == 0x6943 && chip.regs[0x48] == 0xB2F4 && chip.regs[0x7E] == 0xB027 && chip.regs[0x73] == 0x6681);
#if CONFIG_AIR
	int n = chip.n;
	bk48xx_set_air(&dev, BK48XX_AIR_C4FM);
	CHECK(chip.n == n);			// no_air suppresses chip->air
#endif
	CHECK(chip.protocol_errors == 0);
}

int main(void)
{
	test_chip_id();
	test_xtal_word();
	test_mute_method();
	test_detect_id();
	test_synthetic_overrides();
	test_rx_gain();
	test_squelch_cal();
	test_fm_tx();
	test_setup_b();
#if CONFIG_AIR
	test_air_words();
#endif
	test_detect();
	test_burst_split();
	test_dm1801pro();
	test_burst_tables();
	test_dmr_af_level();
	test_dmr_tx_dc_filter();
	test_helpers();
	test_frames();
	test_sequences();
	test_rx_tones();
	test_dmr_tone_off();
	test_rx_sleep();
	test_am();
	test_am_setup_b();
	test_af_mute();
	test_am_agc();
	test_am_noise();
	if (failures) {
		printf("bk48xxTest: %d failures\n", failures);
		return 1;
	}
	printf("bk48xxTest: all passed\n");
	return 0;
}
