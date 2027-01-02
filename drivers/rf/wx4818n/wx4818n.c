// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// WX4818N-class transceiver (wx4818n.h). The register meanings in the comments are inferred
#include "wx4818n.h"
#include "rf/subaudio/subaudio.h"

#define MHZ(x)		((uint32_t)(x) * 1000000u)

static void wr(wx4818n_t *c, uint8_t reg, uint16_t val)
{
	rfbus_write(c->bus, reg, val);
}

// ---- Pure parts ----

void wx4818n_freq_regs(uint32_t hz, uint16_t *hi, uint16_t *lo)
{
	uint32_t w = (hz + 5u) / 10u * 10u;
	*hi = (uint16_t)(w >> 16);
	*lo = (uint16_t)w;
}

uint16_t wx4818n_ctcss_word(uint16_t hz_x10)
{
	return (uint16_t)(((uint64_t)hz_x10 << 21) / 1000000u);
}

// The CTCSS tones the detector has thresholds for (Hz x 10), and the 0x2E threshold word for each
static const uint16_t ctcss_tones[] = {
	625, 670, 693, 719, 744, 770, 797, 825, 854, 885, 915, 948, 974, 1000, 1035, 1072, 1109, 1148, 1188, 1230, 1273,
	1318, 1365, 1413, 1462, 1514, 1567, 1598, 1622, 1655, 1679, 1713, 1738, 1773, 1799, 1835, 1862, 1899, 1928, 1966,
	1995, 2035, 2065, 2107, 2181, 2257, 2291, 2336, 2418, 2503, 2541,
};
#define CTCSS_TONES	(sizeof(ctcss_tones) / sizeof(ctcss_tones[0]))

static const uint16_t ctcss_detect[CTCSS_TONES] = {
	0xE48A, 0xE48A, 0xE58C, 0xE58C, 0xE58C, 0xE58C, 0xE58C, 0xE58C, 0xE58C, 0xE58C, 0xE58C, 0xE58C, 0xE58C, 0xE58C,
	0xE78F, 0xE78F, 0xE812, 0xE812, 0xE812, 0xE812, 0xE812, 0xE994, 0xE994, 0xE994, 0xE994, 0xEA14, 0xE64F, 0xE54E,
	0xE54E, 0xE58F, 0xE58F, 0xE58F, 0xE5D0, 0xE5D0, 0xE5D0, 0xE611, 0xE611, 0xE693, 0xE693, 0xE693, 0xE693, 0xE714,
	0xE715, 0xEA15, 0xEA16, 0xE817, 0xE817, 0xEA17, 0xEA18, 0xE9D9, 0xE9D9,
};

uint16_t wx4818n_ctcss_detect(uint16_t hz_x10)
{
	size_t i = 0;
	while (i < CTCSS_TONES - 1u && ctcss_tones[i] < hz_x10) {
		i++;
	}
	return ctcss_detect[i];
}

// Tone words below this (about 131.8 Hz) take the low-tone mode
#define CTCSS_HIGH_FROM	0x0ACDu

uint16_t wx4818n_ctcss_mode(uint16_t w)
{
	return w < CTCSS_HIGH_FROM ? 0x0215u : 0x3215u;
}

uint16_t wx4818n_tone_word(uint16_t hz)
{
	return (uint16_t)((uint32_t)hz * 0x28F5u / 1000u);
}

uint16_t wx4818n_gpio_word(uint8_t idx, bool on)
{
	return (uint16_t)((uint16_t)(idx & 0xFu) << 12 | 0x40u | (on ? 1u : 0u));
}

// ---- Probe and init ----

#define PROBE_WORD	0xA888u

bool wx4818n_probe(rfbus_t *bus, unsigned tries)
{
	rfbus_write(bus, 0x50, 0x0001);
	rfbus_write(bus, 0x58, 0xF1F0);
	for (unsigned i = 0; i < tries; i++) {
		rfbus_write(bus, WX4818N_REG_PROBE, PROBE_WORD);
		rfbus_delay_ms(bus, 1);
		uint16_t v = rfbus_read(bus, WX4818N_REG_PROBE);
		rfbus_delay_ms(bus, 1);
		if (v == PROBE_WORD) {
			return true;
		}
	}
	return false;
}

void wx4818n_attach(wx4818n_t *c, rfbus_t *bus, bool lo)
{
	c->bus = bus;
	c->lo = lo;
	c->gpio = 0;
	c->gpio_written = 0;
	c->rssi_last = 0;
}

uint16_t wx4818n_init(wx4818n_t *c, const wx4818n_init_t *t)
{
	wr(c, 0x50, 0x0001);
	wr(c, 0x58, 0xF1F0);
	rfbus_write_table(c->bus, t->pre, t->n_pre);
	uint16_t rev = 0xFFFFu;
	if (t->r47_rev3 != 0 || t->r47_other != 0) {
		rev = rfbus_read(c->bus, WX4818N_REG_REV);
		wr(c, 0x47, rev == 3u ? t->r47_rev3 : t->r47_other);
	}
	rfbus_write_table(c->bus, t->post, t->n_post);
	return rev;
}

// ---- Register sequences ----

void wx4818n_run(wx4818n_t *c, uint16_t state)
{
	wr(c, WX4818N_REG_RUN, state);
}

void wx4818n_restart(wx4818n_t *c, uint16_t state)
{
	wr(c, WX4818N_REG_RUN, WX4818N_RUN_OFF);
	wr(c, WX4818N_REG_RUN, state);
}

void wx4818n_vco(wx4818n_t *c, uint32_t hz)
{
	bool low = hz < WX4818N_VCO_SPLIT_HZ;
	wr(c, 0x5E, low ? 0x0468u : 0x0569u);
	wr(c, 0x60, low ? 0x0306u : 0x0309u);
}

void wx4818n_tune(wx4818n_t *c, uint32_t hz)
{
	uint16_t hi, lo;
	wx4818n_freq_regs(hz, &hi, &lo);
	wr(c, WX4818N_REG_FREQ_HI, hi);
	wr(c, WX4818N_REG_FREQ_LO, lo);
}

void wx4818n_tune_lo(wx4818n_t *c, uint32_t hz)
{
	wx4818n_vco(c, hz);
	wx4818n_tune(c, hz);
}

void wx4818n_lo_on(wx4818n_t *c)
{
	wr(c, WX4818N_REG_OUT, 0);
	wx4818n_restart(c, WX4818N_RUN_LO);
}

// Two filter coefficient blocks (0x1C-0x1F, 0x20-0x23), one row per setting; only the rows the paths use
static const uint16_t eq_1c_rx[4] = { 0x810A, 0x3F0D, 0x80C3, 0x3F54 };
static const uint16_t eq_1c_tx[4] = { 0x80D8, 0x3F3F, 0x80F0, 0x3F27 };
static const uint16_t eq_20_rx[4] = { 0x8D15, 0x3B99, 0x8D90, 0x3B15 };
static const uint16_t eq_20_tx[4] = { 0x8D90, 0x3B15, 0x8D15, 0x3B99 };

static void eq(wx4818n_t *c, uint8_t first, const uint16_t v[4])
{
	for (uint8_t i = 0; i < 4u; i++) {
		wr(c, (uint8_t)(first + i), v[i]);
	}
}

#define R18_RX		0x006Eu		// 0x18 in the receive paths
#define R18_RX_DIGITAL	0x026Eu
static const rfbus_regval_t path_rx[] = {
	{ 0x11, 0x041A }, { 0x2B, 0x708D }, { 0x53, 0x773F }, { 0x26, 0x6468 }, { 0x27, 0x6080 }, { 0x27, 0x199C },
	{ 0x18, R18_RX }, { 0x24, 0xF4AF }, { 0x25, 0x0B56 }, { 0x32, 0x22A2 },
};
static const rfbus_regval_t path_tx[] = {
	{ 0x19, 0x0381 }, { 0x24, 0xA192 }, { 0x25, 0x2590 }, { 0x26, 0x0010 }, { 0x27, 0xA300 }, { 0x32, 0x0600 },
	{ 0x53, 0x7000 }, { 0x18, 0x0068 }, { 0x2B, 0x708D },
};
static const rfbus_regval_t path_rx_digital[] = {
	{ 0x2B, 0x708D }, { 0x18, R18_RX_DIGITAL }, { 0x24, 0xF4AF }, { 0x25, 0x0B56 }, { 0x26, 0x6068 }, { 0x32, 0x0622 },
	{ 0x53, 0x773F },
};
static const rfbus_regval_t path_tx_digital[] = {
	{ 0x19, 0x0381 }, { 0x24, 0xA192 }, { 0x25, 0x2590 }, { 0x26, 0x0010 }, { 0x32, 0x0600 }, { 0x53, 0x7000 },
	{ 0x2B, 0xF08D }, { 0x18, 0x006E },
};
#define N(t)	(sizeof(t) / sizeof((t)[0]))

void wx4818n_path(wx4818n_t *c, bool tx, bool digital)
{
	if (digital) {
		if (tx) {
			rfbus_write_table(c->bus, path_tx_digital, N(path_tx_digital));
		} else {
			rfbus_write_table(c->bus, path_rx_digital, N(path_rx_digital));
		}
	} else if (tx) {
		rfbus_write_table(c->bus, path_tx, N(path_tx));
		eq(c, 0x20, eq_20_tx);
		eq(c, 0x1C, eq_1c_tx);
	} else {
		rfbus_write_table(c->bus, path_rx, N(path_rx));
		eq(c, 0x20, eq_20_rx);
		eq(c, 0x1C, eq_1c_rx);
	}
}

#define R19_BASE	0x0381u
#define R19_ANALOG	0x0020u
#define R19_DIGITAL	0x0004u
// 0x19 for FM voice transmit: bit 5 clear. With it set, as in receive, the voice is muffled and low: heard on air with
// the two values in one transmission, before and after a tone (#2279)
#define R19_TX_VOICE	(R19_BASE & ~(R19_ANALOG | R19_DIGITAL))
// 0x11 in FM transmit, the receive word too: with it and R19_TX_VOICE the voice is clear and at its right level on two
// radios, where 0 and 0x03A1 were muffled and too loud (#2279)
#define R11_TX_VOICE	0x041Au

void wx4818n_mode(wx4818n_t *c, bool digital)
{
	wr(c, 0x2A, (uint16_t)(0x1080u | (digital ? 0x0Cu : 0x01u)));
	wr(c, 0x19, digital ? (uint16_t)((R19_BASE & ~R19_ANALOG) | R19_DIGITAL) :
			      (uint16_t)((R19_BASE | R19_ANALOG) & ~R19_DIGITAL));
}

void wx4818n_squelch(wx4818n_t *c, uint16_t code)
{
	wr(c, WX4818N_REG_SQ, code);
}

#define SUB_CTCSS_LATCH	0x2000u
#define SUB_CTCSS_RX2	0x2485u		// second word receiving CTCSS
#define SUB_CTCSS_HI	0x4000u		// detect window, upper edge
#define SUB_CTCSS_LO	0x6000u		// ... lower edge
#define SUB_WINDOW	0x50u
#define SUB_DCS_LO	0x8000u		// DCS word bits 11:0
#define SUB_DCS_HI	0xA000u		// ... bits 22:12
#define SUB_DCS_RATE	0x0B03u		// the DCS bit rate, then latched
#define SUB_LEVEL	0xC000u		// TX level
#define SUB_LEVEL_MASK	0x03FFu		// bits above 9 are ignored
#define SUB_OCTAVE	0x0080u
#define SUB_IDLE	0x0A0Fu
#define SUB_MODE_NONE	0x3205u
#define SUB_MODE_DCS	0x3294u		// transmitting DCS, normal polarity
#define SUB_MODE_DCS_INV 0x3214u	// ... inverted, and receiving either
#define CTCSS_LOW_HZ_X10 2592u		// these two tones take fixed receive modes
#define CTCSS_100_HZ_X10 1000u

static void dcs_words(wx4818n_t *c, uint16_t code)
{
	uint32_t w = subaudio_dcs_word(code);
	wr(c, WX4818N_REG_SUB_DATA, (uint16_t)((w & 0xFFFu) | SUB_DCS_LO));
	wr(c, WX4818N_REG_SUB_DATA, (uint16_t)(((w >> 12) & 0x7FFu) | SUB_DCS_HI));
	wr(c, WX4818N_REG_SUB_DATA, SUB_DCS_RATE);
	wr(c, WX4818N_REG_SUB_DATA, SUB_DCS_RATE | SUB_CTCSS_LATCH);
}

void wx4818n_rx_tone(wx4818n_t *c, wx4818n_tone_t type, uint16_t value)
{
	if (type == WX4818N_TONE_CTCSS) {
		uint16_t w = wx4818n_ctcss_word(value);
		wr(c, WX4818N_REG_SUB_DATA, wx4818n_ctcss_detect(value));
		wr(c, WX4818N_REG_SUB_DATA, w);
		wr(c, WX4818N_REG_SUB_DATA, SUB_CTCSS_RX2);
		wr(c, WX4818N_REG_SUB_DATA, (uint16_t)((w + SUB_WINDOW) | SUB_CTCSS_HI));
		wr(c, WX4818N_REG_SUB_DATA, (uint16_t)((w - SUB_WINDOW) | SUB_CTCSS_LO));
		wr(c, WX4818N_REG_SUB_CTRL, 0x3850);
		wr(c, WX4818N_REG_SUB_MODE, value == CTCSS_LOW_HZ_X10 ? 0x2215u :
					      value == CTCSS_100_HZ_X10 ? 0x3215u : wx4818n_ctcss_mode(w));
	} else if (type == WX4818N_TONE_DCS || type == WX4818N_TONE_DCS_INV) {
		dcs_words(c, value);
		wr(c, WX4818N_REG_SUB_CTRL, 0x3950);
		wr(c, WX4818N_REG_SUB_MODE, SUB_MODE_DCS_INV);	// both polarities: the status says which
	}
}

void wx4818n_rx_on(wx4818n_t *c)
{
	wr(c, 0x58, 0xF1F0);
	wr(c, 0x5F, 0x0768);
	wr(c, 0x60, 0x0302);
	wr(c, WX4818N_REG_OUT, 0);
	wx4818n_run(c, WX4818N_RUN_RX);
}

void wx4818n_rx_on_direct(wx4818n_t *c, uint32_t hz)
{
	wr(c, 0x58, 0xF1F0);
	wr(c, 0x5F, hz < WX4818N_VCO_SPLIT_HZ ? 0x0468u : 0x0569u);
	wr(c, 0x60, 0x0309);
	wx4818n_run(c, WX4818N_RUN_RX);
}

void wx4818n_tx_tone(wx4818n_t *c, wx4818n_tone_t type, uint16_t value, uint16_t level)
{
	if (type == WX4818N_TONE_CTCSS) {
		uint16_t w = wx4818n_ctcss_word(value);
		wr(c, WX4818N_REG_SUB_DATA, w);
		wr(c, WX4818N_REG_SUB_DATA, (uint16_t)(w | SUB_CTCSS_LATCH));
		wr(c, WX4818N_REG_SUB_DATA, (uint16_t)(level | SUB_LEVEL));
		wr(c, WX4818N_REG_SUB_MODE, wx4818n_ctcss_mode(w));
		wr(c, WX4818N_REG_SUB_RESET, SUB_IDLE);
	} else if (type == WX4818N_TONE_DCS || type == WX4818N_TONE_DCS_INV) {
		dcs_words(c, value);
		wr(c, WX4818N_REG_SUB_DATA, (uint16_t)(level | SUB_LEVEL));
		wr(c, WX4818N_REG_SUB_MODE, type == WX4818N_TONE_DCS_INV ? SUB_MODE_DCS_INV : SUB_MODE_DCS);
		wr(c, WX4818N_REG_SUB_RESET, SUB_IDLE);
	} else {
		wr(c, WX4818N_REG_SUB_RESET, SUB_IDLE);
		wr(c, WX4818N_REG_SUB_MODE, SUB_MODE_NONE);
	}
}

// The VCO's weak points: 409.5 MHz and every 13 MHz to 487.5 MHz. A transmit frequency within RELOCK_HZ of one (not on
// it) gets the relock after the key-up
#define RELOCK_FIRST_HZ	409500000u
#define RELOCK_STEP_HZ	13000000u
#define RELOCK_POINTS	7u
#define RELOCK_HZ	150010u

static bool needs_relock(uint32_t hz)
{
	for (uint32_t i = 0; i < RELOCK_POINTS; i++) {
		uint32_t p = RELOCK_FIRST_HZ + i * RELOCK_STEP_HZ;
		if (p == hz) {
			return false;
		}
		uint32_t d = p > hz ? p - hz : hz - p;
		if (d < RELOCK_HZ) {
			return true;
		}
	}
	return false;
}

void wx4818n_out(wx4818n_t *c, bool tx)
{
	wr(c, WX4818N_REG_OUT, tx ? 1u : 0u);
}

void wx4818n_tx_on(wx4818n_t *c, uint32_t hz, bool digital)
{
	wx4818n_vco(c, hz);
	wr(c, WX4818N_REG_TX_MODE, digital ? 0xF08Du : 0x708Du);
	wx4818n_run(c, WX4818N_RUN_TX);
	if (needs_relock(hz)) {
		wr(c, 0x60, 0x000F);
		rfbus_delay_ms(c->bus, 2);
		wx4818n_restart(c, WX4818N_RUN_TX);
		rfbus_delay_ms(c->bus, 2);
		wr(c, 0x60, hz < WX4818N_VCO_SPLIT_HZ ? 0x0306u : 0x0309u);
	}
}

uint16_t wx4818n_sub_level(uint16_t level, bool wide)
{
	level &= SUB_LEVEL_MASK;
	if (wide && level != 0u) {
		level = (uint16_t)(level + SUB_OCTAVE > SUB_LEVEL_MASK ? SUB_LEVEL_MASK : level + SUB_OCTAVE);
	}
	return level;
}

void wx4818n_tx_words(const uint16_t cal[], uint32_t hz, bool dcs, bool wide, uint16_t *drive,
		      uint16_t *level)
{
	*drive = cal[hz > 300000000u ? WX4818N_CAL_DRIVE_UHF : hz < 200000000u ? WX4818N_CAL_DRIVE_VHF : WX4818N_CAL_DRIVE_220];
	*level = wx4818n_sub_level(cal[dcs ? WX4818N_CAL_DCS : WX4818N_CAL_CTCSS], wide);
}

void wx4818n_tx_drive(wx4818n_t *c, uint16_t drive, uint16_t level)
{
	wr(c, WX4818N_REG_DRIVE, drive == 0 ? 0u : (uint16_t)(drive | 0x1000u));
	wr(c, WX4818N_REG_SUB_DATA, (uint16_t)(level | SUB_LEVEL));
}

void wx4818n_mic(wx4818n_t *c, bool digital, uint16_t word)
{
	if (digital) {
		wr(c, WX4818N_REG_MIC, 0xA3E0);
		wr(c, 0x11, 0x0423);
	} else {
		// 0x18 takes its transmit word, not the receive path's 0x006E
		wr(c, WX4818N_REG_MIC, (uint16_t)(0xA380u | word));
		wr(c, 0x11, R11_TX_VOICE);
		wr(c, 0x18, 0x0068);
	}
}

void wx4818n_line_in(wx4818n_t *c, bool on, const wx4818n_line_t *l)
{
	if (on || l->mic_word != 0) {
		wr(c, WX4818N_REG_MIC, on ? WX4818N_R10_LINE : l->mic_word);
	}
	wr(c, 0x11, on ? WX4818N_R11_LINE : R11_TX_VOICE);
	wr(c, 0x18, on ? WX4818N_R18_LINE : 0x0068u);
	if (l->digital_bit) {
		wr(c, 0x19, on ? (uint16_t)(R19_BASE | R19_ANALOG | R19_DIGITAL) : R19_TX_VOICE);
	}
	if (l->r30_line != 0) {
		wr(c, 0x30, on ? l->r30_line : l->r30_mic);
	}
}

void wx4818n_compander(wx4818n_t *c, bool on, bool tx)
{
	wr(c, 0x1A, on ? 0x60C1u : 0x64C1u);
	wr(c, 0x1B, on && tx ? 0x125Cu : 0x1258u);
}

void wx4818n_beep(wx4818n_t *c, uint16_t hz, bool digital)
{
	if (hz != 0) {
		wr(c, WX4818N_REG_TONE_FREQ, wx4818n_tone_word(hz));
		wr(c, 0x3C, 0x00FC);
		wr(c, 0x3F, 0x3232);
		wr(c, 0x2A, 0x1085);
		wr(c, 0x16, 0xB000);
		wr(c, 0x18, 0x2868);
	} else {
		wx4818n_mode(c, digital);
		wr(c, 0x16, 0x0000);
		wr(c, 0x3F, 0x3232);
		wr(c, 0x18, digital ? R18_RX_DIGITAL : R18_RX);
	}
}

void wx4818n_tone_reset(wx4818n_t *c)
{
	wr(c, WX4818N_REG_SUB_RESET, 0x8A0F);
	wr(c, WX4818N_REG_SUB_RESET, SUB_IDLE);
}

void wx4818n_gpio(wx4818n_t *c, uint8_t idx, bool on)
{
	uint16_t bit = (uint16_t)(1u << (idx & 0xFu));
	if ((c->gpio_written & bit) != 0 && ((c->gpio & bit) != 0) == on) {
		return;
	}
	c->gpio_written |= bit;
	c->gpio = on ? (uint16_t)(c->gpio | bit) : (uint16_t)(c->gpio & ~bit);
	wr(c, WX4818N_REG_GPIO, wx4818n_gpio_word(idx, on));
}

void wx4818n_gpio_mask(wx4818n_t *c, uint16_t mask, uint16_t val)
{
	for (uint8_t i = 0; i < 16u; i++) {
		if (mask & (1u << i)) {
			wx4818n_gpio(c, i, (val & (1u << i)) != 0);
		}
	}
}

void wx4818n_status(wx4818n_t *c, wx4818n_status_t *st)
{
	st->flags = rfbus_read(c->bus, WX4818N_REG_STATUS);
	st->carrier = (st->flags & WX4818N_CARRIER) != 0;
	st->noise = (uint8_t)(rfbus_read(c->bus, WX4818N_REG_NOISE) >> 8);
	// The RSSI word reads 0 while the receiver restarts after a retune (-163 dBm): the last reading stands meanwhile
	uint16_t rssi = (uint16_t)(rfbus_read(c->bus, WX4818N_REG_RSSI) & WX4818N_RSSI_MASK);
	if (rssi != 0) {
		c->rssi_last = rssi;
	}
	st->rssi = c->rssi_last;
}

// Quarter-dB steps: the word at 0 dBm (measured: 0.5 dB from -115 to -50 dBm at 145.75 MHz)
#define RSSI_ZERO	652

int16_t wx4818n_rssi_dbm(uint16_t rssi)
{
	return (int16_t)(((int16_t)(rssi & WX4818N_RSSI_MASK) - RSSI_ZERO) / 4);
}

#define DMR_NOISE_CARRIER	60u	// the noise reading: idle about 110-120, a signal under 10

bool wx4818n_dmr_carrier(const wx4818n_status_t *st)
{
	return st->carrier || st->noise < DMR_NOISE_CARRIER;
}

// Silent FM carriers at 155.1 and 440 MHz into one radio's antenna jack, the median raw reading at each level from
// -150 dBm up. The first point is the reading with no signal; the reading starts to fall near -140 (VHF) and -136 dBm
// (UHF), and single readings with no signal dip to about 70 and 57
const wx4818n_noise_pt_t wx4818n_noise_vhf[] = {
	{83, -1450}, {78, -1400}, {72, -1380}, {68, -1360}, {66, -1340}, {53, -1320}, {46, -1300}, {33, -1280},
	{23, -1260}, {13, -1240}, {7, -1220}, {5, -1200}, {2, -1175}, {1, -1150}, {0, -1100},
};
const wx4818n_noise_pt_t wx4818n_noise_uhf[] = {
	{72, -1450}, {67, -1390}, {61, -1360}, {58, -1340}, {55, -1320}, {40, -1300}, {37, -1280}, {27, -1260},
	{20, -1240}, {17, -1220}, {12, -1200}, {9, -1175}, {6, -1150}, {3, -1100}, {2, -1050},
};
const size_t wx4818n_noise_vhf_n = sizeof wx4818n_noise_vhf / sizeof wx4818n_noise_vhf[0];
const size_t wx4818n_noise_uhf_n = sizeof wx4818n_noise_uhf / sizeof wx4818n_noise_uhf[0];

uint8_t wx4818n_noise_level(const wx4818n_noise_pt_t *c, size_t n, uint8_t raw)
{
	int32_t pos = c[n - 1].pos;		// at or under the last point: the strongest on the curve
	if (raw >= c[0].raw) {
		pos = c[0].pos;
	} else {
		for (size_t i = 1; i < n; i++) {
			if (raw >= c[i].raw) {
				int32_t span = c[i - 1].raw - c[i].raw;
				pos = c[i].pos + (int32_t)(c[i - 1].pos - c[i].pos) * (raw - c[i].raw) / span;
				break;
			}
		}
	}
	// Level 1's position reads 64 (RADIO_SQL_OPEN_L1), level 9's 40: 24 over the span, rounded toward more noise
	int32_t span10 = WX4818N_SQL_L9_POS - WX4818N_SQL_L1_POS;
	int32_t v = 64 + ((WX4818N_SQL_L1_POS - pos) * 24 + (pos < WX4818N_SQL_L1_POS ? span10 - 1 : 0)) / span10;
	return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

uint8_t wx4818n_noise_db(uint32_t rx_hz, uint8_t raw)
{
	return rx_hz < 300000000u ? wx4818n_noise_level(wx4818n_noise_vhf, wx4818n_noise_vhf_n, raw)
				  : wx4818n_noise_level(wx4818n_noise_uhf, wx4818n_noise_uhf_n, raw);
}

bool wx4818n_tone_heard(wx4818n_tone_t type, uint16_t flags)
{
	switch (type) {
	case WX4818N_TONE_CTCSS:
		return (flags & WX4818N_CTCSS_HEARD) != 0;
	case WX4818N_TONE_DCS:
		return (flags & WX4818N_DCS_HEARD) != 0;
	case WX4818N_TONE_DCS_INV:
		return (flags & WX4818N_DCS_INV_HEARD) != 0;
	default:
		return true;
	}
}

#define R30_AUDIO_OUT	0x0060u

void wx4818n_audio_out(wx4818n_t *c, bool on)
{
	uint16_t v = rfbus_read(c->bus, WX4818N_REG_ENABLE);
	uint16_t w = on ? (uint16_t)(v | R30_AUDIO_OUT) : (uint16_t)(v & ~R30_AUDIO_OUT);
	if (w != v) {
		wr(c, WX4818N_REG_ENABLE, w);
	}
}

void wx4818n_enables(wx4818n_t *c, uint16_t w)
{
	uint16_t v = rfbus_read(c->bus, WX4818N_REG_ENABLE);
	wr(c, WX4818N_REG_ENABLE, (uint16_t)((w & ~R30_AUDIO_OUT) | (v & R30_AUDIO_OUT)));
}

uint16_t wx4818n_reg(wx4818n_t *c, uint8_t reg, uint16_t val, bool write)
{
	if (write) {
		wr(c, reg, val);
	}
	return rfbus_read(c->bus, reg);
}

// ---- Jobs ----

_Static_assert((int)WX4818N_TONE_DCS_INV == (int)SUPERHET_TONE_DCS_INV && (int)WX4818N_TONE_CTCSS == (int)SUPERHET_TONE_CTCSS,
	       "wx4818n_tone_t follows superhet_tone_t");

void wx4818n_chan(wx4818n_t *c, const wx4818n_board_t *b, bool digital, bool wide)
{
	wr(c, 0x48, digital ? b->r48_digital : wide ? b->r48_wide : b->r48_narrow);
	wr(c, 0x49, 0x704F);
	wr(c, 0x43, 0x1A40);
}

// The band table, the path, the mode and the channel's words: receive and transmit alike
static void channel(wx4818n_t *c, const wx4818n_board_t *b, bool tx, bool digital, bool wide)
{
	rfbus_write_table(c->bus, b->band, b->n_band);
	wx4818n_path(c, tx, digital);
	wx4818n_mode(c, digital);
	wx4818n_chan(c, b, digital, wide);
}

void wx4818n_rx_run(wx4818n_t *c, const wx4818n_board_t *b, const superhet_rx_t *r)
{
	wx4818n_run(c, WX4818N_RUN_OFF);
	wx4818n_tune(c, r->if_hz);
	channel(c, b, false, r->digital, r->wide);
	wx4818n_squelch(c, r->gain);
	wx4818n_rx_tone(c, r->digital ? WX4818N_TONE_NONE : (wx4818n_tone_t)r->tone, r->tone_value);
	wx4818n_compander(c, false, false);
	wr(c, 0x29, r->digital && r->inverted ? WX4818N_POL_INVERTED : WX4818N_POL_NORMAL);
	wx4818n_rx_on(c);
}

void wx4818n_lo_run(wx4818n_t *c, uint32_t hz)
{
	wx4818n_run(c, WX4818N_RUN_OFF);
	wx4818n_tune_lo(c, hz);
	wx4818n_lo_on(c);
}

void wx4818n_tx_levels(const wx4818n_board_t *b, const superhet_tx_t *t, uint16_t *drive, uint16_t *level)
{
	*drive = t->drive;
	*level = wx4818n_sub_level(superhet_tx_level(t), t->wide);
	if (b->tx_cal != NULL && b->tx_cal[WX4818N_CAL_VALID] != 0) {
		wx4818n_tx_words(b->tx_cal, t->hz, superhet_tone_dcs(t->tone), t->wide, drive, level);
	}
}

void wx4818n_tx_run(wx4818n_t *c, const wx4818n_board_t *b, const superhet_tx_t *t)
{
	uint16_t drive, level;
	wx4818n_tx_levels(b, t, &drive, &level);
	wx4818n_tune(c, t->synth_hz);
	channel(c, b, true, t->digital, t->wide);
	wx4818n_out(c, true);
	wx4818n_mic(c, t->digital, b->mic_word);
	wx4818n_tx_tone(c, t->digital ? WX4818N_TONE_NONE : (wx4818n_tone_t)t->tone, t->tone_value, level);
	if (t->digital) {
		wx4818n_tx_drive(c, 0, 0);
	} else {
		wr(c, 0x19, R19_TX_VOICE);
		wx4818n_compander(c, false, true);
		wx4818n_tx_drive(c, drive, level);
	}
	wx4818n_tx_on(c, t->synth_hz, t->digital);
}
