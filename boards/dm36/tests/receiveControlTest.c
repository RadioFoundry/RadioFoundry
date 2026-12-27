// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Run the board's mode switch with a beep completion injected immediately after the RF table writes register 0x47.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "platform.h"
#include "dm32.h"

static uint32_t irq_save(void) { return 0; }
static void irq_restore(uint32_t s) { (void)s; }
static uint32_t dac, dac_c;
#define hrc_irq_save irq_save
#define hrc_irq_restore irq_restore
#undef DAC_DATA_B
#define DAC_DATA_B dac
#undef DAC_DATA_C
#define DAC_DATA_C dac_c
#include "../../dm32/radio_dm32.c"

static uint16_t af, adc, bandwidth;
static uint32_t regs[C7_RF_MOD_BIAS / 4u + 1u];
static bool end_beep, amplifier, detecting;
static uint8_t section;	// what fd6818_detect finds
static struct {
	uint16_t r40, taken;	// FD6818 0x40, and the word in it at the last state entry (it acts there)
	unsigned tunes, states, r40_writes;
	uint16_t state;
	bool tx;
} chip;
#define BAND_WORD	0x39F0u
#define TX_WORD		0x34D2u
// The radio never receives (the LNA on) on 0x40's TX word
#define RECEIVING()	(lna_uhf && !chip.tx && chip.r40 == BAND_WORD && chip.taken == BAND_WORD)
static bool lna_uhf, tx_last, tx_listening;	// tx_last: no burst left to send (hrc7000DmrTest has the engine's)

// What the radio did to the FD6818 and the UHF LNA, in order (test_dmr_only)
static char trace[512];
static size_t trace_n;
static void note(const char *what, unsigned value)
{
	if (trace_n + 16u < sizeof(trace)) {
		trace_n += (size_t)snprintf(trace + trace_n, sizeof(trace) - trace_n, "%s%X ", what, value);
	}
}
static void trace_clear(void) { trace_n = 0; trace[0] = '\0'; }
#define TRACE_IS(want) \
	do { \
		if (strcmp(trace, want) != 0) { \
			fprintf(stderr, "line %d: got \"%s\", want \"%s\"\n", __LINE__, trace, want); \
			assert(!"trace"); \
		} \
	} while (0)

void fd6818_set_mode(fd6818_t *dev, fd6818_mode_t next)
{
	uint16_t table_af = next == FD6818_MODE_DMR ? 0x6943 : 0x6042;
	af = table_af;
	dev->air = FD6818_AIR_OFF;	// as the driver: every mode change ends the session's words
	if (end_beep) {
		assert(pcm_on);
		speaker_pcm(false);
		assert(af == table_af);
	}
}

void fd6818_set_bandwidth(fd6818_t *dev, uint16_t word) { note("bw=", word); dev->bw_reg = bandwidth = word; }
void fd6818_set_air(fd6818_t *dev, fd6818_air_t air) { dev->air = (uint8_t)air; }
uint16_t fd6818_dmr_bw(const fd6818_t *dev)
{
	return dev->air == FD6818_AIR_C4FM && dev->variant->bw_c4fm != 0u ? dev->variant->bw_c4fm : dev->variant->bw_dmr;
}
void fd6818_af_mute(fd6818_t *dev, bool mute) { af = mute ? 0x6042 : 0x6142; }
void fd6818_write(fd6818_t *dev, uint8_t reg, uint16_t val)
{
	if (detecting) {
		return;
	}
	if (rf_b && reg == FD_REG_RX_GATE) {
		assert(val == FD_RX_GATE_OPEN || val == FD_RX_GATE_CLOSED);
		return;
	}
	if (reg == FD6818_REG_BAND_B) {
		note("40=", val);
		chip.r40 = val;
		chip.r40_writes++;
		return;
	}
	assert(reg == 0x48 || (rf_b && (reg == FD_REG_CSS_A || reg == FD_REG_CSS_B)));
}
uint8_t fd6818_detect(fd6818_t *dev, rfbus_t *b, const fd6818_variant_t *const *v, uint8_t n, uint32_t hz, uint32_t ms)
{
	return section;
}
uint16_t fd6818_read(fd6818_t *dev, uint8_t reg) { return 0; }
void bands_rf_section(bool setup_b) {}
const fd6818_variant_t fd6818_variant_default, fd6818_variant_b_dmr_b2f8;
void fd6818_rx_sleep(fd6818_t *dev, bool sleep, fd6818_mode_t m) {}
void hrc7000_fm_idle(hrc7000_t *d) {}
void hrc7000_dmr_enter(hrc7000_t *d, uint32_t bias, uint8_t gain) {}
void hrc7000_audio_bits(hrc7000_t *d, uint32_t set, uint32_t clear) {}
void hrc_audio_pcm_ring(hrc7000_t *d, bool on) {}
void hrc_pin_write(uint8_t pin, bool level)
{
	if (pin == PIN_AMP_EN) {
		amplifier = level;
	} else if (pin == PIN_UHF_LNA) {
		lna_uhf = level;
		note("lna=", level);
	}
}
// Writing the state the chip is in already enters nothing, so 0x40 doesn't act (gotchas 3.17). This model assumes that a
// direct switch from TX to RX is a state entry, so that 0x40 acts there. That isn't measured on a radio, and a normal
// end on one frequency relies on it (hardware-dm32.md 8.3)
static void enter_state(uint16_t state)
{
	bool tx = state == FD6818_STATE_TX;
	if (state == FD6818_STATE_IDLE) {
		chip.state = state;
		return;
	}
	note("tx=", tx);
	chip.states++;
	chip.tx = tx;
	if (state != chip.state) {
		chip.taken = chip.r40;
	}
	chip.state = state;
}

void fd6818_band_word(fd6818_t *dev) { fd6818_write(dev, FD6818_REG_BAND_B, BAND_WORD); }
uint16_t fd6818_dmr_tx_cal(const fd6818_t *dev, uint8_t cal) { return rf_b ? 0u : TX_WORD; }
void fd6818_set_freq(fd6818_t *dev, uint32_t hz)
{
	note("freq=", hz);
	chip.state = FD6818_STATE_IDLE;
	fd6818_band_word(dev);
	dev->freq_10hz = (hz + 5u) / 10u;
	chip.tunes++;
}
void fd6818_set_state(fd6818_t *dev, uint16_t state) { enter_state(state); }
void fd6818_dmr_burst_at(fd6818_t *dev, bool tx, uint16_t bw, uint32_t hz)
{
	if ((hz + 5u) / 10u != dev->freq_10hz) {
		fd6818_set_freq(dev, hz);
	}
	if (tx) {
		chip.state = FD6818_STATE_IDLE;	// to RX: straight from TX (hardware-dm32.md 8.5)
	} else {
		bandwidth = bw;
	}
	enter_state(tx ? FD6818_STATE_TX : FD6818_STATE_RX);
}
void fd6818_tx_audio(fd6818_t *dev, bool on) { note("audio=", on); }
bool hrc_dmr_tx_last_out(void) { return tx_last; }
bool hrc_dmr_tx_listening(void) { return tx_listening; }
void hrc_dac_b_power(bool on) {}
void hrc_dmr_enter(void) {}
void hrc_dmr_leave(void) {}
void hrc_rfburst_disarm(void) {}
bool hrc_rfburst_armed(void) { return false; }
uint8_t bf_cal_tx_center(void) { return 128; }
uint16_t bf_cal_modcal(uint32_t hz) { return 0; }

void hrc_adc_init(void) {}
void hrc_pin_in(uint8_t pin) {}
void hrc_pin_out(uint8_t pin, bool on) {}
uint32_t hal_millis(void) { return 0; }
uint16_t hrc_adc_read(uint8_t ch) { assert(ch == KNOB_ADC_CH); return adc; }

// What tx() and rx_tune() call and these tests don't look at
static const band_t test_bands[] = { { .lo_hz = 400000000, .hi_hz = 480000000, .tx = true } };
const board_t board = { .bands = test_bands, .band_count = 1, .power_count = 1 };
static bool cal_valid = true;
bool bf_cal_valid(void) { return cal_valid; }
uint8_t bf_cal_tx_byte(uint32_t hz, bf_cal_row_t row) { return 0; }
uint16_t bf_cal_power_level(uint32_t hz, uint8_t level) { return 1000; }
void pa_keyup_select(const pa_keyup_cfg_t *defaults) {}
pa_keyup_t pa_keyup_plan(uint16_t d, uint16_t top, uint16_t ref) { return (pa_keyup_t){ 0 }; }
void hrc_rfburst_arm(void) {}
void hal_delay_ms(uint32_t ms) {}
void fd6818_set_rx_tone(fd6818_t *dev, fd6818_tone_t type, uint16_t value) {}
void fd6818_set_am(fd6818_t *dev, bool on) {}
void fd6818_fm_tx_prepare(fd6818_t *dev) {}
void fd6818_fm_tx_cal(fd6818_t *dev, uint8_t cal) {}
void hrc7000_set_subtone(hrc7000_t *d, bool on, hrc7000_tone_t type, uint16_t value) {}
void hrc7000_fm_tx(hrc7000_t *d, bool wide) {}
void hrc7000_fm_rx(hrc7000_t *d, bool wide) {}
void hrc7000_tx_tone_side(hrc7000_t *d, bool on) {}

static void test_mode_change(void)
{
	modem.regs = regs;
	regs[C7_RF_MODE / 4u] = HRC7000_RF_MODE_DEFAULT;
	fd.bus = &fd_bus.bus;
	rx_audio = true;
	set_mode(RADIO_MODE_DMR);
	assert((regs[C7_RF_MODE / 4u] & C7_RF_MODE_AF_GAIN) == C7_AF_GAIN_A);
	set_mode(RADIO_MODE_FM);
	assert(regs[C7_RF_MODE / 4u] == HRC7000_RF_MODE_DEFAULT);
	rf_b = true;	// the newer section keeps its start-up gain
	speaker_pcm(true);
	assert(af == 0x6042);
	end_beep = true;
	set_mode(RADIO_MODE_DMR);
	end_beep = false;
	assert(!pcm_on && af == 0x6943);
	assert(regs[C7_RF_MODE / 4u] == HRC7000_RF_MODE_DEFAULT);
	speaker_pcm(true);
	speaker_pcm(false);
	assert(af == 0x6943);
	speaker_pcm(true);
	end_beep = true;
	set_mode(RADIO_MODE_FM);
	end_beep = false;
	assert(!pcm_on && af == 0x6042);
	speaker_pcm(true);
	speaker_pcm(false);
	assert(af == 0x6142);
}

static void test_aprs_receive_mute(void)
{
	for (unsigned muted = 0; muted < 2; muted++) {
		vol_muted = muted;
		audio(true);
		assert(amplifier == !muted);
		aprs_listen_route(true);
		assert(amplifier == !muted && af == 0x6142);
		aprs_listen_route(false);
		assert(amplifier == !muted && af == 0x6142);
	}
	audio(false);
	aprs_listen_route(true);
	assert(!amplifier && af == 0x6142);
	aprs_listen_route(false);
	assert(!amplifier && af == 0x6042);
}

static void test_receive_filter(void)
{
	static const fd6818_variant_t setup_b = { .bw_dmr = 0x3048, .bw_c4fm = 0x3028 };
	static const fd6818_variant_t setup_a = { .bw_dmr = 0x4048 };
	static const air_profile_t p25 = { .shape = AIR_SHAPE_C4FM, .sym_rate = 4800 };
	static const air_profile_t nxdn = { .shape = AIR_SHAPE_RRC, .sym_rate = 4800 };
	static const air_profile_t phase2 = { .shape = AIR_SHAPE_HDQPSK, .sym_rate = 6000 };

	rf_b = true;
	fd.variant = &setup_b;
	set_mode(RADIO_MODE_DMR);
	have_rx = true;
	assert(fd6818_dmr_bw(&fd) == 0x3048);
	dmr_board.rx_profile(&p25);
	assert(bandwidth == 0x3028 && fd6818_dmr_bw(&fd) == bandwidth);
	dmr_board.rx_profile(NULL);
	assert(bandwidth == 0x3048 && fd6818_dmr_bw(&fd) == bandwidth);
	dmr_board.rx_profile(&nxdn);
	assert(bandwidth == 0x3048);
	dmr_board.rx_profile(NULL);
	dmr_board.rx_profile(&phase2);
	assert(bandwidth == 0x3048);
	dmr_board.rx_profile(NULL);

	// A session closing while suspended in FM must leave the FM filter alone.
	dmr_board.rx_profile(&p25);
	set_mode(RADIO_MODE_FM);
	have_rx = true;
	bandwidth = 0;
	dmr_board.rx_profile(NULL);
	assert(bandwidth == 0 && fd6818_dmr_bw(&fd) == 0x3048);

	// A session still open after FM gets its words back with DMR mode, and after a transmission its filter
	set_mode(RADIO_MODE_DMR);
	dmr_board.rx_profile(&p25);
	set_mode(RADIO_MODE_FM);
	assert(fd.air == FD6818_AIR_OFF);
	set_mode(RADIO_MODE_DMR);
	assert(fd.air == FD6818_AIR_C4FM);
	have_rx = true;
	transmitting = true;
	bandwidth = 0;
	dmr_board.rx_profile(NULL);
	dmr_board.rx_profile(&p25);
	assert(bandwidth == 0);	// not under a transmission
	transmitting = false;
	fd.bw_reg = 0x3048;
	dmr_board.rx_profile(&p25);
	assert(bandwidth == 0x3028);
	dmr_board.rx_profile(NULL);
	set_mode(RADIO_MODE_FM);

	rf_b = false;
	fd.variant = &setup_a;
	set_mode(RADIO_MODE_DMR);
	have_rx = true;
	fd.bw_reg = 0x4048;	// the DMR table's
	bandwidth = 0;
	dmr_board.rx_profile(&p25);
	assert(bandwidth == 0 && fd6818_dmr_bw(&fd) == 0x4048);
	dmr_board.rx_profile(NULL);
}

// The modem driver's part for a receiver that settles runs on set-up A's RF section alone, the one it was measured on
static void test_rf_section(void)
{
	static const struct { bool b, unlocked, settles; } want[] = {
		{ false, false, true }, { true, false, false }, { false, true, false },
	};
	modem.regs = regs;
	detecting = true;
	for (section = 0; section < 3; section++) {
		modem.rx_settles = section != 0;
		rf_detect();
		assert(rf_b == want[section].b && rf_unlocked == want[section].unlocked);
		assert(modem.rx_settles == want[section].settles);
	}
	detecting = false;
	rf_b = rf_unlocked = false;
}

static void test_volume_knob(void)
{
	// Endpoints, calibration knots, interpolation on both slopes, and saturation above the last knot.
	static const struct { uint16_t raw; int percent; } points[] = {
		{ 0, 0 }, { 29, 12 }, { 43, 18 }, { 57, 25 }, { 86, 37 }, { 114, 50 }, { 178, 56 },
		{ 243, 62 }, { 387, 75 }, { 459, 81 }, { 532, 87 }, { 671, 99 }, { 672, 100 }, { 1023, 100 },
	};
	for (unsigned i = 0; i < sizeof(points) / sizeof(points[0]); i++) {
		adc = points[i].raw;
		assert(board_power.volume() == points[i].percent);
	}
	int previous = 0;
	for (adc = 0; adc <= 1023; adc++) {
		int now = board_power.volume();
		assert(now >= previous && now <= previous + 1 && now <= 100);
		previous = now;
	}
}

static void no_wait(uint32_t us) { (void)us; }

static bool begin_in_done;	// the stack starts its next transmission from the modem's TX done

static void tx_done(void)
{
	if (dmr_board.tx_done != NULL) {
		dmr_board.tx_done();
	}
	tx_last = !begin_in_done;
}

// The engine goes idle in the burst's TX off, while the RF task sleeps in it
static void done_in_wait(uint32_t us)
{
	(void)us;
	tx_last = true;
	tx_done();
}

// The LNA between a keyed transmission's bursts and at its end (hardware-dm32.md 8.5). A simplex hotspot stays keyed
// between its transmissions, so no rx_tune comes at their end
static void test_burst_lna(void)
{
	static const fd6818_variant_t setup = { .bw_dmr = 0x4048 };
	fd.variant = &setup;
	rx_hz = tx_hz = 438800000;
	dmr_r40 = 0;
	dmr_keyed = true;
	tx_last = false;
	lna(rx_hz, true);

	burst_on(no_wait, no_wait);
	assert(!lna_uhf);
	burst_off(no_wait);
	assert(!lna_uhf);	// between the bursts of a transmission that doesn't listen
	tx_listening = true;
	burst_on(no_wait, no_wait);
	assert(!lna_uhf);
	burst_off(no_wait);
	assert(lna_uhf);	// ... and of one that does
	tx_listening = false;

	// The last burst's TX off, the engine still draining: on at once, not at the TX done a slot later
	burst_on(no_wait, no_wait);
	tx_last = true;
	burst_off(no_wait);
	assert(lna_uhf);
	tx_done();
	assert(lna_uhf);

	// An end not known at the burst's TX off (an abort, a stall)
	tx_last = false;
	burst_on(no_wait, no_wait);
	burst_off(no_wait);
	assert(!lna_uhf);
	tx_last = true;
	tx_done();
	assert(lna_uhf);

	// TX done while the burst is still on: the LNA waits for its TX off, and comes on there even when the next
	// transmission has begun by then (it may need the repeater's slots before its first burst)
	for (unsigned again = 0; again < 2; again++) {
		tx_last = false;
		burst_on(no_wait, no_wait);
		begin_in_done = again;
		done_in_wait(0);
		assert(!lna_uhf);
		done_in_wait(0);	// and a second TX done in the same burst
		assert(!lna_uhf);
		burst_off(no_wait);
		assert(lna_uhf);
	}
	begin_in_done = false;
	burst_on(no_wait, no_wait);
	burst_off(no_wait);
	assert(!lna_uhf);	// the next transmission's own bursts: off again

	// Not keyed: the LNA is the receiver's and the FM transmitter's
	dmr_keyed = false;
	tx_last = true;
	tx_done();
	assert(!lna_uhf);
}

static void keyed(uint32_t hz)
{
	chip.r40_writes = chip.tunes = chip.states = 0;
	tx_last = tx_listening = false;
	assert(tx(hz, RADIO_BW_12K5, 1, NULL));
	assert(RECEIVING());	// a hotspot keys to listen
	chip.r40_writes = 0;
}

static void burst(bool last)
{
	burst_on(no_wait, no_wait);
	assert(!lna_uhf && chip.tx && chip.taken == (rf_b || !cal_valid ? BAND_WORD : TX_WORD));
	tx_last = last;
	bandwidth = 0;
	burst_off(no_wait);
	assert(!chip.tx && bandwidth == fd.variant->bw_dmr);
}

// 0x40 through a DMR transmission (hardware-dm32.md 8.3): the bursts on the TX word, all receiving on the band word,
// and nothing set up again at the end (gotchas 3.14)
static void test_burst_band_word(void)
{
	const uint32_t ch = 438800000, split = 431200000;
	set_mode(RADIO_MODE_FM);
	set_mode(RADIO_MODE_DMR);
	assert(rx(ch, RADIO_BW_12K5, NULL) && RECEIVING());

	// It doesn't listen: the TX word written once, the band word once after the last burst
	keyed(ch);
	burst(false);
	burst(false);
	assert(chip.r40_writes == 1 && !lna_uhf);
	burst(true);
	assert(chip.r40_writes == 2 && RECEIVING());
	chip.tunes = chip.states = 0;
	tx_done();
	dmr_board.tx_end();
	assert(chip.tunes == 0 && chip.states == 0 && chip.r40_writes == 2 && RECEIVING() && !transmitting);

	// Ended after a burst's TX off (an abort): the band word goes back then, with no tune
	for (unsigned hook = 0; hook < 2; hook++) {
		keyed(ch);
		burst(false);
		assert(!lna_uhf);
		chip.tunes = 0;
		if (hook) {
			tx_done();
			assert(RECEIVING());
		}
		dmr_board.tx_end();	// ... or here, with TX_DONE lost
		assert(chip.tunes == 0 && RECEIVING());
	}

	// It listens between its bursts
	keyed(ch);
	tx_listening = true;
	burst(false);
	assert(RECEIVING());
	burst(false);
	assert(RECEIVING());
	burst(true);
	assert(RECEIVING());
	dmr_board.tx_end();

	// A split channel: each burst's retune writes the band word, and the TX word follows it
	for (unsigned listen = 0; listen < 2; listen++) {
		keyed(split);
		tx_listening = listen;
		burst(false);
		assert(fd.freq_10hz == ch / 10u && chip.r40 == BAND_WORD && lna_uhf == listen);
		burst(true);
		assert(fd.freq_10hz == ch / 10u && RECEIVING());
		chip.tunes = chip.states = 0;
		dmr_board.tx_end();
		assert(chip.tunes == 0 && chip.states == 0 && RECEIVING());
	}

	// Unkeyed between bursts: a full set-up
	keyed(ch);
	burst(false);
	tx_off();
	assert(RECEIVING());

	// Without a valid calibration 0x40 keeps its band word
	cal_valid = false;
	keyed(ch);
	burst(false);
	burst(true);
	assert(chip.r40_writes == 0 && RECEIVING());
	dmr_board.tx_end();
	cal_valid = true;

	// Set-up B: no TX word
	rf_b = true;
	keyed(ch);
	burst(false);
	burst(true);
	assert(chip.r40_writes == 0 && RECEIVING());
	dmr_board.tx_end();
	rf_b = false;
}

#define DAC_CTL		regs[C7_DAC_CONTROL / 4u]
#define DAC_MAIN	0x8000001Bu	// power-on's, kept by FM, P25, NXDN and YSF
#define DAC_DMR		0x80000000u

// One keyed DMR transmission of two bursts on set-up A or B: the TX word, the muted TX audio and the LNA off between
// the bursts
static void dmr_transmission(uint32_t ch)
{
	assert(DAC_CTL == DAC_DMR);
	trace_clear();
	keyed(ch);
	assert((strstr(trace, "audio=0") == NULL) == rf_b);	// muted at key-up on set-up A alone
	trace_clear();
	burst(false);
	assert(!lna_uhf);
	// Set-up A sends on the TX word and leaves 0x50 muted; set-up B unmutes at every burst
	TRACE_IS(rf_b ? "lna=0 tx=1 audio=1 tx=0 " : "lna=0 40=34D2 tx=1 tx=0 ");
	trace_clear();
	burst(true);
	assert(RECEIVING() && DAC_CTL == DAC_DMR && strstr(trace, "audio=0") == NULL);
	dmr_board.tx_end();
}

// The same in a P25, NXDN or YSF session: the calls plain upstream makes, in its order
static void session_transmission(uint32_t ch, uint16_t bw)
{
	char want[128];
	assert(DAC_CTL == DAC_MAIN);
	tx_last = tx_listening = false;
	trace_clear();
	assert(tx(ch, RADIO_BW_12K5, 1, NULL));
	snprintf(want, sizeof(want), "freq=%X 40=%X lna=1 bw=%X tx=0 ", (unsigned)ch, BAND_WORD, fd.variant->bw_dmr);
	TRACE_IS(want);	// no 0x40 TX word, 0x50 not muted
	for (unsigned i = 0; i < 2; i++) {
		trace_clear();
		burst_on(no_wait, no_wait);
		TRACE_IS("lna=0 tx=1 audio=1 ");
		trace_clear();
		bandwidth = 0;
		burst_off(no_wait);
		TRACE_IS("tx=0 lna=1 ");	// the LNA after every burst
		assert(bandwidth == bw);	// the session's receive filter back
	}
	trace_clear();
	dmr_board.tx_end();
	if (bw == fd.variant->bw_dmr) {
		TRACE_IS("audio=0 lna=1 ");
	} else {
		TRACE_IS("audio=0 lna=1 bw=3028 ");	// set-up B in P25: the C4FM filter back
	}
}

// DMR's DAC_CONTROL, 0x40 TX word, muted 0x50 and LNA rule are DMR's alone: not FM's, P25's, NXDN's or YSF's
static void test_dmr_only(void)
{
	static const fd6818_variant_t setup_a = { .bw_dmr = 0x4048 };
	static const fd6818_variant_t setup_b = { .bw_dmr = 0x3048, .bw_c4fm = 0x3028 };
	static const air_profile_t p25 = { .shape = AIR_SHAPE_C4FM, .sym_rate = 4800 };
	static const air_profile_t nxdn = { .shape = AIR_SHAPE_RRC, .sym_rate = 4800 };	// YSF: the same shape
	static const air_profile_t *const profiles[] = { &p25, &nxdn };
	const uint32_t ch = 438800000;

	dmr_board.rx_profile(NULL);
	set_mode(RADIO_MODE_FM);
	DAC_CTL = DAC_MAIN;	// as hrc7000_power_on_init leaves it
	for (unsigned b = 0; b < 2; b++) {
		rf_b = b != 0;
		fd.variant = rf_b ? &setup_b : &setup_a;
		set_mode(RADIO_MODE_DMR);
		assert(rx(ch, RADIO_BW_12K5, NULL));
		dmr_transmission(ch);
		for (unsigned i = 0; i < 2; i++) {
			// DMR -> P25 or NXDN -> DMR
			dmr_board.rx_profile(profiles[i]);
			assert(DAC_CTL == DAC_MAIN);
			assert(rx(ch, RADIO_BW_12K5, NULL));
			session_transmission(ch, rf_b && profiles[i] == &p25 ? 0x3028 : fd.variant->bw_dmr);
			assert(DAC_CTL == DAC_MAIN);
			dmr_board.rx_profile(NULL);
			dmr_transmission(ch);

			// A session still open through FM, then closed
			dmr_board.rx_profile(profiles[i]);
			set_mode(RADIO_MODE_FM);
			assert(DAC_CTL == DAC_MAIN);
			set_mode(RADIO_MODE_DMR);
			assert(DAC_CTL == DAC_MAIN);
			dmr_board.rx_profile(NULL);
			have_rx = false;
			assert(rx(ch, RADIO_BW_12K5, NULL));
			dmr_transmission(ch);
		}
		// DMR -> FM -> DMR
		set_mode(RADIO_MODE_FM);
		assert(DAC_CTL == DAC_MAIN);
		assert(rx(ch, RADIO_BW_12K5, NULL));
		trace_clear();
		assert(tx(ch, RADIO_BW_12K5, 1, NULL));
		assert(DAC_CTL == DAC_MAIN && strstr(trace, "40=34D2") == NULL);
		tx_off();
		set_mode(RADIO_MODE_DMR);
		assert(rx(ch, RADIO_BW_12K5, NULL));
		dmr_transmission(ch);
		set_mode(RADIO_MODE_FM);
	}
	rf_b = false;
}

int main(void)
{
	test_mode_change();
	test_aprs_receive_mute();
	test_volume_knob();
	test_receive_filter();
	test_burst_lna();
	test_burst_band_word();
	test_dmr_only();
	test_rf_section();
	puts("receiveControlTest: mode change, APRS receive mute, volume knob, receive filter, burst LNA, band word, "
	     "DMR-only changes and RF section passed");
	return 0;
}
