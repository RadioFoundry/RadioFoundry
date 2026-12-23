// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The GD-77's radio and power files (radio_gd77.c, power_gd77.c) with fake pins, buses and calibration: which chip the
// speaker and the microphone are on in FM, in DMR and during a beep, the two-point bias in receive with and without
// calibration, the LEDs, and the transmitter. Built twice: the standard build, where tx() refuses everything and nothing
// moves a transmit pin, and with CONFIG_GD77_TX, where tx() needs a valid calibration point. The pins are written out
// here, not taken from pins.h, so a swapped pair there fails too.
#include <stdio.h>
#include <string.h>
#include "gd77.h"
#include "cal_gd77.h"
#include "dmr_gd77.h"
#include "hal_time.h"
#include "FreeRTOS.h"
#include "semphr.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

#define TX_EN		K22F_PIN(K22F_PORT_A, 17)
#define TX_UHF		K22F_PIN(K22F_PORT_E, 2)
#define TX_VHF		K22F_PIN(K22F_PORT_E, 3)
#define RX_UHF		K22F_PIN(K22F_PORT_C, 15)
#define RX_VHF		K22F_PIN(K22F_PORT_C, 13)
#define AMP		K22F_PIN(K22F_PORT_B, 0)
#define SPK_FM		K22F_PIN(K22F_PORT_C, 5)	// high = AT1846S
#define MIC_DMR		K22F_PIN(K22F_PORT_C, 6)	// high = HR_C6000
#define RED		K22F_PIN(K22F_PORT_C, 14)
#define GREEN		K22F_PIN(K22F_PORT_B, 18)

#define UHF_HZ		438500000u
#define VHF_HZ		144950000u

// --- Fake pins, DAC, clock ---

uint32_t SIM_SCGC6 = SIM_SCGC6_DAC0;
static bool pin[256];
static uint32_t dac;
static uint32_t tx_moves;	// a transmit pin went high, or the DAC above 0
static uint32_t us;
static int locks;

void k22f_pin_write(uint8_t p, bool level)
{
	pin[p] = level;
	if (level && (p == TX_EN || p == TX_UHF || p == TX_VHF)) {
		tx_moves++;
	}
}

void k22f_dac_write(uint16_t value)
{
	dac = value;
	if (value != 0) {
		tx_moves++;
	}
}

bool k22f_pin_read(uint8_t p) { return pin[p]; }
void k22f_dac_init(void) { dac = 0; }
k22f_status_t k22f_adc_init(uint8_t inst) { return K22F_OK; }
uint16_t k22f_adc_read(uint8_t inst, uint8_t channel) { return 0; }
uint16_t k22f_reset_cause(void) { return 0; }
void k22f_reset(void) {}
uint32_t hal_millis(void) { return us / 1000u; }
void hal_delay_ms(uint32_t ms) { us += ms * 1000u; }
void hal_delay_us(uint32_t n) { us += n; }
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return &locks; }

int xSemaphoreTake(SemaphoreHandle_t s, uint32_t wait)
{
	CHECK(locks == 0);
	return ++locks;
}

int xSemaphoreGive(SemaphoreHandle_t s) { return --locks == 0; }

// --- Fake buses: register files that read back what was written ---

static uint8_t c6k[16][256];
static uint16_t rf[256];	// AT1846S page 0
static uint16_t rf_page;

void gd77_c6k_bus_init(void) {}
void gd77_i2c_init(void) {}

bool gd77_c6k_transfer(void *ctx, const uint8_t *hdr, uint8_t hdr_len, const uint8_t *tx, uint8_t *rx, uint16_t len)
{
	if (hdr_len != 2) {
		return true;	// an extended address: not a register
	}
	for (uint16_t i = 0; i < len; i++) {
		uint8_t *cell = &c6k[hdr[0] & 0x0Fu][(uint8_t)(hdr[1] + i)];
		if ((hdr[0] & 0x80u) != 0) {
			if (rx != NULL) {
				rx[i] = *cell;
			}
		} else if (tx != NULL) {
			*cell = tx[i];
		}
	}
	return true;
}

bool i2c_a_write(uint8_t addr7, const uint8_t *data, uint32_t n)
{
	uint16_t v = (uint16_t)((data[1] << 8) | data[2]);
	if (data[0] == 0x7F) {
		rf_page = v;
	} else if (rf_page == 0) {
		rf[data[0]] = v;
	}
	return true;
}

bool i2c_a_write_isr(uint8_t addr7, const uint8_t *data, uint32_t n) { return i2c_a_write(addr7, data, n); }

bool i2c_a_write_read(uint8_t addr7, const uint8_t *w, uint32_t wn, uint8_t *r, uint32_t rn)
{
	r[0] = (uint8_t)(rf[w[0]] >> 8);
	r[1] = (uint8_t)rf[w[0]];
	return true;
}

bool gd77_vspi_xfer(void *ctx, bool write, uint8_t *buf, uint8_t len) { return true; }

// --- Fake board: bands, calibration, DMR engine ---

static bool uhf_cal, vhf_cal, cal_tx;	// a valid block per band; the frequency is inside its transmit range

static const band_t bands[] = {	// both bands may transmit here, so only tx() itself stands in the way
	{ .lo_hz = 136000000u, .hi_hz = 174000000u, .tx = true },
	{ .lo_hz = 400000000u, .hi_hz = 470000000u, .tx = true },
};
const board_t board = { .bands = bands, .band_count = 2 };

bool gd77_cal_at(uint32_t hz, gd77_cal_point_t *out)
{
	bool uhf = hz > 300000000u;
	gd77_cal_safe(out);
	if (!(uhf ? uhf_cal : vhf_cal)) {
		return false;
	}
	out->mod_valid = out->rx_valid = true;
	out->c6k_bias = uhf ? 0x234 : 0x1F6;
	out->c6k_offset = uhf ? 0x7B : 0x35;
	if (cal_tx) {
		out->valid = true;
		out->power_drive[0] = 0x3B;
		out->power_drive[1] = 0xC2;
	}
	return cal_tx;
}

bool hrc6000_dmr_enter(hrc_t *dev, uint8_t mod2, uint8_t mod1, uint8_t mic_gain)
{
	return dev->chip->dmr_enter(dev, mod2, mod1, mic_gain);	// hrc6000_dmr.c without the slot engine behind it
}

void gd77_dmr_board_init(hrc_t *modem) {}
void gd77_dmr_enter(void) {}
void gd77_dmr_leave(void) {}
void gd77_dmr_rx_restart(void) {}
bool gd77_dmr_rf_on_rx(void) { return false; }
bool gd77_dmr_tx_active(void) { return false; }
void gd77_dmr_tx_drop(void) {}

// --- Tests ---

static bool tx_quiet(void) { return !pin[TX_EN] && !pin[TX_UHF] && !pin[TX_VHF] && dac == 0; }
static bool bias_is(uint16_t bias, uint8_t offset)
{
	return c6k[4][0x47] == (bias & 0xFF) && c6k[4][0x48] == bias >> 8 && c6k[4][0x04] == offset;
}

static void test_audio_switches(void)
{
	// FM: the AT1846S on both the speaker and the microphone, the amplifier with the squelch
	gd77_radio.set_mode(RADIO_MODE_FM);
	CHECK(gd77_radio.rx(UHF_HZ, RADIO_BW_12K5, NULL));
	gd77_radio.audio(false);
	CHECK(!pin[AMP] && pin[SPK_FM] && !pin[MIC_DMR]);
	gd77_radio.audio(true);
	CHECK(pin[AMP] && pin[SPK_FM] && !pin[MIC_DMR]);

	// A beep in FM: the speaker on the HR_C6000, whose DAC drives both line outputs, and back
	c6k[4][0xE0] = c6k[4][0xE2] = c6k[4][0x22] = 0;
	gd77_speaker_pcm(true);
	CHECK(pin[AMP] && !pin[SPK_FM] && !pin[MIC_DMR]);
	CHECK((c6k[4][0xE0] & 0x18) == 0x18 && (c6k[4][0xE2] & 0x02) != 0 && (c6k[4][0x22] & 0x06) == 0x06);
	gd77_radio.audio(false);
	CHECK(pin[AMP]);	// the squelch closes under the beep
	gd77_speaker_pcm(false);
	CHECK(!pin[AMP] && pin[SPK_FM]);

	// DMR: the HR_C6000 on both. The FM squelch request doesn't open the amplifier, voice does
	gd77_radio.set_mode(RADIO_MODE_DMR);
	CHECK(!pin[SPK_FM] && pin[MIC_DMR] && !pin[AMP]);
	gd77_radio.audio(true);
	CHECK(!pin[AMP]);
	CHECK(c6k[4][0xE0] == 0x8B);	// DMR entry turns on one line output of the two
	gd77_speaker_pcm(true);
	CHECK(pin[AMP] && !pin[SPK_FM] && pin[MIC_DMR] && c6k[4][0xE0] == 0x9B);
	gd77_speaker_pcm(false);
	gd77_radio.audio(false);
	gd77_radio.set_mode(RADIO_MODE_FM);
	CHECK(pin[SPK_FM] && !pin[MIC_DMR] && !pin[AMP]);
	CHECK(locks == 0);
}

static void test_rx_paths_and_bias(void)
{
	// The bias applies in receive, in both modes, on a frequency without transmit calibration too
	uhf_cal = vhf_cal = true;
	cal_tx = false;
	for (int dmr = 0; dmr < 2; dmr++) {
		gd77_radio.set_mode(dmr ? RADIO_MODE_DMR : RADIO_MODE_FM);
		CHECK(gd77_radio.rx(UHF_HZ, RADIO_BW_12K5, NULL) && pin[RX_UHF] && !pin[RX_VHF] && bias_is(0x234, 0x7B));
		CHECK(gd77_radio.rx(VHF_HZ, RADIO_BW_12K5, NULL) && !pin[RX_UHF] && pin[RX_VHF] && bias_is(0x1F6, 0x35));
	}
	// A band without a valid block goes back to the chip's own values, not the other band's
	vhf_cal = false;
	CHECK(gd77_radio.rx(UHF_HZ, RADIO_BW_12K5, NULL) && bias_is(0x234, 0x7B));
	CHECK(gd77_radio.rx(VHF_HZ, RADIO_BW_12K5, NULL) && bias_is(GD77_CAL_DEF_BIAS, GD77_CAL_DEF_OFFSET));
	CHECK(!gd77_radio.rx(300000000u, RADIO_BW_12K5, NULL));
	gd77_radio.set_mode(RADIO_MODE_FM);
}

static void test_leds(void)
{
	gd77_power.led(LED_RED, true);
	CHECK(pin[RED] && !pin[GREEN]);
	gd77_power.led(LED_GREEN, true);
	gd77_power.led(LED_RED, false);
	CHECK(!pin[RED] && pin[GREEN]);
	gd77_power.led(LED_GREEN, false);
	CHECK(!pin[RED] && !pin[GREEN]);
}

#if !CONFIG_GD77_TX
static void test_tx(void)
{
	// Everything a transmission would need is there, and still nothing moves
	uhf_cal = vhf_cal = cal_tx = true;
	gd77_radio_diag_t d;
	gd77_radio_diag(&d);
	uint32_t refused = d.tx_refused;
	CHECK(!d.tx_build);
	for (int dmr = 0; dmr < 2; dmr++) {
		gd77_radio.set_mode(dmr ? RADIO_MODE_DMR : RADIO_MODE_FM);
		CHECK(gd77_radio.rx(UHF_HZ, RADIO_BW_12K5, NULL));
		CHECK(!gd77_radio.tx(UHF_HZ, RADIO_BW_12K5, 0, NULL) && !gd77_radio.tx(VHF_HZ, RADIO_BW_25K, 1, NULL));
		CHECK(!gd77_rf_dmr_switch(true) && !gd77_rf_dmr_keyed());	// the modem's burst interrupt
		gd77_radio.tx_off();
	}
	gd77_radio_diag(&d);
	CHECK(d.tx_refused == refused + 4 && tx_quiet());
	CHECK(tx_moves == 0);	// since the start of the program
}
#else
static void test_tx(void)
{
	CHECK(tx_moves == 0);	// nothing before the first tx()
	uhf_cal = cal_tx = true;
	vhf_cal = false;
	gd77_radio.set_mode(RADIO_MODE_FM);
	CHECK(gd77_radio.rx(UHF_HZ, RADIO_BW_12K5, NULL));
	CHECK(!gd77_radio.tx(VHF_HZ, RADIO_BW_12K5, 0, NULL));		// no calibration for the band
	CHECK(!gd77_radio.tx(300000000u, RADIO_BW_12K5, 0, NULL));	// outside the bands
	cal_tx = false;
	CHECK(!gd77_radio.tx(UHF_HZ, RADIO_BW_12K5, 0, NULL));		// outside the block's transmit range
	CHECK(!gd77_rf_dmr_switch(true));
	CHECK(tx_moves == 0 && tx_quiet());

	cal_tx = true;
	CHECK(gd77_radio.tx(UHF_HZ, RADIO_BW_12K5, 0, NULL));
	CHECK(pin[TX_EN] && pin[TX_UHF] && !pin[TX_VHF] && !pin[RX_UHF] && !pin[RX_VHF] && dac == 0x3B0);
	gd77_radio.tx_off();
	CHECK(tx_quiet() && pin[RX_UHF]);

	// DMR: tx() only arms, the burst interrupt keys
	gd77_radio.set_mode(RADIO_MODE_DMR);
	CHECK(gd77_radio.rx(UHF_HZ, RADIO_BW_12K5, NULL) && gd77_radio.tx(UHF_HZ, RADIO_BW_12K5, 1, NULL) && tx_quiet());
	CHECK(gd77_rf_dmr_switch(true) && gd77_rf_dmr_keyed() && pin[TX_EN] && pin[TX_UHF] && dac == 0xC20);
	CHECK(gd77_rf_dmr_switch(false) && tx_quiet() && pin[RX_UHF]);
	gd77_radio.tx_off();
	CHECK(!gd77_rf_dmr_switch(true) && tx_quiet());

	// The transmitter off from anywhere, the DAC only once its clock runs
	CHECK(gd77_radio.tx(UHF_HZ, RADIO_BW_12K5, 1, NULL) && gd77_rf_dmr_switch(true));
	SIM_SCGC6 = 0;
	board_rf_safe();
	CHECK(!pin[TX_EN] && !pin[TX_UHF] && !pin[TX_VHF] && dac != 0);
	SIM_SCGC6 = SIM_SCGC6_DAC0;
	board_rf_safe();
	CHECK(tx_quiet());
}
#endif

int main(void)
{
	memset(pin, 1, sizeof pin);	// levels left by whatever ran before
	pin[RED] = pin[GREEN] = false;
	gd77_radio.init();
	CHECK(tx_quiet() && !pin[RX_UHF] && !pin[RX_VHF] && !pin[AMP] && pin[SPK_FM] && !pin[MIC_DMR]);
	CHECK(bias_is(GD77_CAL_DEF_BIAS, GD77_CAL_DEF_OFFSET));	// what the chip's set-up writes is the fallback
	test_audio_switches();
	test_rx_paths_and_bias();
	test_leds();
	test_tx();
	printf("gd77RadioTest (transmit %s): %d failures\n", CONFIG_GD77_TX ? "on" : "off", failures);
	return failures != 0;
}
