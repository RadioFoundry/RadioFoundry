// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D168UV receive tap and transmit samples, through the shared sample tap (drivers/audio/sample_tap).
//
// Receive: the WX4818N's demodulated receive signal on PC0, ADC channel 10 (the platform's ADC stream, a timer's
// trigger and DMA). APRS receive reads it at 9600 Hz on an FM channel (hal_afsk.h); P25 and NXDN (the air tap,
// hal_baseband_t: the soft modem) at 16 kHz on a digital channel. One user at a time. Readings reach the reader only
// while the radio receives in the reader's mode (d168uv_rx_in); otherwise what is held is dropped.
//
// Transmit: TIM4 CH4 on PB9 as a PWM, its duty the sample, written by the shared transmit line
// (drivers/audio/line_tap/line_tap.h) at 24 kHz into the RF chip's line input (d168uv_line_in): APRS's tones, FM
// transmit's tones (DTMF, the 1750 Hz burst, the roger beep), each phase continuous, and the soft modem's samples. The
// beeps share the timer; a key-up stops the beep.
#include "d168uv.h"
#include "config.h"

#if CONFIG_APRS || CONFIG_AIR || CONFIG_DTMF || CONFIG_FM_TX_TONES
#include "pins.h"
#include "mcu_io.h"
#include "audio/sample_tap/sample_tap.h"
#include "audio/line_tap/line_tap.h"
#if CONFIG_APRS
#include "aprs/afsk.h"
#endif
#if CONFIG_AIR
#include "hal_time.h"
#include "air/air_tap.h"
#if CONFIG_AIR
#include "modem/sct/sct_air.h"
#include "modem/sct/sct_board.h"
#endif
#endif

// 1024 readings: the DMA's buffer and the ring of samples, 512 each (sample_tap.h); 32 ms at 16 kHz, 53 ms at 9600 Hz,
// and the readers come every 2 ms (the air tap) or 25 ms (APRS)
#define RING_LEN		1024u

#if CONFIG_AIR
// While the receive tap is stopped for the air tap's transmit side, its memory holds that side's: PB9's duties (two
// bytes each) and the soft modem's transmitter
#define TX_RING_LEN		1024u	// duties: 42 ms at 24 kHz (the air tap keeps 30 ms ahead)
static union {
	uint16_t rx[RING_LEN];
	struct {
		uint16_t duty[TX_RING_LEN];
		air_softmodem_tx_t sm;
	} tx;
} ring_mem;
#define ring_buf		ring_mem.rx
#elif CONFIG_APRS_RX
static uint16_t ring_buf[RING_LEN];
#endif

#if !(CONFIG_AIR || CONFIG_APRS_RX)
static uint16_t ring_buf[1];	// no receive tap: tap_lend_setup's memory is never started
#endif

#define PWM_TIM_N		4u
#define PWM_CH			4u
#define PWM_AF			0u	// gd32f30x: the pin's output mode, no AF number
// 1024 steps: an 8-bit duty's quantization noise costs an air transmission's spectrum. Level constants keep 1/256 of
// the period a step
#define PWM_PERIOD		1024u
#define TX_HZ			24000u

#if CONFIG_APRS
// The tones' peak at the core's level 50 (its nominal deviation, about 3 kHz), in duty steps. On air at 446 MHz
// (test_aprs.py's peak): 3.04-3.14 kHz, twist +1.6-1.8 dB
#define AFSK_AMP_NOMINAL	76u
#endif
#if CONFIG_AIR
// The PA dark after an air key-up, inside TX_SETTLE_MS: the carrier holds its frequency from about 60 ms after the
// key-up (no drift at the lowest power)
#define AIR_DARK_MS		100u
#endif

static const tap_lend_cfg_t lend_cfg = {
	.pin = { PIN_RX_AUDIO }, .adc_ch = ADC_RX_AUDIO, .ring = ring_buf, .len = sizeof ring_buf / sizeof ring_buf[0],
};

static const line_tap_cfg_t line_cfg = {
	.pin = { PIN_TONE }, .tim = PWM_TIM_N, .ch = PWM_CH, .af = PWM_AF, .ccr = &MCU_TIM_CCR4(MCU_TIM(PWM_TIM_N)),
	.period = PWM_PERIOD, .hz = TX_HZ,
#if CONFIG_AIR
	// The line input inverts: a higher duty lowers the carrier
	.air_invert = true, .duty = ring_mem.tx.duty, .duty_bytes = sizeof ring_mem.tx.duty,
	.air_keyed = d168uv_air_keyed, .dark_ms = AIR_DARK_MS, .pa_on = d168uv_pa_on, .lock = d168uv_rf_lock,
	.unlock = d168uv_rf_unlock,
#endif
#if CONFIG_APRS
	.afsk_line = d168uv_line_in, .afsk_amp = AFSK_AMP_NOMINAL,
#endif
};

void d168uv_tap_init(void)
{
	tap_lend_setup(&lend_cfg);
	line_tap_setup(&line_cfg);
}

#if CONFIG_APRS_RX
#define APRS_HZ			9600u

static bool aprs_rx_start(void)
{
	return tap_lend_rx_start(APRS_HZ);
}

static uint16_t aprs_rx_read(int16_t *buf, uint16_t max)
{
	return tap_lend_rx_read(buf, max, d168uv_rx_in(RADIO_MODE_FM));
}

#endif	// CONFIG_APRS_RX

#if CONFIG_APRS
const hal_afsk_t d168uv_afsk = {
	.tx_start = line_tap_afsk_start,
	.tx_busy = line_tap_afsk_busy,
	.tx_stop = line_tap_afsk_stop,
#if CONFIG_APRS_RX
	.rx_rate_hz = HAL_AFSK_RX_RATE(APRS_HZ),
	.rx_start = aprs_rx_start,
	.rx_read = aprs_rx_read,
	.rx_stop = tap_lend_rx_stop,
#endif
};
#endif	// CONFIG_APRS

// --- P25 and NXDN: the air tap (hal_baseband_t) ---

#if CONFIG_AIR
#define TAP_HZ			16000u
// PC0's band on a digital channel, measured from bench tones: a band-pass peaking at 1.2-1.8 kHz, -39 dB at 300 Hz.
// Too narrow for 4-level FSK, so the soft modem refuses P25 and NXDN receive here and the chip's ring takes them.
// Polarity not measured: 1 negates the samples (D168UV_DEFS)
#define TAP_LO_HZ		1000u
#define TAP_HI_HZ		2600u
#ifndef D168UV_TAP_INVERT
#define D168UV_TAP_INVERT	0
#endif
// Transmit: the soft modem's samples on PB9 into the chip's line input (radio_d168uv.c keys it for an air session).
// Counts per kHz of deviation (256 counts a duty step) at the line gain and drive tx() sets
#define TX_COUNTS_PER_KHZ	790u
// The line input settles after a key-up before the first symbol; the PA's dark time is inside this
#define TX_SETTLE_MS		140u
// The path's low end (the line input's coupling, a second-order high pass at 25.8 Hz, Q 0.65), undone on the symbol
// levels, mostly from the symbols before (tap TX_LF_AT is the symbol itself); fitted with tx_eq to the path measured
// with a known call, then through the inverse of what was left: the symbol-spaced response of P25 and YSF off air
// (taps of -0.03 to -0.07 up to six symbols away, twice the error of an ideal modulator)
#define TX_LF_N			127u
#define TX_LF_AT		95u
static const int16_t tx_lf[TX_LF_N] = {
	85, 77, 76, 71, 75, 68, 76, 79, 91, 97, 104, 108,
	114, 120, 126, 132, 140, 148, 158, 167, 176, 185, 193, 200,
	206, 211, 215, 221, 229, 237, 245, 251, 256, 262, 271, 280,
	291, 301, 313, 322, 331, 337, 347, 357, 368, 371, 377, 378,
	386, 391, 408, 418, 436, 438, 461, 467, 498, 504, 534, 530,
	553, 558, 587, 583, 593, 568, 574, 541, 534, 486, 491, 462,
	499, 493, 559, 567, 567, 575, 586, 586, 582, 604, 595, 619,
	604, 636, 607, 636, 692, 484, 889, 388, 881, 197, 1753, -11023,
	1903, 435, 790, -76, 663, 37, 358, 99, 197, 90, 127, 79,
	90, 53, 61, 40, 49, 39, 32, 26, 20, 20, 14, 13,
	8, 5, 2, -9, -12, -17, -18,
};
// A sample's way from PB9 through the chip's line input to the air: the terminator's last symbols need it
#define TX_DELAY_US		10000u
#define TX_LO_HZ		2u
#define TX_HI_HZ		2800u
// The rest of the path at 24 kHz, Q14: about 3 dB of tilt from 200 Hz to 2.8 kHz and its phase
#define TX_EQ_N			31u
static const int16_t tx_eq[TX_EQ_N] = {
	-7261, 7291, 7410, 216, -6341, -7477, -3122, 3238, 7317, 6684, 1927, -4072, -8055, -8293, -5388, -1634,
	552, 116, -2104, -4070, -3988, -1543, 1842, 3948, 3300, 329, -2722, -3293, -667, 2504, 497,
};

static bool base_rx = true;	// false while a session receives from the chip's ring (sct_air.h): PC0's tap stays off

static void air_base_rx(bool on)
{
	base_rx = on;
}

static bool tap_start(void)
{
	// Rule 1 (hal_air.h): only on a digital channel, where the speaker plays the baseband's voice, not PC0's signal
	if (!base_rx) {
		return d168uv_rx_digital();
	}
	return d168uv_rx_digital() && tap_lend_rx_start(TAP_HZ);
}

static uint16_t tap_read(int16_t *buf, uint16_t max)
{
	uint16_t n = tap_lend_rx_read(buf, max, d168uv_rx_in(RADIO_MODE_DMR));
#if D168UV_TAP_INVERT
	for (uint16_t i = 0; i < n; i++) {
		buf[i] = (int16_t)(buf[i] == -32768 ? 32767 : -buf[i]);
	}
#endif
	return n;
}

const hal_baseband_t d168uv_baseband = {
	.rx_rate_hz = TAP_HZ, .rx_channels = 1, .rx_lo_hz = TAP_LO_HZ, .rx_hi_hz = TAP_HI_HZ,
	.rx_start = tap_start, .rx_read = tap_read, .rx_stop = tap_lend_rx_stop,
	.tx_rate_hz = TX_HZ, .tx_eq = tx_eq, .tx_eq_n = TX_EQ_N, .tx_eq_at = TX_EQ_N / 2u, .tx_lo_hz = TX_LO_HZ, .tx_hi_hz = TX_HI_HZ, .tx_counts_per_khz = TX_COUNTS_PER_KHZ,
	.tx_lf = tx_lf, .tx_lf_n = TX_LF_N, .tx_lf_at = TX_LF_AT, .tx_lf_rate = 4800u,
	.tx_settle_ms = TX_SETTLE_MS,
	.tx_start = line_tap_tx_start, .tx_write = line_tap_tx_write, .tx_stop = line_tap_tx_stop,
	.now_us = hal_micros, .rx_time_us = sample_tap_rx_time_us, .tx_delay_us = TX_DELAY_US,
};

// The soft modem's receiver, used only while a session is open (its transmitter is in ring_mem)
static air_softmodem_t softmodem;

static const air_tap_cfg_t tap_cfg = {
	.bb = &d168uv_baseband, .sm = &softmodem, .tx = &ring_mem.tx.sm, .fit_flags = AIR_FIT_UNTESTED,
	.lock = sct_board_air_lock, .unlock = sct_board_air_unlock,
};

static const sct_air_cfg_t sct_cfg = {
	.base = &air_tap,
	.ring_start = sct_board_ring_start,
	.ring_stop = sct_board_ring_stop,
	.ring_read = sct_board_ring_read,
	.ring_flush = sct_board_ring_flush,
	.base_rx = air_base_rx,
	.base_transmitting = air_tap_transmitting,
	// The receiver's demodulated level into the chip runs about 15 dB above the reference: 0x0E00-0x1200 decodes P25
	// on the bench, 0x0C00 loses the frame sync
	.gain_1800 = 0x1000,
	.lock = sct_board_air_lock,
	.unlock = sct_board_air_unlock,
};

void d168uv_air_init(void)
{
	air_tap_setup(&tap_cfg);
	sct_air_setup(&sct_cfg);
}
#endif	// CONFIG_AIR
#endif	// CONFIG_APRS || CONFIG_AIR || CONFIG_DTMF || CONFIG_FM_TX_TONES
