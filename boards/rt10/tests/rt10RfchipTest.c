// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The RT10's RF chip layer (boards/rt10/rfchip_rt10.c) on a fake bus: the chip chosen by its ID, an unknown ID driving
// nothing, the FD6818 path sending exactly what the direct fd6818 calls send, and the BK4829 path's start-up, FM
// receive and transmit, tones, DMR bursts and debug link access (docs/spec/hardware-rt10.md 7). One session of every
// call runs on each chip ID
#include <stdio.h>
#include <string.h>
#include "../rfchip_rt10.c"	// the RT10's FD6818 set (rt10_fd), for the direct calls to compare with
#include "rf/subaudio/subaudio.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// --- Fake bus: registers in memory, every frame logged ---

typedef struct {
	char kind;	// W write, R read, D delay
	uint8_t reg;
	uint16_t val;
} ev_t;

#define LOG_MAX	2048
static ev_t evlog[LOG_MAX];
static unsigned n_ev;
static uint16_t regs[256];

static void put(char kind, uint8_t reg, uint16_t val)
{
	if (n_ev < LOG_MAX) {
		evlog[n_ev++] = (ev_t){ kind, reg, val };
	}
}

static void fake_write(rfbus_t *b, uint8_t reg, uint16_t val)
{
	(void)b;
	put('W', reg, val);
	regs[reg] = val;
}

static uint16_t fake_read(rfbus_t *b, uint8_t reg)
{
	(void)b;
	put('R', reg, regs[reg]);
	return regs[reg];
}

static void fake_delay(uint32_t ms)
{
	put('D', 0, (uint16_t)ms);
}

static rfbus_t fbus = { fake_write, fake_read, fake_delay, 0 };

static void reset(uint16_t id)
{
	memset(regs, 0, sizeof regs);
	regs[0x00] = id;
	n_ev = 0;
}

// The last write to reg at or after event from, -1 when none
static int last_write(unsigned from, uint8_t reg)
{
	int v = -1;
	for (unsigned i = from; i < n_ev; i++) {
		if (evlog[i].kind == 'W' && evlog[i].reg == reg) {
			v = evlog[i].val;
		}
	}
	return v;
}

static unsigned first_write(unsigned from, uint8_t reg)
{
	unsigned i = from;
	while (i < n_ev && !(evlog[i].kind == 'W' && evlog[i].reg == reg)) {
		i++;
	}
	return i;
}

static bool any_read(unsigned from, uint8_t reg)
{
	for (unsigned i = from; i < n_ev; i++) {
		if (evlog[i].kind == 'R' && evlog[i].reg == reg) {
			return true;
		}
	}
	return false;
}

// --- One session of calls, through the layer ---

static const subtone_t ctcss = { TONE_CTCSS, 1000 };
static const subtone_t dcs = { TONE_DCS, 023 };

static void session(void)
{
	uint32_t val = 0;
	rt10_rf_init();
	rt10_rf_rx(915000000u, false, &ctcss, false);
	rt10_rf_set_af(true);
	(void)rt10_rf_tone_gate(&ctcss, true, true, true, true);
	rt10_rf_tx_prepare(&dcs, 927500000u, 5);
	rt10_rf_tx_tune(927500000u, false);
	rt10_rf_tone(1750, 48);
	rt10_rf_tone_key(false);
	rt10_rf_tone_key(true);
	rt10_rf_tone(0, 48);
	rt10_rf_dtmf(697, 1209);
	rt10_rf_dtmf(0, 0);
	(void)rt10_rf_tx_tail(true);
	(void)rt10_rf_tx_tail(false);
	rt10_rf_tx_end();
	rt10_rf_rx(927500000u, true, NULL, true);
	rt10_rf_idle();
	rt10_rf_mode(true);
	rt10_rf_rx(920000000u, false, NULL, true);
	rt10_rf_dmr_tx_prepare(4);
	for (int k = 0; k < 2; k++) {
		rt10_rf_burst(920100000u, true);
		rt10_rf_burst(920000000u, false);
	}
	(void)rt10_rf_tone_gate(NULL, false, false, false, false);
	rt10_rf_mode(false);
	(void)rt10_rf_chip_reg(0, 1, 0x17, &val, false);
	(void)rt10_rf_chip_reg(0, 0, 0x30, &val, false);
}

// The same session as radio_rt10.c made it before the layer: the direct fd6818 calls
static void session_direct(fd6818_t *d)
{
	fd6818_init_main(d);
	fd6818_set_af_gain(d, FD_VOLUME);
	fd6818_analog_mode(d);
	fd6818_set_state(d, FD6818_STATE_IDLE);
	fd6818_tune(d, 915000000u);
	fd6818_set_bandwidth(d, false);
	fd6818_set_rx_tone(d, FD6818_TONE_CTCSS, 1000);
	fd6818_set_af(d, FD6818_AF_MUTE);
	fd6818_set_state(d, FD6818_STATE_RX);
	fd6818_set_af(d, FD6818_AF_RX);
	(void)fd6818_rx_tone_gate(d, true, true, true);
	fd6818_tx_prepare(d, FD6818_TONE_DCS, 023, 927500000u, 5);
	fd6818_set_af(d, FD6818_AF_MUTE);
	fd6818_tx_tune(d, 927500000u);
	fd6818_mic_off(d, true);	// the voice is the modem's
	fd6818_tone_start(d, 1750, 48);
	fd6818_tone_key(d, false);
	fd6818_tone_key(d, true);
	fd6818_tone_start(d, 0, 48);
	fd6818_dtmf_start(d, 697, 1209);
	fd6818_dtmf_start(d, 0, 0);
	(void)fd6818_tx_tail(d, true);
	(void)fd6818_tx_tail(d, false);
	fd6818_tx_end(d);
	fd6818_set_state(d, FD6818_STATE_IDLE);
	fd6818_tune(d, 927500000u);
	fd6818_set_bandwidth(d, true);
	fd6818_set_rx_tone(d, FD6818_TONE_NONE, 0);
	fd6818_set_af(d, FD6818_AF_RX);
	fd6818_set_state(d, FD6818_STATE_RX);
	fd6818_set_state(d, FD6818_STATE_IDLE);
	fd6818_dmr_mode(d);
	fd6818_set_state(d, FD6818_STATE_IDLE);	// the receive tune's
	fd6818_tune(d, 920000000u);
	fd6818_set_af(d, FD6818_AF_RX);
	fd6818_set_state(d, FD6818_STATE_RX);
	fd6818_dmr_tx_prepare(d, 4);
	for (int k = 0; k < 2; k++) {
		fd6818_burst_tune(d, 920100000u, true);
		fd6818_burst_tune(d, 920000000u, false);
	}
	(void)fd6818_rx_tone_gate(d, false, false, false);
	fd6818_analog_mode(d);
	rfbus_write(&fbus, FD6818_REG_PAGE, 1);
	(void)rfbus_read(&fbus, 0x97);
	rfbus_write(&fbus, FD6818_REG_PAGE, 0);
	(void)rfbus_read(&fbus, 0x30);
}

static ev_t ref[LOG_MAX];

static void test_fd6818_same(void)
{
	reset(FD6818_ID);
	fd6818_t d;
	fd6818_attach(&d, &fbus, FD6818_MAIN);
	fd6818_set_cfg(&d, &rt10_fd);
	session_direct(&d);
	unsigned n_ref = n_ev;
	memcpy(ref, evlog, sizeof ref);
	CHECK(n_ref > 100 && n_ref < LOG_MAX);

	reset(FD6818_ID);
	CHECK(rt10_rf_attach(&fbus, FD6818_ID) == RT10_RF_FD6818);
	CHECK(rt10_rf_chip() == RT10_RF_FD6818 && rt10_rf_iq_invert());
	CHECK(rt10_rf_dmr_dac_c() == 1850u);
	session();
	CHECK(n_ev == n_ref);
	CHECK(memcmp(evlog, ref, n_ref * sizeof(ev_t)) == 0);
	CHECK(strcmp(rt10_rf_name(FD6818_ID), "FD6818") == 0);
}

static void test_unknown_id(void)
{
	// The FD6818 family's 0x7813 part is listed for the board but not driven: the start-up read resets and reads again
	reset(0x7813);
	CHECK(!rt10_rf_drives(0x7813) && rt10_rf_drives(FD6818_ID) && rt10_rf_drives(BK4829_ID));
	CHECK(rt10_rf_attach(&fbus, 0x7813) == RT10_RF_NONE);
	n_ev = 0;
	(void)bk48xx_id_start(&fbus, rt10_rf_drives);
	bool reset_seen = false;
	for (unsigned i = 0; i < n_ev; i++) {
		reset_seen |= evlog[i].kind == 'W' && evlog[i].reg == 0x00 && evlog[i].val == 0x8000;
	}
	CHECK(reset_seen);
	reset(0x1234);
	CHECK(rt10_rf_attach(&fbus, 0x1234) == RT10_RF_NONE);
	uint32_t val = 0;
	session();
	CHECK(n_ev == 0);
	CHECK(!rt10_rf_chip_reg(0, 0, 0x30, &val, false));
	CHECK(strcmp(rt10_rf_name(0x1234), "unknown") == 0 && strcmp(rt10_rf_name(0x4819), "BK4819") == 0);
	CHECK(rt10_rf_tone_gate(&ctcss, false, false, true, true));
}

// The calibration a BK4829 unit carries at 902-928 MHz (25 kHz / 12.5 kHz where two)
void rt10_cal_bk4829(uint32_t hz, bool wide, rt10_bk_cal_t *c)
{
	(void)hz;
	*c = (rt10_bk_cal_t){ .dev = 0x1E, .ctcss = 0x32, .dcs = 0x19, .af = 0x0B, .noise = 0x40 };
}

static void test_bk4829(void)
{
	const bk48xx_setup_t *v = &rt10_bk4829_setup;
	reset(BK4829_ID);
	regs[0x4D] = 0xA015;
	regs[0x4E] = 0x1F10;
	CHECK(rt10_rf_attach(&fbus, BK4829_ID) == RT10_RF_BK48XX);
	CHECK(!rt10_rf_iq_invert());
	CHECK(rt10_rf_dmr_dac_c() == 1620u);	// at the FD6818's 1850 the modem gets no DMR (hardware-rt10.md 7.5)
	CHECK(strcmp(rt10_rf_name(BK4829_ID), "BK4829") == 0);

	// Start-up: the set-up's power-on table (the reset, its wait, the rest), the glitch thresholds' low bytes, then
	// its FM table; ends idle with the AFC off and no 0x1A word
	rt10_rf_init();
	CHECK(evlog[0].kind == 'W' && evlog[0].reg == 0x00 && evlog[0].val == 0x8000 && evlog[1].kind == 'D');
	for (unsigned i = 1; i < v->chip->init_n; i++) {
		CHECK(evlog[i + 1].kind == 'W' && evlog[i + 1].reg == v->chip->init[i].reg && evlog[i + 1].val == v->chip->init[i].val);
	}
	CHECK(regs[0x4D] == 0xA0FF && regs[0x4E] == 0x1FFF);
	CHECK(regs[0x73] == 0x4691 && regs[0x1D] == 0xE555 && regs[0x7D] == RT10_BK_MIC_RX && last_write(0, 0x1A) == -1);
	CHECK(regs[0x30] == 0x0000 && regs[0x47] == 0x4142 && regs[0x2B] == 0x0000);

	// FM receive at 915.0 MHz, 12.5 kHz, CTCSS 100.0 Hz, squelch closed: the calibrated AF level and noise gate,
	// 0x37's receive word
	unsigned at = n_ev;
	rt10_rf_rx(915000000u, false, &ctcss, false);
	CHECK(regs[0x38] == (uint16_t)91500000u && regs[0x39] == (uint16_t)(91500000u >> 16));
	CHECK(last_write(at, 0x1A) == -1 && regs[0x40] == 0x34F0);
	CHECK(regs[0x43] == 0x4008 && regs[0x51] == 0x9045);
	CHECK((regs[0x47] & BK48XX_AF_TYPE) == 0);		// muted
	CHECK(regs[0x48] == 0xB18B && regs[0x28] == 0x0B40 && regs[0x7D] == RT10_BK_MIC_RX);
	CHECK(regs[0x37] == 0x9F1F && regs[0x30] == BK48XX_STATE_RX);
	rt10_rf_set_af(true);
	CHECK(regs[0x47] == 0x4142);
	at = n_ev;
	CHECK(!rt10_rf_tone_gate(&ctcss, false, false, true, true) && any_read(at, 0x0C));
	regs[0x0C] = 1u << 10;
	CHECK(rt10_rf_tone_gate(&ctcss, false, false, true, true));

	// FM transmit with DCS 023 at 927.5 MHz: the PA gain in 0x36, 0x24 left alone, then at the switch to TX the
	// calibrated deviation and DCS level. The chip's microphone input is off for the whole transmission
	at = n_ev;
	rt10_rf_tx_prepare(&dcs, 927500000u, 5);
	CHECK(regs[0x36] == 0x80 + 5 + (5 << 3) && last_write(at, 0x24) == -1);
	CHECK((regs[0x51] & 0x8000) != 0 && (regs[0x51] & 0x1000) == 0);
	rt10_rf_tx_tune(927500000u, true);
	CHECK(regs[0x38] == (uint16_t)92750000u && regs[0x43] == v->chip->bw_fm_25k);
	CHECK(regs[0x30] == BK48XX_STATE_TX && regs[0x37] == 0x9D1F && regs[0x50] == 0xBB18);
	CHECK(regs[0x40] == 0x151E && regs[0x7D] == RT10_BK_MIC_RX && (regs[0x51] & 0x7F) == 0x19);
	// A 1750 Hz tone, keyed up and down, then stopped: the calibrated 0x40 back
	rt10_rf_tone(1750, 48);
	CHECK((regs[0x70] & 0x8000) != 0 && regs[0x30] == 0xC3FA && regs[0x50] == 0x3B18);
	rt10_rf_tone_key(false);
	CHECK(regs[0x70] == 0);
	rt10_rf_tone_key(true);
	CHECK((regs[0x70] & 0x8000) != 0);
	at = n_ev;
	rt10_rf_tone(0, 48);
	CHECK(regs[0x70] == 0 && regs[0x40] == 0x151E && regs[0x30] == BK48XX_STATE_TX);
	CHECK(regs[0x50] == 0xBB18 && first_write(at, 0x50) < first_write(at, 0x30));	// off before the state has it on
	rt10_rf_dtmf(697, 1209);
	CHECK((regs[0x70] & 0x8080) == 0x8080 && regs[0x50] == 0x3B18);
	rt10_rf_dtmf(0, 0);
	CHECK(regs[0x70] == 0 && regs[0x40] == 0x151E && regs[0x50] == 0xBB18);
	// The DCS tail: the 134.4 Hz tone, then off
	CHECK(rt10_rf_tx_tail(true) && regs[0x07] == subaudio_ctcss_word(1344, true));
	// PTT again during it: the DCS code goes on at its calibrated level
	regs[0x07] = 0;
	CHECK(rt10_rf_tx_tail(false) && (regs[0x51] & 0x9000) == 0x8000 && (regs[0x51] & 0x7F) == 0x19 && regs[0x07] != 0 &&
	      regs[0x50] == 0xBB18);
	rt10_rf_tx_end();
	CHECK(regs[0x50] == 0xBB18 && regs[0x51] == 0 && regs[0x30] == BK48XX_STATE_RX && regs[0x37] == 0x9F1F);
	CHECK(regs[0x7D] == RT10_BK_MIC_RX);
	CHECK(!rt10_rf_tx_tail(true));		// no transmission

	// CTCSS on transmit: the calibrated CTCSS level, no tail
	rt10_rf_tx_prepare(&ctcss, 927500000u, 5);
	rt10_rf_tx_tune(927500000u, false);
	CHECK(regs[0x51] == 0x9032 && regs[0x50] == 0xBB18 && !rt10_rf_tx_tail(true));
	rt10_rf_tx_end();

	// DMR: the set-up's DMR words (AF filters off, AGC automatic), its bandwidth, the microphone path muted and the
	// PA gain set for the bursts, which go through idle and retune on a split channel
	rt10_rf_mode(true);
	CHECK(regs[0x47] == 0x6943 && regs[0x48] == 0xB384 && regs[0x7E] == 0x3006 && regs[0x2B] == 0x0707);
	CHECK(regs[0x7D] == 0xE960 && regs[0x19] == 0x9041 && regs[0x30] == 0x0000);
	at = n_ev;
	rt10_rf_set_af(false);
	CHECK(n_ev == at);			// DMR's AF stays the table's
	rt10_rf_rx(920000000u, false, NULL, true);
	CHECK(regs[0x43] == v->chip->bw_dmr && regs[0x47] == 0x6943 && regs[0x30] == BK48XX_STATE_RX);
	// A P25 Phase 1 session: its bandwidth at once and on every tune, the DMR one for the others and after it
	rt10_rf_air(BK48XX_AIR_C4FM, true);
	CHECK(regs[0x43] == v->chip->bw_c4fm);
	rt10_rf_rx(920100000u, false, NULL, true);
	CHECK(regs[0x43] == v->chip->bw_c4fm);
	rt10_rf_air(BK48XX_AIR_OTHER, true);
	CHECK(regs[0x43] == v->chip->bw_dmr);
	rt10_rf_air(BK48XX_AIR_C4FM, true);
	rt10_rf_air(BK48XX_AIR_OFF, true);
	CHECK(regs[0x43] == v->chip->bw_dmr);
	// Transmit in a P25 session keeps the DMR bandwidth; receiving again on it puts the session's back
	rt10_rf_air(BK48XX_AIR_C4FM, true);
	CHECK(regs[0x43] == v->chip->bw_c4fm);
	rt10_rf_dmr_tx_prepare(4);
	CHECK(regs[0x43] == v->chip->bw_dmr);
	rt10_rf_air(BK48XX_AIR_C4FM, true);
	CHECK(regs[0x43] == v->chip->bw_c4fm);
	rt10_rf_air(BK48XX_AIR_OFF, true);
	rt10_rf_rx(920000000u, false, NULL, true);
	rt10_rf_dmr_tx_prepare(4);
	CHECK(regs[0x50] == 0xBB18 && regs[0x36] == 0x80 + 4 + (4 << 3));
	at = n_ev;
	rt10_rf_burst(920000000u, true);
	CHECK(n_ev - at == v->chip->burst_tx_n && regs[0x37] == 0x9D1F && regs[0x30] == BK48XX_STATE_TX);
	at = n_ev;
	rt10_rf_burst(920000000u, false);
	CHECK(n_ev - at == v->chip->burst_rx_n && regs[0x37] == 0x9F1F && regs[0x30] == BK48XX_STATE_RX);
	// Between armed bursts the state reads RX: a session opening or closing then leaves the bandwidth alone
	uint16_t bw = regs[0x43];
	rt10_rf_air(BK48XX_AIR_C4FM, false);
	CHECK(regs[0x43] == bw);
	rt10_rf_air(BK48XX_AIR_OFF, false);
	CHECK(regs[0x43] == bw);
	rt10_rf_burst(920100000u, true);
	CHECK(regs[0x38] == (uint16_t)92010000u && regs[0x30] == BK48XX_STATE_TX);
	rt10_rf_burst(920000000u, false);
	CHECK(regs[0x38] == (uint16_t)92000000u && regs[0x30] == BK48XX_STATE_RX && regs[0x50] == 0xBB18);
	at = n_ev;
	CHECK(rt10_rf_tone_gate(&ctcss, false, false, false, false) && n_ev == at);
	rt10_rf_mode(false);
	CHECK(regs[0x47] == 0x4142 && regs[0x19] == 0x1041 && regs[0x2B] == 0x0000 && regs[0x30] == 0x0000);

	// Battery save: idle
	rt10_rf_idle();
	CHECK(regs[0x30] == 0x0000);

	// The debug link: page 0 only
	uint32_t val = 0x1234;
	CHECK(rt10_rf_chip_reg(0, 0, 0x13, &val, true) && regs[0x13] == 0x1234 && val == 0x1234);
	CHECK(!rt10_rf_chip_reg(0, 1, 0x17, &val, false) && !rt10_rf_chip_reg(1, 0, 0x17, &val, false));
	CHECK(!rt10_rf_chip_reg(0, 0, 0x80, &val, false));
}

// No lock counts only in the receive state, by bit 9 of each chip's 0x0C
static void test_unlocked(uint16_t id)
{
	reset(id);
	CHECK(rt10_rf_attach(&fbus, id) != RT10_RF_NONE);
	rt10_rf_init();
	regs[0x0C] = 0;
	CHECK(!rt10_rf_unlocked());	// idle
	rt10_rf_rx(927500000u, false, NULL, true);
	regs[0x0C] = 0;
	CHECK(rt10_rf_unlocked());
	regs[0x0C] = 0x0200;
	CHECK(!rt10_rf_unlocked());
	rt10_rf_tx_prepare(NULL, 927500000u, 5);
	rt10_rf_tx_tune(927500000u, false);
	regs[0x0C] = 0;
	CHECK(!rt10_rf_unlocked());	// transmitting
}

// The whole session on each chip ID; an unknown ID writes nothing
static void test_session_each_id(void)
{
	static const uint16_t ids[] = { FD6818_ID, BK4829_ID, 0x4819 };
	for (unsigned i = 0; i < sizeof ids / sizeof ids[0]; i++) {
		reset(ids[i]);
		regs[0x7E] = 0x302E;
		regs[0x24] = 0x1234;
		CHECK(rt10_rf_attach(&fbus, ids[i]) == (ids[i] == 0x4819 ? RT10_RF_NONE : ids[i] == FD6818_ID ? RT10_RF_FD6818 : RT10_RF_BK48XX));
		session();
		if (ids[i] == 0x4819) {
			CHECK(last_write(0, 0x30) == -1 && last_write(0, 0x03) == -1);
		}
	}
}

int main(void)
{
	test_fd6818_same();
	test_unknown_id();
	test_bk4829();
	test_session_each_id();
	test_unlocked(FD6818_ID);
	test_unlocked(BK4829_ID);
	printf("rt10RfchipTest: %d failures\n", failures);
	return failures != 0;
}
