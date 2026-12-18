// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AnyTone AT-D890UV receive tap and transmit samples:
//
// Receive: chip 0's receive audio on PC0 (ADC channel 1; chip 1's GPIO line 0 low steers it there, radio_d890uv.c),
// sampled by the shared sample tap (drivers/audio/sample_tap: the platform's ADC stream, its own ADC, a timer's trigger
// and DMA), for APRS (hal_afsk.h) at 9600 Hz, single readings, and for P25 and NXDN (the air tap, hal_baseband_t: the
// soft modem) at 16 kHz, four readings averaged into each sample. Readings reach the reader only while the radio receives in the reader's mode (d890uv_rx_ok); otherwise what
// is held is dropped.
//
// Transmit: TIM4 CH4 on PB9 as a PWM (PWM_PERIOD steps at the core clock), its duty the sample, written by the
// shared transmit line (drivers/audio/line_tap/line_tap.h) at 24 kHz: APRS's tones, FM transmit's tones (the burst,
// the roger beep, DTMF), each phase continuous, and the soft modem's samples from a ring the air tap fills. The path
// switch takes PB9 alone into the modulator (radio_d890uv.c MUX_TX_TAP). The beeps share the timer (beep_tone()); the
// two never run together, a key-up stops the beep.
//
// PC0 on a digital channel: linear in deviation, -1.5 dB at 2 kHz, -2.2 dB at 2.4 kHz, -2.9 dB at 2.8 kHz and -4 dB at
// 3.4 kHz against 1 kHz, behind a first-order high-pass near 80 Hz (the op-amp stage's coupling) that the soft modem
// undoes (rx_hp_hz: its phase alone stops the sync fit), and inverted (a deviation above the carrier reads low). About
// 2650 counts per kHz on one radio, not set: the soft modem tracks the level.
//
// Not measured yet: the transmit path's deviation per duty step, its band and its equalizer (flat here).
#include "d890uv.h"
#include "config.h"

#if D890UV_TAP_TX
#include "pins.h"
#include "mcu_io.h"
#include "hal_time.h"
#include "audio/sample_tap/sample_tap.h"
#include "audio/line_tap/line_tap.h"
#if CONFIG_NET_USRP
#include "audio/tap_stream/tap_stream.h"
#include "hal_audio_tap.h"
#include "FreeRTOS.h"
#include "task.h"
#endif
#if CONFIG_APRS
#include "aprs/afsk.h"
#endif
#if CONFIG_AIR
#include "air/air_tap.h"
#include "modem/sct/sct_board.h"
#include "dsp/fxp.h"
#endif

#define PWM_TIM_N		4u
#define PWM_CH			4u
#define PWM_AF			2u	// TIM4 CH4 on PB9
// 1024 steps: an 8-bit duty's quantization noise cost mask E margin. Level constants keep 1/256 of the period a step
#define PWM_PERIOD		1024u
#define TX_HZ			24000u
// The receive memory: 1024 readings, the DMA's buffer and the ring of samples, 512 each (sample_tap.h); the ring holds
// 32 ms at 16 kHz, 53 ms at 9600 Hz, and the readers come every 2 ms (the air tap) or 25 ms (APRS)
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
#elif CONFIG_APRS_RX || CONFIG_NET_USRP
static uint16_t ring_buf[RING_LEN];
#endif

#if CONFIG_APRS
#define AFSK_RX_HZ		9600u
// The tones' peak at the core's level 50 (its nominal deviation, about 3 kHz), in duty steps. On air at 446 MHz
// (test_aprs.py's peak), the tones at peak 100 deviated 1.91-1.99 kHz with the calibrated drive and 3.93-3.95 kHz with
// d890uv_line_boost, and at 76 with it 3.25-3.34 kHz
#define AFSK_AMP_NOMINAL	76u
#endif
#if CONFIG_AIR
// The PA dark after an air key-up while the line input settles (mask E), inside TX_SETTLE_MS
#define AIR_DARK_MS		170u
#endif

#if !(CONFIG_AIR || CONFIG_APRS_RX || CONFIG_NET_USRP)
static uint16_t ring_buf[1];	// no receive tap: tap_lend_setup's memory is never started
#endif

#if CONFIG_APRS
static bool afsk_line(bool on)
{
	if (!d890uv_line_in(on)) {
		return false;
	}
	if (on) {
		d890uv_line_boost(true);
	}
	return true;
}
#endif

static const tap_lend_cfg_t lend_cfg = {
	.pin = { PIN_RX_AUDIO }, .adc_ch = ADC_RX_AUDIO, .ring = ring_buf, .len = sizeof ring_buf / sizeof ring_buf[0],
};

static const line_tap_cfg_t line_cfg = {
	.pin = { PIN_TONE }, .tim = PWM_TIM_N, .ch = PWM_CH, .af = PWM_AF, .ccr = &MCU_TIM_CCR4(MCU_TIM(PWM_TIM_N)),
	.period = PWM_PERIOD, .hz = TX_HZ,
#if CONFIG_AIR
	.duty = ring_mem.tx.duty, .duty_bytes = sizeof ring_mem.tx.duty, .air_keyed = d890uv_air_keyed,
	.dark_ms = AIR_DARK_MS, .pa_on = d890uv_pa_on, .lock = d890uv_rf_lock, .unlock = d890uv_rf_unlock,
#endif
#if CONFIG_APRS
	.afsk_line = afsk_line, .afsk_amp = AFSK_AMP_NOMINAL,
#endif
};

#if CONFIG_NET_USRP
// --- USRP's receive audio (board.host_audio): PC0 on an FM channel, at 16 kHz ---

static bool usrp_rx_start(void)
{
	if (!tap_lend_rx_start(TAP_STREAM_IN_HZ)) {
		return false;
	}
	d890uv_rx_host_level(true);
	return true;
}

static void usrp_rx_stop(void)
{
	d890uv_rx_host_level(false);
	tap_lend_rx_stop();
}

static uint16_t usrp_rx_read(int16_t *buf, uint16_t max)
{
	return tap_lend_rx_read(buf, max, d890uv_rx_ok(RADIO_MODE_FM));
}

// PC0 reads a deviation above the carrier low (above). Under the session's receive words (d890uv_rx_host_level) the
// stream before this gain carries about 5,070 units per kHz (bench 1 kHz tone, one radio): 276/256 puts 3 kHz near
// -6 dBFS. Whether PC0 carries the chip's
// de-emphasis on an FM channel is not measured yet: flat until it is
static const tap_stream_cfg_t usrp_cfg = {
	.rx_start = usrp_rx_start, .rx_read = usrp_rx_read, .rx_stop = usrp_rx_stop,
	.deemph = false, .invert = true, .gain_q8 = 276, .priority = tskIDLE_PRIORITY + 2,
};

// USRP's transmit audio on PB9 in place of the microphone, as FM's tones go. Under the line words a tone at sample
// peak 25600 deviated 1.84 kHz (d890uv_line_in), so 1.5 kHz is near 20900. Flat: whether the line input skips the
// chip's pre-emphasis is not measured yet
#define INJECT_NOMINAL_PEAK	20900

static bool injecting;

static bool fm_tx_inject(audio_tap_pull_t pull, audio_tap_mode_t mode)
{
	if (pull == NULL) {
		injecting = false;
		line_tap_pcm_stop();
		d890uv_line_in(false);
		return true;
	}
	if (!d890uv_line_in(true) || !line_tap_pcm_start(pull, mode == AUDIO_TAP_VOICE)) {
		d890uv_line_in(false);
		return false;
	}
	injecting = true;
	return true;
}

// The core leaves the injection's end to the board (tx_off): left running, PB9's source refuses every later tone
void d890uv_inject_end(void)
{
	if (injecting) {
		injecting = false;
		line_tap_pcm_stop();
	}
}

const hal_audio_tap_t d890uv_audio_tap = {
	.caps = AUDIO_TAP_FM_RX | AUDIO_TAP_FM_TX,
	.fm_tx_inject = fm_tx_inject,
	.fm_tx_nominal_peak = INJECT_NOMINAL_PEAK,
};
#endif

void d890uv_tap_init(void)
{
	tap_lend_setup(&lend_cfg);
	line_tap_setup(&line_cfg);
#if CONFIG_NET_USRP
	tap_stream_setup(&usrp_cfg);
#endif
}

bool d890uv_tone_pin_taken(void)
{
	return line_tap_pin_taken();
}

// --- APRS (hal_afsk.h) ---

#if CONFIG_APRS
#if CONFIG_APRS_RX
// The option board's receiver decodes the packets (optb_d890uv.c). Only a radio without the board falls back to
// PC0's audio
static bool afsk_rx_start(void)
{
	d890uv_optb_rx_on(true);
	if (d890uv_optb_absent() && !tap_lend_rx_start(AFSK_RX_HZ)) {
		return false;
	}
	d890uv_aprs_open(true);
	return true;
}

static uint16_t afsk_rx_read(int16_t *buf, uint16_t max)
{
	if (!tap_lend_rx_on() && d890uv_optb_absent() && !tap_lend_rx_start(AFSK_RX_HZ)) {
		return 0;
	}
	return tap_lend_rx_read(buf, max, d890uv_rx_ok(RADIO_MODE_FM));
}

static void afsk_rx_stop(void)
{
	d890uv_aprs_open(false);
	d890uv_optb_rx_on(false);
	tap_lend_rx_stop();
}
#endif

const hal_afsk_t d890uv_afsk = {
	.tx_start = line_tap_afsk_start,
	.tx_busy = line_tap_afsk_busy,
	.tx_stop = line_tap_afsk_stop,
#if CONFIG_APRS_RX
	.rx_rate_hz = AFSK_RX_HZ,
	.rx_start = afsk_rx_start,
	.rx_read = afsk_rx_read,
	.rx_frame = d890uv_optb_frame,
	.rx_stop = afsk_rx_stop,
	.rx_ungated = true,
#endif
};
#endif	// CONFIG_APRS

// --- P25 and NXDN: the air tap (hal_baseband_t) ---

#if CONFIG_AIR
#define TAP_HZ			16000u
// PC0's band on a digital channel (above): the coupling's high-pass undone, the low edge is the undo's own; the top is
// about -3 dB
#define TAP_HP_HZ		80u
#define TAP_LO_HZ		10u
#define TAP_HI_HZ		2800u
// PC0 reads a deviation above the carrier low: the samples are negated (0 for a bench test, D890UV_DEFS)
#ifndef D890UV_TAP_INVERT
#define D890UV_TAP_INVERT	1
#endif
// Counts per kHz of deviation (256 counts a duty step) at the line gain and drive tx() sets for an air transmission
#define TX_COUNTS_PER_KHZ	2390u
// The carrier settles for a few hundred ms after a key-up (the line input); the PA's dark time is inside this
#define TX_SETTLE_MS		220u

// The path's low end: one first-order corner (0x18 bit 13's), undone by the soft modem's integrator (tx_hp_dhz)
#define TX_HP_DHZ		136u
#define TX_HP_HOLD_DHZ		20u
// The band's low end: the corner's undo holds down to its leak
#define TX_LO_HZ		2u
#define TX_HI_HZ		2800u

// PC0's roll-off (above) closes the 9600 bit/s eye: [-3/8, 7/4, -3/8] at 16 kHz is its mirror within 0.3 dB to
// 3.4 kHz. The two readings before, the samples come out one late
static int16_t eq_x1, eq_x2;

static bool tap_start(void)
{
	eq_x1 = eq_x2 = 0;
	// Rule 1 (hal_air.h): only on a digital channel, where the speaker carries none of the tap's signal
	return d890uv_digital() && tap_lend_rx_start(TAP_HZ);
}

static uint16_t tap_read(int16_t *buf, uint16_t max)
{
	uint16_t n = tap_lend_rx_read(buf, max, d890uv_rx_ok(RADIO_MODE_DMR));

	for (uint16_t i = 0; i < n; i++) {
		int32_t x = buf[i];
#if D890UV_TAP_INVERT
		x = -x;
#endif
		buf[i] = fxp_sat16(eq_x1 + (3 * (2 * eq_x1 - eq_x2 - x)) / 8);
		eq_x2 = eq_x1;
		eq_x1 = fxp_sat16(x);
	}
	return n;
}

const hal_baseband_t d890uv_baseband = {
	.rx_rate_hz = TAP_HZ, .rx_channels = 1, .rx_lo_hz = TAP_LO_HZ, .rx_hi_hz = TAP_HI_HZ, .rx_counts_per_khz = 0,
	.rx_hp_hz = TAP_HP_HZ,
	.rx_start = tap_start, .rx_read = tap_read, .rx_stop = tap_lend_rx_stop,
	.tx_rate_hz = TX_HZ, .tx_lo_hz = TX_LO_HZ, .tx_hi_hz = TX_HI_HZ, .tx_counts_per_khz = TX_COUNTS_PER_KHZ,
	.tx_hp_dhz = TX_HP_DHZ, .tx_hp_hold_dhz = TX_HP_HOLD_DHZ,
	.tx_settle_ms = TX_SETTLE_MS,
	.tx_start = line_tap_tx_start, .tx_write = line_tap_tx_write, .tx_stop = line_tap_tx_stop, .now_us = hal_micros,
	.rx_time_us = sample_tap_rx_time_us,
};

// The soft modem's receiver, used only while a session is open (its transmitter is in ring_mem)
static air_softmodem_t softmodem;

static const air_tap_cfg_t tap_cfg = {
	.bb = &d890uv_baseband, .sm = &softmodem, .tx = &ring_mem.tx.sm,	// checked on air: no AIR_FIT_UNTESTED
	.lock = sct_board_air_lock, .unlock = sct_board_air_unlock,
};


void d890uv_air_init(void)
{
	air_tap_setup(&tap_cfg);
}
#endif	// CONFIG_AIR

#endif	// D890UV_TAP_TX
