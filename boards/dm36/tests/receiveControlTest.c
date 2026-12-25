// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Run the board's mode switch with a beep completion injected immediately after the RF table writes register 0x47.
#include <assert.h>
#include <stdio.h>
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
static uint32_t regs[C7_RF_MODE / 4u + 1u];
static bool end_beep, amplifier, detecting;
static uint8_t section;	// what fd6818_detect finds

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

void fd6818_set_bandwidth(fd6818_t *dev, uint16_t word) { dev->bw_reg = bandwidth = word; }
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
	assert(reg == 0x48 || (rf_b && (reg == FD_REG_CSS_A || reg == FD_REG_CSS_B)));
}
uint8_t fd6818_detect(fd6818_t *dev, rfbus_t *b, const fd6818_variant_t *const *v, uint8_t n, uint32_t hz, uint32_t ms)
{
	return section;
}
uint16_t fd6818_read(fd6818_t *dev, uint8_t reg) { return 0; }
void fd6818_set_state(fd6818_t *dev, uint16_t state) {}
void bands_rf_section(bool setup_b) {}
const fd6818_variant_t fd6818_variant_default, fd6818_variant_b_dmr_b2f8;
void fd6818_rx_sleep(fd6818_t *dev, bool sleep, fd6818_mode_t m) {}
void hrc7000_fm_idle(hrc7000_t *d) {}
void hrc7000_dmr_enter(hrc7000_t *d, uint32_t bias, uint8_t gain) {}
void hrc7000_audio_bits(hrc7000_t *d, uint32_t set, uint32_t clear) {}
void hrc_audio_pcm_ring(hrc7000_t *d, bool on) {}
void hrc_pin_write(uint8_t pin, bool level) { if (pin == PIN_AMP_EN) amplifier = level; }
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
	assert(bandwidth == 0x3048 && fd.air == FD6818_AIR_PLAIN);	// set-up B's words are for P25 Phase 1 only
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
	dmr_board.rx_profile(&nxdn);
	assert(fd.air == FD6818_AIR_OTHER);	// every mode on set-up A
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

int main(void)
{
	test_mode_change();
	test_aprs_receive_mute();
	test_volume_knob();
	test_receive_filter();
	test_rf_section();
	puts("receiveControlTest: mode change, APRS receive mute, volume knob, receive filter and RF section passed");
	return 0;
}
