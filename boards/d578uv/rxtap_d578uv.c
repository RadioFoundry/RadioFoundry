// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// AT-D578UV receive tap: side A's demodulated receive signal on PC0, ADC channel 10,
// sampled by the MCU. APRS receive reads it at 9600 Hz (afsk_d578uv.c) on an FM channel; P25, NXDN and YSF receive read
// it at 16 kHz on a digital channel through the air tap (hal_baseband_t, core/air/air_tap.h), the only way this radio
// gets their symbols: the SCT3258 baseband gives no symbols of its own. One user at a time. The same file has the
// air tap's transmit side (below): the soft modem's samples go out on PB9, as DTMF and APRS do.
//
// The sampling is the shared sample tap's (drivers/audio/sample_tap): the platform's ADC stream (its own ADC, a timer's
// trigger, DMA), four readings averaged into each sample at the air tap's 16 kHz (PC0 carries noise up to and past the
// sample rate, and a single reading folds it into the band: a hump at 19-24 kHz), single readings for APRS at 9600 Hz.
//
// Readings reach the reader only while side A receives in the reader's mode (d578uv_rx_a): while it transmits, or
// side B has the AM receiver or the baseband, the ring is emptied instead. PC0 carries side A's signal while chip 1's
// GPIO bit 6 is set, which radio_d578uv.c does in receive.
//
// On a digital channel PC0 carries chip 0's demodulator for the baseband (0x47 0x4840, inverted below 300 MHz so the
// polarity is one on both bands): the derivative of the deviation, flat past a few kHz. The
// air tap says so (rx_slope_hz) and the soft modem integrates it. Its scale isn't calibrated: the level is tracked.
// The tap never reaches the speaker: on a digital channel side A's RF audio gate stays shut (radio_d578uv.c), and the
// tap's start fails on any other.
#include <string.h>
#include "d578uv.h"
#include "config.h"

#if CONFIG_APRS_RX || CONFIG_AIR
#include "pins.h"
#include "mcu_io.h"
#include "hal_time.h"
#include "audio/sample_tap/sample_tap.h"
#include "audio/sample_tap/tap_lend.h"
#if CONFIG_AIR
#include "air/air_tap.h"
#include "modem/sct/sct_dmr.h"
#endif

// 1024 readings: the DMA's buffer and the ring of samples, 512 each (sample_tap.h); the ring holds 32 ms at 16 kHz, 53 ms
// at 9600 Hz, and the readers come every 2 ms (the air tap) or 25 ms (APRS)
#define RING_LEN		1024u

#if CONFIG_AIR
// While the tap is stopped for the air tap's transmit side, its memory holds that side's: the 8 kHz ring and the soft
// modem's transmitter
#define TX_RING_N		512u	// 64 ms at 8 kHz (the air tap keeps 30 ms ahead)
static union {
	uint16_t rx[RING_LEN];
	struct {
		int16_t ring[TX_RING_N];
		air_softmodem_tx_t sm;
	} tx;
} ring_mem;
_Static_assert(sizeof ring_mem.tx <= sizeof ring_mem.rx, "the transmit side fits the receive tap's ring");
#define ring_buf		ring_mem.rx
#else
static uint16_t ring_buf[RING_LEN];
#endif

static const tap_lend_cfg_t lend_cfg = { { PIN_RX_AUDIO }, ADC_RX_AUDIO, ring_buf, RING_LEN };

bool d578uv_rxtap_start(uint32_t hz)
{
	tap_lend_setup(&lend_cfg);
	return tap_lend_rx_start(hz);
}

__attribute__((hot)) uint16_t d578uv_rxtap_read(int16_t *buf, uint16_t max, radio_mode_t mode)
{
	// Not receiving in the reader's mode: what is held goes. The next read starts after the hole, and
	// d578uv_rxtap_time_us says where
	return tap_lend_rx_read(buf, max, d578uv_rx_a(mode));
}

__attribute__((hot)) uint32_t d578uv_rxtap_time_us(void)
{
	return sample_tap_rx_time_us();
}

void d578uv_rxtap_stop(void)
{
	tap_lend_rx_stop();
}

#if CONFIG_AIR
// --- The air tap (hal_baseband_t receive, core/air/air_tap.h) ---
#define TAP_HZ			16000u
// The band PC0 carries on a digital channel, as the soft modem uses it: a derivative from
// about 25 Hz up to a few kHz. The integrator's leak sits at its low corner
#define TAP_LO_HZ		25u
#define TAP_HI_HZ		3000u
#define TAP_SLOPE_HZ		25u
// Which way PC0 swings for a deviation above the carrier is not measured: 1 negates the samples (D578UV_DEFS, as the
// other bench knobs in board.mk)
#ifndef D578UV_TAP_INVERT
#define D578UV_TAP_INVERT	0
#endif

static bool tap_start(void)
{
	// Rule 1 (hal_air.h): only on a digital channel, where side A's audio gate stays shut
	return d578uv_digital() && d578uv_rxtap_start(TAP_HZ);
}

__attribute__((hot)) static uint16_t tap_read(int16_t *buf, uint16_t max)
{
	uint16_t n = d578uv_rxtap_read(buf, max, RADIO_MODE_DMR);
#if D578UV_TAP_INVERT
	for (uint16_t i = 0; i < n; i++) {
		buf[i] = (int16_t)(buf[i] == -32768 ? 32767 : -buf[i]);
	}
#endif
	return n;
}

// --- The transmit tap: the soft modem's samples at 24 kHz, decimated to 8 kHz into a ring that the
// baseband's speaker requests drain, 160 samples each 20 ms (sct_dmr_port_t.spk_pull); the baseband plays them on its
// DAC into chip 0's 4FSK entry (modem_d578uv.c spk_on), so the microphone stays live for the encoder ---
#define TX_HZ			24000u
#define TX_LO_HZ		20u
#define TX_HI_HZ		2900u
// Counts per kHz of deviation at 1 kHz: 4000 counts peak gave 917 Hz at 461.1875 MHz (off air), where the radio's
// calibration gives the DMR modulator gain TX_REF_GAIN. The path skips that modulator, so the samples take its gain
// against TX_REF_GAIN: the VCO's sensitivity changes across a band, and VHF needs about three times UHF's level
#define TX_COUNTS_PER_KHZ	4362u
#define TX_REF_GAIN		3142u
#define DEC_TAPS		48u
static const int16_t dec[DEC_TAPS] = {
	3, 13, 17, -2, -43, -69, -32, 75, 176, 150, -56, -326, -406, -109, 455, 846, 581, -417, -1543, -1741, -183,
	3040, 6743, 9214, 9210, 6743, 3040, -183, -1741, -1543, -417, 581, 846, 455, -109, -406, -326, -56, 150, 176,
	75, -32, -69, -43, -2, 17, 13, 3,
};
#define RING_N			TX_RING_N	// a power of two
#define PIPE_US			40000u	// a taken block's way to the air (the chip's next frame, its filter and DAC)
// No requests this long: the path failed (a chip restart, a session that stopped). The driver starts a stalled feed again
// every SCT_DMR_SPK_STALL_MS, so the time covers several tries: a short gap doesn't end the transmission
#define STALL_US		(6u * SCT_DMR_SPK_STALL_MS * 1000u)
#define START_US		1000000u	// ... before the first: the baseband's session still starting

#define ring			ring_mem.tx.ring
static volatile bool owned;	// the ring's memory is lent to the transmit side (tap_lend_take)
static volatile uint16_t ring_wr, ring_rd;
static int16_t hist[DEC_TAPS];
static uint8_t hist_at, phase;
static uint16_t tx_scale;		// Q12: the modulator gain at the TX frequency against TX_REF_GAIN
static volatile bool feeding;
static volatile uint32_t taken;		// samples the baseband took since tx_start
static uint32_t base_us;
static volatile uint32_t pull_us;	// hal_micros() at the baseband's last pull
static volatile bool pulled;		// ... one came since tx_start

__attribute__((hot)) uint16_t d578uv_air_spk_pull(int16_t *out, uint16_t n, void *ctx)
{
	(void)ctx;
	if (!owned || !feeding)
		return 0;
	uint16_t have = (uint16_t)(ring_wr - ring_rd), k = have < n ? have : n;

	for (uint16_t i = 0; i < k; i++)
		out[i] = ring[(uint16_t)(ring_rd + i) & (RING_N - 1u)];
	__sync_synchronize();
	ring_rd = (uint16_t)(ring_rd + k);
	taken += n;	// an underrun's zeros take air time too
	pulled = true;
	pull_us = hal_micros();
	return k;
}

// Time goes with the samples the baseband takes; never backwards
__attribute__((hot)) static uint32_t tx_now_us(void)
{
	static uint32_t last;

	if (!feeding)
		return last = hal_micros();
	uint32_t m = base_us + taken * 125u;

	if ((int32_t)(m - last) < 0)
		m = last;
	return last = m;
}

// hal_baseband_t.tx_failed: no pulls (no record or PCM session in the baseband, or it restarted), so nothing
// modulates the carrier
__attribute__((hot)) static bool tx_failed(void)
{
	uint32_t last = pull_us;	// read before the clock: a pull meanwhile cannot make the gap negative

	__sync_synchronize();
	return feeding && (int32_t)(hal_micros() - last) > (int32_t)(pulled ? STALL_US : START_US);
}

__attribute__((hot)) static uint16_t tx_write(const int16_t *buf, uint16_t n)
{
	uint16_t i;

	if (!d578uv_air_keyed())
		return 0;
	if (!owned) {
		if (!tap_lend_take())
			return 0;	// the receive tap still runs
		ring_rd = ring_wr = 0;
		owned = true;
		uint32_t g = (uint32_t)d578uv_mod_gain(d578uv_tx_hz()) * 4096u / TX_REF_GAIN;
		tx_scale = (uint16_t)(g > 0xFFFFu ? 0xFFFFu : g);
	}
	for (i = 0; i < n; i++) {
		if (phase == 2u && (uint16_t)(ring_wr - ring_rd) >= RING_N)
			break;	// the ring is full: this sample would make an output
		hist[hist_at] = buf[i];
		hist_at = (uint8_t)((hist_at + 1u) % DEC_TAPS);
		if (++phase < 3u)
			continue;
		phase = 0;
		int32_t acc = 0;
		for (uint8_t k = 0; k < DEC_TAPS; k++)
			acc += (int32_t)dec[k] * hist[(hist_at + k) % DEC_TAPS];
		acc = (((acc + 16384) >> 15) * tx_scale + 2048) >> 12;
		ring[ring_wr & (RING_N - 1u)] = (int16_t)(acc > 32767 ? 32767 : acc < -32768 ? -32768 : acc);
		__sync_synchronize();
		ring_wr = (uint16_t)(ring_wr + 1u);
	}
	return i;
}

static bool tx_start(void)
{
	// Rule 3 (hal_air.h): only with the transmitter keyed for this path by the core's tx()
	if (!d578uv_air_keyed() || !owned)
		return false;
	taken = 0;
	pulled = false;
	base_us = pull_us = hal_micros();
	feeding = true;
	return true;
}

static void tx_stop(void)
{
	feeding = false;
	if (owned)
		tap_lend_give();
	owned = false;
	ring_rd = ring_wr;
	memset(hist, 0, sizeof(hist));
	hist_at = phase = 0;
}

const hal_baseband_t d578uv_baseband = {
	.rx_rate_hz = TAP_HZ, .rx_channels = 1, .rx_lo_hz = TAP_LO_HZ, .rx_hi_hz = TAP_HI_HZ, .rx_counts_per_khz = 0,
	.rx_slope_hz = TAP_SLOPE_HZ, .rx_start = tap_start, .rx_read = tap_read, .rx_stop = d578uv_rxtap_stop,
	.tx_rate_hz = TX_HZ, .tx_lo_hz = TX_LO_HZ, .tx_hi_hz = TX_HI_HZ, .tx_counts_per_khz = TX_COUNTS_PER_KHZ,
	.tx_start = tx_start, .tx_write = tx_write, .tx_stop = tx_stop, .tx_failed = tx_failed, .now_us = tx_now_us, .tx_delay_us = PIPE_US,
	.rx_time_us = d578uv_rxtap_time_us,
};

// The soft modem's receiver, used only while a session is open (its transmitter is in ring_mem)
static air_softmodem_t softmodem;

static const air_tap_cfg_t tap_cfg = {
	.bb = &d578uv_baseband, .sm = &softmodem, .tx = &ring_mem.tx.sm, .fit_flags = AIR_FIT_UNTESTED,
	.lock = d578uv_modem_lock, .unlock = d578uv_modem_unlock,
};

void d578uv_air_init(void)
{
	air_tap_setup(&tap_cfg);
}
#endif	// CONFIG_AIR

#endif	// CONFIG_APRS_RX || CONFIG_AIR
