// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// BK48xx register map engine (docs/spec/rf-bk48xx.md)
#include <stddef.h>
#include "bk48xx.h"
#include "rf/subaudio/subaudio.h"

#define RESET_MS	10u

typedef bk48xx_regval_t regval_t;

#define TBL_N(t)	(uint16_t)(sizeof(t) / sizeof((t)[0]))

const bk48xx_rx_band_t *bk48xx_rx_band(const bk48xx_setup_t *v, uint32_t freq_10hz)
{
	if (v->rx_band == NULL) {
		return NULL;
	}
	uint8_t i = v->rx_band_n;
	while (i > 1u && freq_10hz < v->rx_band[i - 1u].mhz * 100000u) {
		i--;
	}
	return &v->rx_band[i - 1u];
}

bool bk48xx_rx_gain_word(const bk48xx_setup_t *v, uint32_t freq_10hz, uint16_t *word)
{
	const bk48xx_rx_band_t *row = bk48xx_rx_band(v, freq_10hz);
	if (row == NULL) {
		return false;
	}
	*word = row->word;
	return true;
}

static int32_t div_floor(int32_t n, int32_t d)
{
	return n >= 0 ? n / d : -((-n + d - 1) / d);
}

uint8_t bk48xx_noise_map(bk48xx_sq_cal_t cal, uint8_t raw)
{
	// Four levels a segment: levels 1-5 over l1..l5, 5-9 over l5..l9
	bool loose = raw >= cal.l5;
	int32_t lo = loose ? cal.l5 : cal.l9, span = (loose ? cal.l1 : cal.l5) - lo;
	int32_t base = loose ? BK48XX_NOISE_L5 : BK48XX_NOISE_L9, step = BK48XX_NOISE_L1 - BK48XX_NOISE_L5;
	int32_t v = base + div_floor(step * ((int32_t)raw - lo), span);
	return v < 0 ? 0u : v > 255 ? 255u : (uint8_t)v;
}

uint8_t bk48xx_noise_dev(const bk48xx_t *dev, uint16_t r65, uint16_t r0c)
{
	const bk48xx_rx_band_t *row = bk48xx_rx_band(dev->setup, dev->freq_10hz);
	if (row == NULL || bk48xx_am_on(dev)) {
		return bk48xx_noise(r65);
	}
	bk48xx_sq_cal_t cal = (r0c & BK48XX_CSS_WEAK) != 0u ? row->weak : row->normal;
	if (cal.l1 <= cal.l5 || cal.l5 <= cal.l9) {
		return bk48xx_noise(r65);
	}
	return bk48xx_noise_map(cal, (uint8_t)(r65 & 0xFFu));
}

// FM and DMR receive's 0x13 for the tuned frequency, at each entry to RX (every receive tune ends there; DMR bursts
// don't, so a split channel's per-burst retune adds no frame). AM's gain loop owns it in AM
static void rx_gain_apply(bk48xx_t *dev)
{
	uint16_t w;
	if (!bk48xx_am_on(dev) && bk48xx_rx_gain_word(dev->setup, dev->freq_10hz, &w)) {
		bk48xx_write(dev, BK48XX_REG_GAIN, w);
	}
}

void bk48xx_attach_setup(bk48xx_t *dev, rfbus_t *bus, const bk48xx_setup_t *setup)
{
	dev->bus = bus;
	dev->setup = setup;
	dev->freq_10hz = 0;
	dev->bw_reg = 0;
	dev->state = 0;
	dev->tx_muted = false;
	dev->r24 = 0;
	dev->r24_held = false;
#if CONFIG_AIR
	dev->air = BK48XX_AIR_OFF;
#endif
#if CONFIG_AM_RX
	dev->am = false;
	dev->am_noise_off = 0;
	dev->r13 = 0;
	dev->r4a = 0;
	bk48xx_agc_reset(&dev->agc);
#endif
}

#define STATE_TX_TONE	0xC3FAu	// TX with the microphone ADC off (bit 2), AF DAC on (bit 9)

void bk48xx_write(bk48xx_t *dev, uint8_t reg, uint16_t val)
{
	// The state mute holds across key-ups and DMR bursts: every switch to TX, from a table or not, keys muted
	if (reg == BK48XX_REG_STATE && val == BK48XX_STATE_TX && dev->tx_muted && bk48xx_mute_method == BK48XX_MUTE_STATE) {
		val = STATE_TX_TONE;
	}
	rfbus_write(dev->bus, reg, val);
	if (reg == BK48XX_REG_STATE) {
		dev->state = val;
	} else if (reg == BK48XX_REG_BANDWIDTH) {
		dev->bw_reg = val;
	}
}

uint16_t bk48xx_read(bk48xx_t *dev, uint8_t reg)
{
	return rfbus_read(dev->bus, reg);
}

void bk48xx_status(bk48xx_t *dev, uint16_t *r67, uint16_t *r65, uint16_t *r0c)
{
	*r67 = bk48xx_read(dev, 0x67);
	*r65 = bk48xx_read(dev, 0x65);
	*r0c = bk48xx_read(dev, BK48XX_REG_CSS_STATUS);
}

void bk48xx_set_volume(bk48xx_t *dev, uint16_t word)
{
	bk48xx_write(dev, BK48XX_REG_VOLUME, word);
}

void bk48xx_set_rx_gain_mic(bk48xx_t *dev, uint16_t word)
{
	bk48xx_write(dev, 0x7D, word);
}

#define REG_GPIO_DIR		0x33
#define REG_GPIO_FN		0x34
#define GPIO5_DIR		0x0202u
#define GPIO5_FN_MASK		0x00F0u

void bk48xx_gpio5_function(bk48xx_t *dev, uint8_t fn)
{
	bk48xx_write(dev, REG_GPIO_DIR, (uint16_t)(bk48xx_read(dev, REG_GPIO_DIR) & ~GPIO5_DIR));
	bk48xx_write(dev, REG_GPIO_FN, (uint16_t)((bk48xx_read(dev, REG_GPIO_FN) & ~GPIO5_FN_MASK) | ((fn & 0xFu) << 4)));
}

// A frame is atomic (rfbus.h), so the radio task's frames and this one don't mix
bool bk48xx_chip_reg(bk48xx_t *dev, uint8_t chip, uint8_t page, uint8_t reg, uint32_t *val, bool write)
{
	if (chip != 0 || page != 0 || reg > 0x7Fu || (write && *val > 0xFFFFu) || dev->bus == NULL) {
		return false;
	}
	if (write) {
		rfbus_write(dev->bus, reg, (uint16_t)*val);
	}
	*val = rfbus_read(dev->bus, reg);
	return true;
}

static void write_table(bk48xx_t *dev, const regval_t *t, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		bk48xx_write(dev, t[i].reg, t[i].val);
	}
}

void bk48xx_init(bk48xx_t *dev)
{
	const bk48xx_setup_t *v = dev->setup;
	bk48xx_write(dev, v->init[0].reg, v->init[0].val);	// soft reset
	rfbus_delay_ms(dev->bus, RESET_MS);
	write_table(dev, v->init + 1, (size_t)v->init_n - 1);
	write_table(dev, v->post_init, v->post_init_n);
	dev->freq_10hz = v->park_10hz;
}

void bk48xx_set_mode(bk48xx_t *dev, bk48xx_mode_t mode)
{
	const bk48xx_setup_t *v = dev->setup;
#if CONFIG_AM_RX
	bk48xx_set_am(dev, false);	// 0x4A: the mode tables don't write it
#endif
	bk48xx_set_air(dev, BK48XX_AIR_OFF);	// nor all of the air words' registers
	if (mode == BK48XX_MODE_DMR) {
		if (v->dmr != NULL) {
			write_table(dev, v->dmr, v->dmr_n);
		}
		// An FM channel's receive tone would stay in 0x51, and its bit 15 also turns the chip's sub-audio
		// transmitter on: that tone on the 4FSK leaves every DMR burst undecodable (hardware-dm32.md 8.4)
		bk48xx_set_rx_tone(dev, BK48XX_TONE_NONE, 0);
	} else {
		write_table(dev, v->fm, v->fm_n);
	}
	rx_gain_apply(dev);
}

void bk48xx_write_freq(bk48xx_t *dev, uint32_t hz)
{
	uint32_t f = (hz + 5u) / 10u;
	bk48xx_write(dev, BK48XX_REG_FREQ_LO, (uint16_t)(f & 0xFFFFu));
	bk48xx_write(dev, BK48XX_REG_FREQ_HI, (uint16_t)(f >> 16));
	dev->freq_10hz = f;
}

void bk48xx_set_freq(bk48xx_t *dev, uint32_t hz)
{
	uint32_t f = (hz + 5u) / 10u;
	uint16_t r1a, r40;
	bk48xx_write(dev, BK48XX_REG_STATE, dev->setup->idle);
	if (dev->setup->band_words != NULL && dev->setup->band_words(f, &r1a, &r40)) {
		if (r1a != 0) {
			bk48xx_write(dev, BK48XX_REG_BAND_A, r1a);
		}
		bk48xx_write(dev, BK48XX_REG_BAND_B, r40);
	}
	bk48xx_write_freq(dev, hz);
}

bool bk48xx_pll_locked(bk48xx_t *dev, uint32_t timeout_ms)
{
	// The bit can read set once while the synthesizer settles: a lock is BK48XX_LOCK_READS reads in a row, 1 ms apart
	uint8_t run = 0;
	for (uint32_t ms = 0;; ms++) {
		uint16_t r0c = bk48xx_read(dev, BK48XX_REG_CSS_STATUS);
		if ((r0c & BK48XX_CSS_PLL_LOCK) != 0u && r0c != 0xFFFFu) {	// 0xFFFF: an idle bus, not a lock
			if (++run >= BK48XX_LOCK_READS) {
				return true;
			}
		} else {
			run = 0;
			if (ms >= timeout_ms) {
				return false;
			}
		}
		rfbus_delay_ms(dev->bus, 1);
	}
}

static bool detect_try(bk48xx_t *dev, rfbus_t *bus, const bk48xx_setup_t *v, uint32_t hz, uint32_t timeout_ms)
{
	bk48xx_attach_setup(dev, bus, v);
	bk48xx_init(dev);
	bk48xx_set_mode(dev, BK48XX_MODE_FM);
	bk48xx_set_freq(dev, hz);
	bk48xx_set_state(dev, BK48XX_STATE_RX);
	return bk48xx_pll_locked(dev, timeout_ms);
}

uint8_t bk48xx_detect(bk48xx_t *dev, rfbus_t *bus, const bk48xx_setup_t *const *v, uint8_t n, uint32_t hz,
		      uint32_t timeout_ms)
{
	for (uint8_t i = 0; i < n; i++) {
		if (!detect_try(dev, bus, v[i], hz, timeout_ms)) {
			continue;
		}
		// A later set-up can lock a section an earlier one is right for: an earlier one that was only slow gets a
		// longer wait before the later one is taken
		for (uint8_t j = 0; j < i; j++) {
			if (detect_try(dev, bus, v[j], hz, BK48XX_DETECT_RETRY * timeout_ms)) {
				return j;
			}
		}
		if (i > 0 && !detect_try(dev, bus, v[i], hz, timeout_ms)) {
			break;		// locked once, not again: neither is trusted
		}
		return i;
	}
	bk48xx_attach_setup(dev, bus, v[0]);
	bk48xx_init(dev);
	bk48xx_set_mode(dev, BK48XX_MODE_FM);
	return n;
}

uint8_t bk48xx_detect_id(bk48xx_t *dev, rfbus_t *bus, uint16_t id, const uint16_t *ids, const bk48xx_setup_t *const *v,
			 uint8_t n, uint32_t hz, uint32_t timeout_ms)
{
	if (id == 0x0000u || id == 0xFFFFu) {
		return bk48xx_detect(dev, bus, v, n, hz, timeout_ms);
	}
	for (uint8_t i = 0; i < n; i++) {
		if (ids[i] == id) {
			// As in bk48xx_detect: one that was only slow gets a longer wait
			if (detect_try(dev, bus, v[i], hz, timeout_ms) ||
			    detect_try(dev, bus, v[i], hz, BK48XX_DETECT_RETRY * timeout_ms)) {
				return i;
			}
			break;
		}
	}
	bk48xx_attach_setup(dev, bus, v[0]);
	bk48xx_init(dev);
	bk48xx_set_mode(dev, BK48XX_MODE_FM);
	return n;
}

void bk48xx_set_bandwidth(bk48xx_t *dev, uint16_t bw_reg)
{
	bk48xx_write(dev, BK48XX_REG_BANDWIDTH, bw_reg);
}

void bk48xx_set_air(bk48xx_t *dev, bk48xx_air_t air)
{
#if CONFIG_AIR
	const bk48xx_setup_t *v = dev->setup;
	bool on = air != BK48XX_AIR_OFF, was = dev->air != BK48XX_AIR_OFF;
	dev->air = (uint8_t)air;
	if (on == was) {
		return;
	}
	if (v->dc_air != 0u) {
		bk48xx_write(dev, BK48XX_REG_DC_FILTER, on ? v->dc_air : v->dc_dmr);
	}
	for (uint8_t i = 0; i < v->air_n; i++) {
		if (on) {
			dev->air_saved[i] = bk48xx_read(dev, v->air[i].reg);
		}
		bk48xx_write(dev, v->air[i].reg, on ? v->air[i].val : dev->air_saved[i]);
	}
#else
	(void)dev;
	(void)air;
#endif
}

uint16_t bk48xx_dmr_bw(const bk48xx_t *dev)
{
	const bk48xx_setup_t *v = dev->setup;
	uint16_t bw = 0;
#if CONFIG_AIR
	bw = dev->air == BK48XX_AIR_C4FM ? v->bw_c4fm : dev->air == BK48XX_AIR_OTHER ? v->bw_air : 0u;
#endif
	return bw != 0u ? bw : v->bw_dmr;
}

void bk48xx_set_state(bk48xx_t *dev, uint16_t state)
{
	const bk48xx_setup_t *v = dev->setup;
	if (state != BK48XX_STATE_IDLE && dev->state != v->idle) {
		bk48xx_write(dev, BK48XX_REG_STATE, v->idle);	// never RX <-> TX directly
	}
	if (state == BK48XX_STATE_RX) {
		if (dev->r24_held) {
			bk48xx_write(dev, BK48XX_REG_DEC_IN, dev->r24);	// the tone detector's input, cleared for FM transmit
			dev->r24_held = false;
		}
		rx_gain_apply(dev);
		write_table(dev, v->rx, v->rx_n);
	} else if (state == BK48XX_STATE_TX) {
		write_table(dev, v->tx, v->tx_n);
	} else {
		bk48xx_write(dev, BK48XX_REG_STATE, v->idle);
	}
}

void bk48xx_fm_tx_prepare(bk48xx_t *dev)
{
	write_table(dev, dev->setup->fm_tx_prepare, dev->setup->fm_tx_prepare_n);
	if (!dev->r24_held) {	// a second key-up before any receive would save the 0 written here
		dev->r24 = bk48xx_read(dev, BK48XX_REG_DEC_IN);
		dev->r24_held = true;
	}
	bk48xx_write(dev, BK48XX_REG_DEC_IN, 0x0000);
}

void bk48xx_fm_tx_cal(bk48xx_t *dev, uint8_t cal)
{
	bk48xx_write(dev, BK48XX_REG_BAND_B, (uint16_t)(dev->setup->r40_tx + cal));
}

#define TX_AUDIO_ON	0x3B18u
#define TX_AUDIO_MUTED	0xBB18u

volatile uint8_t bk48xx_mute_method = BK48XX_MUTE_TX_AUDIO;

void bk48xx_tx_audio(bk48xx_t *dev, bool on)
{
	dev->tx_muted = !on;
	if (bk48xx_mute_method != BK48XX_MUTE_STATE) {
		bk48xx_write(dev, BK48XX_REG_TX_AUDIO, on ? TX_AUDIO_ON : TX_AUDIO_MUTED);
		return;
	}
	bk48xx_write(dev, BK48XX_REG_TX_AUDIO, TX_AUDIO_ON);
	if (dev->state == BK48XX_STATE_TX || dev->state == STATE_TX_TONE) {
		bk48xx_write(dev, BK48XX_REG_STATE, BK48XX_STATE_TX);	// the write hook mutes it
	}
}

void bk48xx_set_tx_ctcss(bk48xx_t *dev, uint16_t hz_x10)
{
	if (hz_x10 == 0) {
		bk48xx_write(dev, BK48XX_REG_SUBAUDIO, 0x0000);
		return;
	}
	bk48xx_write(dev, BK48XX_REG_CTCSS_FREQ, subaudio_ctcss_word(hz_x10, true));
	bk48xx_write(dev, BK48XX_REG_SUBAUDIO, 0x9045);	// TX CTCSS on, gain 0x45
}

// 0x51: b15 sub-audio on, b13 DCS inverted, b12 CTCSS (0 = DCS); b6:0 gain
#define SUBAU_ON	0x8000u
#define SUBAU_DCS_INV	0x2000u
#define SUBAU_CTCSS	0x1000u
#define SUBAU_GAIN	0x45u
#define CTCSS_WORD_ALT	0x2000u		// 0x07 bit 13: the second tone word (the tail tone)
#define DCS_RATE_WORD	0x0AD7u		// 134.4 Hz, the DCS bit rate
#define DCS_HIGH_HALF	0x8000u

void bk48xx_dcs_code(bk48xx_t *dev, uint16_t code)
{
	uint32_t word = subaudio_dcs_word(code);
	bk48xx_write(dev, BK48XX_REG_DCS_CODE, (uint16_t)(word & 0xFFFu));
	bk48xx_write(dev, BK48XX_REG_DCS_CODE, (uint16_t)(DCS_HIGH_HALF | ((word >> 12) & 0xFFFu)));
}

void bk48xx_set_rx_tone(bk48xx_t *dev, bk48xx_tone_t type, uint16_t value)
{
	switch (type) {
	case BK48XX_TONE_CTCSS:
		bk48xx_write(dev, BK48XX_REG_CTCSS_FREQ, subaudio_ctcss_word(value, true));
		bk48xx_write(dev, BK48XX_REG_CTCSS_FREQ, CTCSS_WORD_ALT | 0x01CEu);
		bk48xx_write(dev, BK48XX_REG_CSS_THRESH, 0x028F);
		bk48xx_write(dev, BK48XX_REG_SUBAUDIO, SUBAU_ON | SUBAU_CTCSS | SUBAU_GAIN);
		break;
	case BK48XX_TONE_DCS:
	case BK48XX_TONE_DCS_INV:
		bk48xx_write(dev, BK48XX_REG_CTCSS_FREQ, DCS_RATE_WORD);	// the rate first
		bk48xx_dcs_code(dev, value);
		bk48xx_write(dev, BK48XX_REG_SUBAUDIO,
			(uint16_t)(SUBAU_ON | (type == BK48XX_TONE_DCS_INV ? SUBAU_DCS_INV : 0u) | SUBAU_GAIN));
		break;
	default:
		bk48xx_write(dev, BK48XX_REG_CTCSS_FREQ, 0x0470);
		bk48xx_write(dev, BK48XX_REG_CTCSS_FREQ, CTCSS_WORD_ALT | 0x01CEu);
		bk48xx_write(dev, BK48XX_REG_SUBAUDIO, 0x0000);
		break;
	}
}

bool bk48xx_sql_carrier(uint16_t r65, uint16_t r6a, uint16_t r67, bool wide)
{
	if ((r6a & 0xFFu) > (wide ? 120u : 140u)) {
		return false;
	}
	// 82.5 - 0.38 x raw in hundredths, one division: rounding 0.38 x raw first would let a noise 1 over the limit pass
	int32_t raw = (int32_t)(r67 & 0x1FFu);
	int32_t limit = (8250 - 38 * raw) / 100;
	if (limit > 45) {
		limit = 45;
	}
	int32_t floor = wide ? 39 : 41;
	if (limit < floor) {
		limit = floor;
	}
	return (int32_t)(r65 & 0xFFu) <= limit;
}

bool bk48xx_tone_found(uint16_t r0c, bk48xx_tone_t type)
{
	switch (type) {
	case BK48XX_TONE_CTCSS: return (r0c & (1u << 10)) != 0;
	case BK48XX_TONE_DCS: return (r0c & (1u << 14)) != 0;
	case BK48XX_TONE_DCS_INV: return (r0c & (1u << 15)) != 0;
	default: return true;
	}
}

bool bk48xx_rx_tone_ok(bk48xx_t *dev, bk48xx_tone_t type)
{
	return type == BK48XX_TONE_NONE || bk48xx_tone_found(bk48xx_read(dev, BK48XX_REG_CSS_STATUS), type);
}

static bool last_in(const regval_t *t, uint16_t n, uint8_t reg, uint16_t *val)
{
	for (uint16_t i = n; i > 0; i--) {
		if (t[i - 1].reg == reg) {
			*val = t[i - 1].val;
			return true;
		}
	}
	return false;
}

// Unmuting selects FM on the output while retaining the other fields from FM entry.
static uint16_t fm_af_on(const bk48xx_t *dev)
{
	uint16_t word = BK48XX_AF_FM;
	last_in(dev->setup->fm, dev->setup->fm_n, BK48XX_REG_AF, &word);
	return (uint16_t)((word & ~BK48XX_AF_TYPE) | (BK48XX_AF_FM & BK48XX_AF_TYPE));
}

#if CONFIG_AM_RX
// What FM receive has in reg: the FM table's last write, else post-init's, else init's
static bool fm_value(const bk48xx_setup_t *v, uint8_t reg, uint16_t *val)
{
	return last_in(v->fm, v->fm_n, reg, val) || last_in(v->post_init, v->post_init_n, reg, val) ||
		last_in(v->init, v->init_n, reg, val);
}

void bk48xx_set_am(bk48xx_t *dev, bool am)
{
	if (am) {
		if (!dev->am) {
			// FM's 0x13 and 0x4A differ by board: the last value the set-up's tables write, or the chip's own
			if (!fm_value(dev->setup, BK48XX_REG_GAIN, &dev->r13)) {
				dev->r13 = bk48xx_read(dev, BK48XX_REG_GAIN);
			}
			if (!fm_value(dev->setup, BK48XX_REG_AM_4A, &dev->r4a)) {
				dev->r4a = bk48xx_read(dev, BK48XX_REG_AM_4A);
			}
			// The squelch's level 1 at the chip's own noise threshold, as this board sets it
			uint16_t r4f;
			if (!fm_value(dev->setup, BK48XX_REG_SQ_NOISE, &r4f)) {
				r4f = bk48xx_read(dev, BK48XX_REG_SQ_NOISE);
			}
			dev->am_noise_off = bk48xx_am_noise_offset(r4f);
		}
		static const regval_t am_default[] = {
			{ BK48XX_REG_AF, BK48XX_AF_AM }, { BK48XX_REG_GAIN, BK48XX_GAIN_AM_FULL }, { BK48XX_REG_AM_4A, BK48XX_AM_4A },
		};
		const bk48xx_setup_t *v = dev->setup;
		if (v->am != NULL) {
			write_table(dev, v->am, v->am_n);
		} else {
			write_table(dev, am_default, TBL_N(am_default));
		}
		// AM keeps the AFC on, as before the FM table turned it off (not measured in AM with it off, issue #701)
		uint16_t afc;
		if (last_in(v->fm, v->fm_n, BK48XX_REG_AFC, &afc) && (afc & BK48XX_AFC_OFF) != 0) {
			bk48xx_write(dev, BK48XX_REG_AFC, (uint16_t)(afc & ~BK48XX_AFC_OFF));
		}
		bk48xx_agc_reset(&dev->agc);	// the tables leave 0x13 at full gain, the top of the loop's table
	} else if (dev->am) {
		uint16_t afc;
		if (last_in(dev->setup->fm, dev->setup->fm_n, BK48XX_REG_AFC, &afc) && (afc & BK48XX_AFC_OFF) != 0) {
			bk48xx_write(dev, BK48XX_REG_AFC, afc);
		}
		uint16_t w = dev->r13;
		(void)bk48xx_rx_gain_word(dev->setup, dev->freq_10hz, &w);
		bk48xx_write(dev, BK48XX_REG_GAIN, w);
		bk48xx_write(dev, BK48XX_REG_AF, fm_af_on(dev));
		bk48xx_write(dev, BK48XX_REG_AM_4A, dev->r4a);
	}
	dev->am = am;
}

bool bk48xx_am_status(bk48xx_t *dev, uint16_t r65, uint16_t r67, int16_t *rssi_dbm, uint8_t *noise)
{
	if (!dev->am) {
		return false;
	}
	// The reading and the gain it was taken at, before the loop's step changes the gain
	*rssi_dbm = (int16_t)(*rssi_dbm + bk48xx_agc_atten_db(&dev->agc));
	*noise = bk48xx_am_noise(r65, dev->am_noise_off);
	if (bk48xx_agc_step(&dev->agc, r67)) {
		bk48xx_write(dev, BK48XX_REG_GAIN, bk48xx_agc_word(&dev->agc));
	}
	return true;
}

// The gain loop's 0x13 words, lowest gain first, with the gain each gives against the last (full gain, 0x3FF)
static const struct {
	uint16_t word;
	int8_t db;
} agc_table[] = {
	{ 0x000, -93 }, { 0x008, -91 }, { 0x010, -88 }, { 0x001, -87 }, { 0x009, -85 }, { 0x011, -82 }, { 0x002, -81 },
	{ 0x00A, -79 }, { 0x012, -76 }, { 0x003, -75 }, { 0x00B, -73 }, { 0x013, -70 }, { 0x004, -69 }, { 0x00C, -67 },
	{ 0x00D, -64 }, { 0x01C, -61 }, { 0x01D, -58 }, { 0x01E, -55 }, { 0x01F, -52 }, { 0x03E, -50 }, { 0x03F, -47 },
	{ 0x05E, -45 }, { 0x05F, -42 }, { 0x07E, -40 }, { 0x07F, -37 }, { 0x09F, -34 }, { 0x0BF, -32 }, { 0x0DF, -30 },
	{ 0x0FF, -28 }, { 0x1DF, -26 }, { 0x1FF, -24 }, { 0x2BF, -23 }, { 0x2DF, -21 }, { 0x2FF, -19 }, { 0x35E, -17 },
	{ 0x35F, -14 }, { 0x37E, -12 }, { 0x37F, -9 }, { 0x38F, -6 }, { 0x3BF, -4 }, { 0x3DF, -2 }, { 0x3FF, 0 },
};
#define AGC_TOP		(uint8_t)(sizeof(agc_table) / sizeof(agc_table[0]) - 1u)
#define AGC_NO_PREV	0xFFFFu
#define AGC_STEP_FROM	1	// dB over the target that takes the gain down one entry
#define AGC_CUT_FROM	10	// dB over the target that takes the gain down at once
#define AGC_CUT_SPARE	8	// dB of that excess left in (the one-entry steps take the rest)
#define AGC_RAISE_BELOW	(-6)	// dB under the target that raises the gain

void bk48xx_agc_reset(bk48xx_agc_t *a)
{
	a->idx = AGC_TOP;
	a->hold = 0;
	a->prev = AGC_NO_PREV;
}

bool bk48xx_agc_step(bk48xx_agc_t *a, uint16_t r67)
{
	uint16_t raw = r67 & 0x1FFu;
	uint16_t avg = a->prev == AGC_NO_PREV ? raw : (uint16_t)((raw + a->prev) / 2u);
	a->prev = raw;
	int32_t db = ((int32_t)avg - (int32_t)BK48XX_AGC_TARGET) / 2;	// the reading is in 0.5 dB steps
	uint8_t idx = a->idx;
	if (a->hold > 0) {
		a->hold--;
	}
	if (db >= AGC_CUT_FROM) {
		int32_t want = agc_table[idx].db - (db - AGC_CUT_SPARE);
		while (idx > 0 && agc_table[idx].db > want) {
			idx--;
		}
	} else if (db >= AGC_STEP_FROM) {
		if (idx > 0) {
			idx--;
		}
	} else if (db < AGC_RAISE_BELOW && a->hold == 0 && idx < AGC_TOP) {
		idx++;	// a raise doesn't restart the hold: after it, one entry per reading while the signal stays low
	}
	bool changed = idx != a->idx;
	if (idx < a->idx || db >= AGC_RAISE_BELOW) {
		a->hold = BK48XX_AGC_HOLD;
	}
	a->idx = idx;
	return changed;
}

uint16_t bk48xx_agc_word(const bk48xx_agc_t *a)
{
	return agc_table[a->idx].word;
}

uint8_t bk48xx_agc_atten_db(const bk48xx_agc_t *a)
{
	return (uint8_t)-agc_table[a->idx].db;
}
#endif	// CONFIG_AM_RX

void bk48xx_af_mute(bk48xx_t *dev, bool mute)
{
	uint16_t on = bk48xx_am_on(dev) ? BK48XX_AF_AM : fm_af_on(dev);
	bk48xx_write(dev, BK48XX_REG_AF, mute ? (uint16_t)(on & ~BK48XX_AF_TYPE) : on);
}

void bk48xx_rx_sleep(bk48xx_t *dev, bool sleep, bk48xx_mode_t mode)
{
	const bk48xx_setup_t *v = dev->setup;
	if (sleep) {
		bk48xx_write(dev, BK48XX_REG_STATE, dev->setup->idle);
		if (v->sleep_wake != 0u) {
			bk48xx_write(dev, BK48XX_REG_POWER, mode == BK48XX_MODE_DMR ? v->sleep_dmr : v->sleep_fm);
		} else {
			bk48xx_write(dev, BK48XX_REG_POWER, mode == BK48XX_MODE_DMR ? 0x1D00 : 0x1D11);
		}
	} else if (v->sleep_wake != 0u) {
		bk48xx_write(dev, BK48XX_REG_POWER, v->sleep_wake);
	} else {
		bk48xx_write(dev, BK48XX_REG_POWER, 0x1F1F);
		bk48xx_write(dev, BK48XX_REG_POWER, 0x1F0F);
	}
}

void bk48xx_dmr_burst(bk48xx_t *dev, bool tx, uint16_t rx_bw)
{
	const bk48xx_setup_t *v = dev->setup;
	if (tx ? v->burst_tx != NULL : v->burst_rx != NULL) {
		write_table(dev, tx ? v->burst_tx : v->burst_rx, tx ? v->burst_tx_n : v->burst_rx_n);
		return;
	}
	if (tx) {
		bk48xx_write(dev, BK48XX_REG_STATE, dev->setup->idle);
		write_table(dev, dev->setup->tx, dev->setup->tx_n);
	} else {
		// Straight from transmit: through idle the receiver starts to settle later (hardware-dm32.md 8.5)
		bk48xx_write(dev, BK48XX_REG_BANDWIDTH, rx_bw);
		write_table(dev, dev->setup->rx, dev->setup->rx_n);
	}
}

void bk48xx_dmr_burst_at(bk48xx_t *dev, bool tx, uint16_t rx_bw, uint32_t hz)
{
	if (hz != 0 && (hz + 5u) / 10u != dev->freq_10hz) {
		bk48xx_set_freq(dev, hz);	// leaves the chip idle, as the burst switch below expects
	}
	bk48xx_dmr_burst(dev, tx, rx_bw);
}
