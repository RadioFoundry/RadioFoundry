// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The RT10's RF chip, FD6818 or BK4829 (rfchip_rt10.h, docs/spec/hardware-rt10.md 7)
#include <stddef.h>
#include "rfchip_rt10.h"
#include "rf/bk48xx/bk48xx.h"
#include "rf/fd6818/fd6818.h"
#include "rf/bk48xx/bk48xx_id.h"
#include "rf/bk4829/bk4829_setup.h"
#include "rt10_bk4829.h"
#if RFOUNDRY_RF_BK4819
#include "rf/bk4819/bk4819_setup.h"
#endif

#define FD_VOLUME	6u	// fd6818_volume_word step (word 0xF6BD): the radio's volume is the analog knob after the chip

// --- FD6818: the RT10's register set on fd6818.h ---

// The RT10's power-on set (hardware-rt10.md 7). Page 1 is addressed from 0x80 on this bus
static const rfbus_regval_t rt10_page0[] = {
	{ 0x17, 0x06E4 }, { 0x19, 0x930F }, { 0x1A, 0x1F80 }, { 0x1F, 0x8258 }, { 0x22, 0x3C14 }, { 0x20, 0x5204 },
	{ 0x23, 0x9C0F }, { 0x2A, 0x2202 }, { 0x35, 0xF008 }, { 0x37, 0x0601 }, { 0x3A, 0x8000 }, { 0x40, 0x3AD0 },
	{ 0x43, 0x4048 }, { 0x44, 0x42CC }, { 0x45, 0x6762 }, { 0x49, 0x282C }, { 0x4A, 0x5446 }, { 0x4B, 0x223C },
	{ 0x4F, 0x2D2B }, { 0x53, 0x77DD }, { 0x58, 0xE217 }, { 0x73, 0x4642 }, { 0x74, 0x110F }, { 0x77, 0x80EF },
	{ 0x78, 0x504C }, { 0x7D, 0x4000 }, { 0x7E, 0x3425 },
};
static const rfbus_regval_t rt10_page1[] = {
	{ 0x10, 0x98A2 }, { 0x16, 0x81E0 }, { 0x17, 0x02BE }, { 0x18, 0x8FD8 }, { 0x19, 0x4840 }, { 0x1B, 0x2000 },
	{ 0x1C, 0x076F }, { 0x1D, 0xB9FD }, { 0x1E, 0x6392 }, { 0x1F, 0xC1D1 }, { 0x20, 0x220A }, { 0x21, 0xE7C0 },
	{ 0x22, 0x0D16 }, { 0x23, 0xD1E7 }, { 0x24, 0x0A0D }, { 0x27, 0x18DA }, { 0x28, 0xB9B3 }, { 0x29, 0x2113 },
	{ 0x2A, 0x84E2 }, { 0x2B, 0x3B6B }, { 0x36, 0x8106 },
};
static const rfbus_regval_t rt10_agc[] = {
	{ 0x10, 0x0038 }, { 0x11, 0x025A }, { 0x12, 0x037B }, { 0x13, 0x03DE }, { 0x7B, 0xB89E }, { 0x7C, 0xE6D0 },
	{ 0x7D, 0x8000 },
};
static const rfbus_regval_t rt10_after[] = {
	{ 0x3E, 0x7410 }, { 0x25, 0x0000 }, { 0x27, 0x0000 }, { 0x26, 0x0000 }, { 0x53, 0x765D },
};
// The receive set-up, written by the analog mode: the RT10's AFC, DC, filter and page-1 words (the
// microphone gain among them) in place of the driver's. It undoes the digital set; 0x48 goes back to its power-on word,
// the one FM was measured with (hardware-rt10.md 7)
static const rfbus_regval_t rt10_analog[] = {
	{ 0x73, 0x4642 }, { 0x04, 0x0300 }, { 0x7E, 0x3425 }, { 0x44, 0x42CC }, { 0x4B, 0x223C }, { 0x48, 0x6C4C },
	{ 0x35, 0xF008 }, { 0x77, 0x80EF }, { 0x7D, 0x8000 },
	{ 0x23, 0x9C0F }, { FD6818_REG_PAGE, 1 }, { 0x17, 0x02BE }, { 0x18, 0x8FD8 }, { 0x19, 0x4840 },
	{ 0x1C, 0x076F }, { 0x1D, 0xB9FD }, { 0x27, 0x18DA }, { FD6818_REG_PAGE, 0 },
};

// The digital set (hardware-rt10.md 7.1), the DMR entry, then the digital bandwidth word and the
// band select's 0x40, which every tune writes. 0x4B = 0xE442 is what puts the demodulated 4FSK
// on the AF output: without it the modem's AF ADC sees a few millivolts and never syncs. Receive audio 0x4140 goes to
// the modem; at a burst's TX 0x6740. 0x77 is the DMR word (0x80EF in FM, the analog set). 0x7D bit 15 off: the automatic
// digital gain follows the envelope of a P25 Phase 2 signal and distorts it
static const rfbus_regval_t rt10_digital[] = {
	{ 0x04, 0x0300 }, { 0x48, 0x6C5C }, { 0x4B, 0xE442 }, { 0x73, 0x569A }, { 0x7E, 0x349E }, { 0x23, 0x8F87 },
	{ 0x43, 0x7E08 }, { 0x40, 0x3AD0 }, { 0x77, 0xC0FF }, { 0x7D, 0x4000 },
};

#define N(t)	(uint8_t)(sizeof(t) / sizeof(t[0]))
static const fd6818_cfg_t rt10_fd = {
	.page0 = rt10_page0, .page0_n = N(rt10_page0), .page1 = rt10_page1, .page1_n = N(rt10_page1),
	.agc = rt10_agc, .agc_n = N(rt10_agc), .after = rt10_after, .after_n = N(rt10_after),
	.park_hz = 915000000u,
	.tx_state = 0xC1FE, .tx_tone_state = 0xC1FA,
	.page1_or = 0x80,
	.analog = rt10_analog, .analog_n = N(rt10_analog),
	.bw_word = { 0x4048, 0x3028 },
	.tx_dev = 0x3AD0,	// the band select's word, kept in TX with or without sub-audio
	.pa_both = true,
	.digital = rt10_digital, .digital_n = N(rt10_digital),
	.af_dmr = 0x4140, .af_dmr_tx = 0x6740,
};

// --- BK4829: the bk48xx.h engine with the board's set-up (bk4829_rt10.c) and its calibrated words ---

static rt10_rf_chip_t chip;
static rfbus_t *bus;
static bool dmr;		// the digital set is in effect
// One RF chip is populated per board: FD6818 and BK48xx state never live together
static union {
	fd6818_t fd;
	struct {
		bk48xx_t dev;
		subtone_t tx_sub;	// its code, sent again when PTT cancels the tail
		uint16_t tone_hz;	// a tone or DTMF pair running (BK4829), 0 = none
		rt10_bk_cal_t cal;	// the transmission's calibrated words
		bool tx_dcs;		// the transmission sends DCS, the only sub-audio with a tail
		bool tx_ctcss;		// the transmission sends CTCSS
		bool fm_tx;		// an FM transmission is on: a tone's end puts its 0x40 back
	} bk;
} rf;

static bool bk_own(void)
{
#if RFOUNDRY_RF_BK4829
	return chip == RT10_RF_BK48XX && rf.bk.dev.setup == &rt10_bk4829_setup;
#else
	return false;
#endif
}

// 0x36: the PA gain in both of its fields, PA control on
static void bk_pa_gain(uint8_t g)
{
	if (bk_own()) {
		bk48xx_write(&rf.bk.dev, 0x36, (uint16_t)(0x80u | (g & 7u) | (uint16_t)(g & 7u) << 3));
	}
}

// FM transmit: 0x40 from the calibration, then the sub-audio level in 0x51's low 7 bits
static void bk_tx_cal_apply(void)
{
	if (!bk_own()) {
		return;
	}
	if (rf.bk.cal.dev != RT10_BK_CAL_NONE) {
		bk48xx_fm_tx_cal(&rf.bk.dev, rf.bk.cal.dev);
	}
	uint8_t level = rf.bk.tx_dcs ? rf.bk.cal.dcs : rf.bk.tx_ctcss ? rf.bk.cal.ctcss : RT10_BK_CAL_NONE;
	if (level != RT10_BK_CAL_NONE) {
		bk48xx_write(&rf.bk.dev, 0x51, (uint16_t)((bk48xx_read(&rf.bk.dev, 0x51) & 0xFF80u) | (level & 0x7Fu)));
	}
}

// FM receive: 0x48's level, 0x7D's FM word and the noise gate from the calibration
static void bk_fm_rx(uint32_t hz, bool wide)
{
	if (!bk_own()) {
		return;
	}
	rt10_bk_cal_t c;
	rt10_cal_bk4829(hz, wide, &c);
	bk48xx_write(&rf.bk.dev, 0x48, (uint16_t)(RT10_BK_AF_RX | c.af));
	bk48xx_write(&rf.bk.dev, 0x7D, RT10_BK_MIC_RX);
	bk48xx_write(&rf.bk.dev, 0x28, (uint16_t)(0x0B00u | c.noise));
}

static fd6818_tone_t fd_tone(const subtone_t *t)
{
	switch (t != NULL ? t->type : TONE_NONE) {
	case TONE_CTCSS: return FD6818_TONE_CTCSS;
	case TONE_DCS: return FD6818_TONE_DCS;
	case TONE_DCS_INV: return FD6818_TONE_DCS_INV;
	default: return FD6818_TONE_NONE;
	}
}

static bk48xx_tone_t bk_tone(const subtone_t *t)
{
	switch (t != NULL ? t->type : TONE_NONE) {
	case TONE_CTCSS: return BK48XX_TONE_CTCSS;
	case TONE_DCS: return BK48XX_TONE_DCS;
	case TONE_DCS_INV: return BK48XX_TONE_DCS_INV;
	default: return BK48XX_TONE_NONE;
	}
}

static uint16_t tone_value(const subtone_t *t)
{
	return t != NULL ? t->value : 0u;
}

// The FD6818 family's 0x7813 part is in the fd6818 entry of BOARD_RF_CHIPS but has no RT10 set-up: not driven
bool rt10_rf_drives(uint16_t id)
{
	return id == FD6818_ID || (RFOUNDRY_RF_BK4829 && id == BK4829_ID) || (RFOUNDRY_RF_BK4819 && id == BK48XX_ID_BK4819);
}

rt10_rf_chip_t rt10_rf_attach(rfbus_t *b, uint16_t id)
{
	bus = b;
	dmr = false;
	chip = RT10_RF_NONE;
	if (!rt10_rf_drives(id)) {
		return chip;	// no RT10 set-up for it: the radio stays undriven
	}
	if (id == FD6818_ID) {
		fd6818_attach(&rf.fd, b, FD6818_MAIN);
		fd6818_set_cfg(&rf.fd, &rt10_fd);
		chip = RT10_RF_FD6818;
#if RFOUNDRY_RF_BK4829
	} else if (id == BK4829_ID) {
		bk48xx_attach_setup(&rf.bk.dev, b, &rt10_bk4829_setup);
		chip = RT10_RF_BK48XX;
#endif
#if RFOUNDRY_RF_BK4819
	} else if (id == BK48XX_ID_BK4819) {
		bk48xx_attach_setup(&rf.bk.dev, b, &bk4819_setup_direct);	// the engine's transmit steps as on the BK4829; untested
		chip = RT10_RF_BK48XX;
#endif
	}
	if (chip == RT10_RF_BK48XX) {
		rf.bk.tone_hz = 0;
		rf.bk.tx_dcs = false;
		rf.bk.tx_ctcss = false;
		rf.bk.fm_tx = false;
	}
	return chip;
}

rt10_rf_chip_t rt10_rf_chip(void)
{
	return chip;
}

const char *rt10_rf_name(uint16_t id)
{
	const char *n = bk48xx_id_name(id);
	return n != NULL ? n : "unknown";
}

void rt10_rf_init(void)
{
	if (chip == RT10_RF_FD6818) {
		fd6818_init_main(&rf.fd);
		fd6818_set_af_gain(&rf.fd, FD_VOLUME);
		fd6818_analog_mode(&rf.fd);
	} else if (chip == RT10_RF_BK48XX) {
#if RFOUNDRY_RF_BK4829
		if (bk_own()) {
			rt10_bk4829_init(&rf.bk.dev);
		} else
#endif
		{
			bk48xx_init(&rf.bk.dev);
		}
		bk48xx_set_mode(&rf.bk.dev, BK48XX_MODE_FM);	// its table starts idle and leaves it so
	}
}

void rt10_rf_mode(bool digital)
{
	dmr = digital;
	if (chip == RT10_RF_FD6818) {
		if (digital) {
			fd6818_dmr_mode(&rf.fd);
		} else {
			fd6818_analog_mode(&rf.fd);
		}
	} else if (chip == RT10_RF_BK48XX) {
		bk48xx_set_mode(&rf.bk.dev, digital ? BK48XX_MODE_DMR : BK48XX_MODE_FM);
		bk48xx_set_state(&rf.bk.dev, BK48XX_STATE_IDLE);	// as the FD6818's modes end
	}
}

void rt10_rf_air(bk48xx_air_t air, bool receiving)
{
	if (chip == RT10_RF_BK48XX && dmr) {
		bk48xx_set_air(&rf.bk.dev, air);
		// Between armed bursts the state reads RX too, so the caller says whether the radio is receiving
		if (receiving && rf.bk.dev.state == BK48XX_STATE_RX && rf.bk.dev.bw_reg != bk48xx_dmr_bw(&rf.bk.dev)) {
			bk48xx_set_bandwidth(&rf.bk.dev, bk48xx_dmr_bw(&rf.bk.dev));
		}
	}
}

void rt10_rf_idle(void)
{
	if (chip == RT10_RF_FD6818) {
		fd6818_set_state(&rf.fd, FD6818_STATE_IDLE);
	} else if (chip == RT10_RF_BK48XX) {
		bk48xx_set_state(&rf.bk.dev, BK48XX_STATE_IDLE);
	}
}

void rt10_rf_rx(uint32_t hz, bool wide, const subtone_t *tone, bool af)
{
	if (chip == RT10_RF_FD6818) {
		fd6818_set_state(&rf.fd, FD6818_STATE_IDLE);
		fd6818_tune(&rf.fd, hz);
		if (!dmr) {	// DMR: the bandwidth is the digital set's, no sub-audio
			fd6818_set_bandwidth(&rf.fd, wide);
			fd6818_set_rx_tone(&rf.fd, fd_tone(tone), tone_value(tone));
		}
		fd6818_set_af(&rf.fd, af ? FD6818_AF_RX : FD6818_AF_MUTE);
		fd6818_set_state(&rf.fd, FD6818_STATE_RX);
	} else if (chip == RT10_RF_BK48XX) {
		bk48xx_set_freq(&rf.bk.dev, hz);	// idle first
		if (dmr) {	// the DMR table's AF word and no sub-audio
			bk48xx_set_bandwidth(&rf.bk.dev, bk48xx_dmr_bw(&rf.bk.dev));
		} else {
			bk48xx_set_bandwidth(&rf.bk.dev, wide ? rf.bk.dev.setup->chip->bw_fm_25k : rf.bk.dev.setup->chip->bw_fm_12k5);
			bk48xx_set_rx_tone(&rf.bk.dev, bk_tone(tone), tone_value(tone));
			bk48xx_af_mute(&rf.bk.dev, !af);
			bk_fm_rx(hz, wide);
		}
		bk48xx_set_state(&rf.bk.dev, BK48XX_STATE_RX);
	}
}

void rt10_rf_set_af(bool on)
{
	if (chip == RT10_RF_FD6818) {
		fd6818_set_af(&rf.fd, on ? FD6818_AF_RX : FD6818_AF_MUTE);
	} else if (chip == RT10_RF_BK48XX && !dmr) {	// DMR: the table's word, always on for the modem
		bk48xx_af_mute(&rf.bk.dev, !on);
	}
}

void rt10_rf_tx_prepare(const subtone_t *tone, uint32_t hz, uint8_t pa_gain)
{
	if (chip == RT10_RF_FD6818) {
		fd6818_tx_prepare(&rf.fd, fd_tone(tone), tone_value(tone), hz, pa_gain);
		fd6818_set_af(&rf.fd, FD6818_AF_MUTE);
	} else if (chip == RT10_RF_BK48XX) {
		(void)hz;
		if (bk_own()) {
			bk_pa_gain(pa_gain);
		} else {
			bk48xx_fm_tx_prepare(&rf.bk.dev);	// 0x36 stays: DAC B sets the power
		}
		rf.bk.tx_dcs = bk4829_setup_tx_tone(&rf.bk.dev, bk_tone(tone), tone_value(tone));
		rf.bk.tx_sub = tone != NULL ? *tone : (subtone_t){ TONE_NONE, 0 };
		rf.bk.tx_ctcss = tone != NULL && tone->type == TONE_CTCSS;
		bk48xx_af_mute(&rf.bk.dev, true);
	}
}

void rt10_rf_tx_tune(uint32_t hz, bool wide)
{
	if (chip == RT10_RF_FD6818) {
		fd6818_tx_tune(&rf.fd, hz);
		fd6818_mic_off(&rf.fd, true);
	} else if (chip == RT10_RF_BK48XX) {
		bk48xx_set_freq(&rf.bk.dev, hz);
		bk48xx_set_bandwidth(&rf.bk.dev, wide ? rf.bk.dev.setup->chip->bw_fm_25k : rf.bk.dev.setup->chip->bw_fm_12k5);
		bk48xx_set_state(&rf.bk.dev, BK48XX_STATE_TX);
		bk48xx_tx_audio(&rf.bk.dev, false);
		if (bk_own()) {
			rt10_cal_bk4829(hz, wide, &rf.bk.cal);
			bk_tx_cal_apply();
			rf.bk.fm_tx = true;
		}
	}
}

static void bk_tone_stop(void)
{
	if (rf.bk.tone_hz != 0) {
		bk48xx_tx_audio(&rf.bk.dev, false);	// before the tone's end turns the microphone input on again
		bk4829_setup_tone_end(&rf.bk.dev);
		rf.bk.tone_hz = 0;
		if (rf.bk.fm_tx) {
			bk_tx_cal_apply();	// the tone's end wrote the receive 0x40
		}
	}
}

void rt10_rf_tx_end(void)
{
	if (chip == RT10_RF_FD6818) {
		fd6818_tx_end(&rf.fd);
	} else if (chip == RT10_RF_BK48XX) {
		bk_tone_stop();
		bk48xx_tx_audio(&rf.bk.dev, false);
		bk48xx_set_tx_ctcss(&rf.bk.dev, 0);	// sub-audio and tail off
		bk48xx_af_mute(&rf.bk.dev, true);
		bk48xx_set_state(&rf.bk.dev, BK48XX_STATE_RX);
		rf.bk.tx_dcs = false;
		rf.bk.tx_ctcss = false;
		rf.bk.fm_tx = false;
	}
}

void rt10_rf_tone(uint16_t hz, uint8_t gain)
{
	if (chip == RT10_RF_FD6818) {
		fd6818_tone_start(&rf.fd, hz, gain);
	} else if (chip == RT10_RF_BK48XX) {
		if (hz == 0) {
			bk_tone_stop();
		} else {
			bk4829_setup_tone(&rf.bk.dev, hz, 0);
			bk48xx_tx_audio(&rf.bk.dev, true);	// the tone state has the microphone off
			rf.bk.tone_hz = hz;
		}
	}
}

void rt10_rf_dtmf(uint16_t low_hz, uint16_t high_hz)
{
	if (chip == RT10_RF_FD6818) {
		fd6818_dtmf_start(&rf.fd, low_hz, high_hz);
	} else if (chip == RT10_RF_BK48XX) {
		if (low_hz == 0) {
			bk_tone_stop();
		} else {
			bk4829_setup_tones(&rf.bk.dev, low_hz, high_hz);
			bk48xx_tx_audio(&rf.bk.dev, true);
			rf.bk.tone_hz = low_hz;
		}
	}
}

bool rt10_rf_tx_tail(bool on)
{
	if (chip == RT10_RF_FD6818) {
		return fd6818_tx_tail(&rf.fd, on);
	}
	if (chip != RT10_RF_BK48XX || !rf.bk.tx_dcs) {
		return false;	// the BK4829's tail follows DCS only
	}
	bk4829_setup_tx_tail(&rf.bk.dev, on);
	if (!on) {	// PTT again: the transmission goes on with its DCS
		(void)bk4829_setup_tx_tone(&rf.bk.dev, bk_tone(&rf.bk.tx_sub), tone_value(&rf.bk.tx_sub));
		bk_tx_cal_apply();
	}
	return true;
}

void rt10_rf_tone_key(bool down)
{
	if (chip == RT10_RF_FD6818) {
		fd6818_tone_key(&rf.fd, down);
	} else if (chip == RT10_RF_BK48XX && rf.bk.tone_hz != 0) {
		bk4829_setup_tone_key(&rf.bk.dev, rf.bk.tone_hz, 0, down);
	}
}

void rt10_rf_dmr_tx_prepare(uint8_t pa_gain)
{
	if (chip == RT10_RF_FD6818) {
		fd6818_dmr_tx_prepare(&rf.fd, pa_gain);
	} else if (chip == RT10_RF_BK48XX) {
		// The 4FSK goes on the reference (hardware-rt10.md 7.1): the chip's microphone path stays muted
		bk48xx_tx_audio(&rf.bk.dev, false);
		if (rf.bk.dev.bw_reg != rf.bk.dev.setup->chip->bw_dmr) {	// a P25 session's receive filter; the next tune puts it back
			bk48xx_set_bandwidth(&rf.bk.dev, rf.bk.dev.setup->chip->bw_dmr);
		}
		bk_pa_gain(pa_gain);
	}
}

void rt10_rf_burst(uint32_t hz, bool tx)
{
	if (chip == RT10_RF_FD6818) {
		fd6818_burst_tune(&rf.fd, hz, tx);
	} else if (chip == RT10_RF_BK48XX) {
		bk48xx_dmr_burst_at(&rf.bk.dev, tx, bk48xx_dmr_bw(&rf.bk.dev), hz);
	}
}

bool rt10_rf_tone_gate(const subtone_t *tone, bool sq, bool css, bool analog, bool may_clear)
{
	if (chip == RT10_RF_FD6818) {
		return fd6818_rx_tone_gate(&rf.fd, sq, css, may_clear);
	}
	if (chip != RT10_RF_BK48XX || !analog) {
		return true;
	}
	return bk48xx_rx_tone_ok(&rf.bk.dev, bk_tone(tone));
}

bool rt10_rf_unlocked(void)
{
	if (chip == RT10_RF_FD6818) {
		return rf.fd.state == FD6818_STATE_RX && (rfbus_read(bus, FD6818_REG_STATUS) & FD6818_STATUS_LOCK) == 0u;
	}
	return chip == RT10_RF_BK48XX && rf.bk.dev.state == BK48XX_STATE_RX &&
	       (bk48xx_read(&rf.bk.dev, BK48XX_REG_CSS_STATUS) & BK48XX_CSS_PLL_LOCK) == 0u;
}

bool rt10_rf_chip_reg(uint8_t c, uint8_t page, uint8_t reg, uint32_t *val, bool write)
{
	if (chip == RT10_RF_FD6818) {
		return fd6818_chip_reg(&rf.fd, c, page, reg, val, write);
	}
	return chip == RT10_RF_BK48XX && bk48xx_chip_reg(&rf.bk.dev, c, page, reg, val, write);
}

uint16_t rt10_rf_dmr_dac_c(void)
{
	return chip == RT10_RF_BK48XX ? RT10_DMR_DAC_C_BK4829 : RT10_DMR_DAC_C_FD6818;
}

bool rt10_rf_iq_invert(void)
{
	return chip == RT10_RF_BK48XX ? BK4829_SETUP_HRC7000_RX_INVERT : true;	// FD6818: set, measured on the RT10
}
